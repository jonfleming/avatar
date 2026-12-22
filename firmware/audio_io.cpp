#include "audio_io.h"
#include "app_config.h"
#include "link_uart.h"

#include <math.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/i2s_pdm.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "audio";

static i2s_chan_handle_t tx_chan;
static i2s_chan_handle_t rx_chan;
static uint8_t volume = AUDIO_VOLUME_DEFAULT;
static uint32_t play_rate = AUDIO_SAMPLE_RATE;

static int16_t *play_buf = nullptr;
static size_t play_cap = 0;
static size_t play_head = 0;
static size_t play_tail = 0;
static size_t play_count = 0;
static SemaphoreHandle_t play_mu = nullptr;
static volatile bool play_ending = false;
static volatile bool playing = false;
static volatile float play_level = 0.0f;
static volatile uint32_t play_queued_samples = 0;
static volatile uint32_t play_played_samples = 0;
static volatile uint32_t play_underruns = 0;
static volatile bool play_primed = false;

static const size_t PLAY_CHUNK_SAMPLES = 256;
static const size_t PREBUFFER_SAMPLES = AUDIO_SAMPLE_RATE / 2;

static void select_s3_dac(void) {
  gpio_config_t gpio_conf = {};
  gpio_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
  gpio_conf.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_conf.intr_type = GPIO_INTR_DISABLE;
  gpio_conf.pin_bit_mask = (1ULL << I2S_MUX_GPIO);
  gpio_conf.mode = GPIO_MODE_OUTPUT;
  ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_config(&gpio_conf));
  gpio_set_level((gpio_num_t)I2S_MUX_GPIO, 1);
}

static void init_tx(uint32_t sample_rate) {
  if (tx_chan) {
    i2s_channel_disable(tx_chan);
    i2s_del_channel(tx_chan);
    tx_chan = nullptr;
  }

  i2s_chan_config_t tx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  tx_chan_cfg.dma_desc_num = 8;
  tx_chan_cfg.dma_frame_num = 480;
  tx_chan_cfg.auto_clear_after_cb = true;
  ESP_ERROR_CHECK(i2s_new_channel(&tx_chan_cfg, &tx_chan, NULL));

  i2s_std_config_t tx_std_cfg = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
      .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg =
          {
              .mclk = I2S_GPIO_UNUSED,
              .bclk = (gpio_num_t)I2S_BCLK_PIN,
              .ws = (gpio_num_t)I2S_WS_PIN,
              .dout = (gpio_num_t)I2S_DOUT_PIN,
              .din = I2S_GPIO_UNUSED,
              .invert_flags =
                  {
                      .mclk_inv = false,
                      .bclk_inv = false,
                      .ws_inv = false,
                  },
          },
  };
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_chan, &tx_std_cfg));
  ESP_ERROR_CHECK(i2s_channel_enable(tx_chan));
  play_rate = sample_rate;
}

static void init_rx(void) {
  i2s_chan_config_t rx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  ESP_ERROR_CHECK(i2s_new_channel(&rx_chan_cfg, NULL, &rx_chan));
  i2s_pdm_rx_config_t pdm_rx_cfg = {
      .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
      .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
      .gpio_cfg =
          {
              .clk = (gpio_num_t)PDM_CLK_PIN,
              .din = (gpio_num_t)PDM_DATA_PIN,
              .invert_flags =
                  {
                      .clk_inv = false,
                  },
          },
  };
  ESP_ERROR_CHECK(i2s_channel_init_pdm_rx_mode(rx_chan, &pdm_rx_cfg));
  ESP_ERROR_CHECK(i2s_channel_enable(rx_chan));
}

static bool parse_wav(const uint8_t *data, size_t len, const uint8_t **pcm, size_t *pcm_len,
                      uint32_t *rate) {
  if (len < 44 || memcmp(data, "RIFF", 4) != 0 || memcmp(data + 8, "WAVE", 4) != 0) {
    return false;
  }
  size_t offset = 12;
  uint16_t channels = 1;
  uint16_t bits = 16;
  *rate = AUDIO_SAMPLE_RATE;
  while (offset + 8 <= len) {
    uint32_t chunk_size = (uint32_t)data[offset + 4] | ((uint32_t)data[offset + 5] << 8) |
                          ((uint32_t)data[offset + 6] << 16) | ((uint32_t)data[offset + 7] << 24);
    if (memcmp(data + offset, "fmt ", 4) == 0 && offset + 24 <= len) {
      channels = (uint16_t)data[offset + 10] | ((uint16_t)data[offset + 11] << 8);
      *rate = (uint32_t)data[offset + 12] | ((uint32_t)data[offset + 13] << 8) |
              ((uint32_t)data[offset + 14] << 16) | ((uint32_t)data[offset + 15] << 24);
      bits = (uint16_t)data[offset + 22] | ((uint16_t)data[offset + 23] << 8);
    } else if (memcmp(data + offset, "data", 4) == 0) {
      size_t available = len - (offset + 8);
      *pcm = data + offset + 8;
      *pcm_len = chunk_size < available ? chunk_size : available;
      if (channels != 1 || bits != 16) {
        ESP_LOGW(TAG, "unsupported wav ch=%u bits=%u", channels, bits);
      }
      return true;
    }
    offset += 8 + chunk_size + (chunk_size & 1);
  }
  return false;
}

static void enqueue_samples(const int16_t *samples, size_t count) {
  if (!play_buf || count == 0) {
    return;
  }
  xSemaphoreTake(play_mu, portMAX_DELAY);
  while (count > 0) {
    if (play_count >= play_cap) {
      size_t drop = play_count - play_cap + 1;
      play_head = (play_head + drop) % play_cap;
      play_count -= drop;
    }
    size_t space_end = play_cap - play_tail;
    size_t free_space = play_cap - play_count;
    size_t n = count;
    if (n > space_end) {
      n = space_end;
    }
    if (n > free_space) {
      n = free_space;
    }
    memcpy(play_buf + play_tail, samples, n * sizeof(int16_t));
    play_tail = (play_tail + n) % play_cap;
    play_count += n;
    play_queued_samples += n;
    samples += n;
    count -= n;
  }
  playing = true;
  xSemaphoreGive(play_mu);
}

static void write_stereo(const int16_t *stereo, size_t frames) {
  size_t written = 0;
  i2s_channel_write(tx_chan, stereo, frames * 2 * sizeof(int16_t), &written, 1000);
}

static void write_silence(int16_t *stereo, size_t frames) {
  memset(stereo, 0, frames * 2 * sizeof(int16_t));
  write_stereo(stereo, frames);
}

static void send_bt_pcm(const int16_t *mono, size_t count) {
  TickType_t start = xTaskGetTickCount();
  while (!link_send_pcm(mono, count)) {
    if (!link_bt_connected() || (xTaskGetTickCount() - start) >= pdMS_TO_TICKS(12)) {
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

static void playback_task(void *arg) {
  int16_t mono[PLAY_CHUNK_SAMPLES];
  int16_t stereo[PLAY_CHUNK_SAMPLES * 2];
  for (;;) {
    size_t n = 0;
    xSemaphoreTake(play_mu, portMAX_DELAY);
    if (!play_primed) {
      if (play_count >= PREBUFFER_SAMPLES || (play_ending && play_count > 0)) {
        play_primed = true;
      }
    }
    if (play_primed) {
      while (n < PLAY_CHUNK_SAMPLES && play_count > 0) {
        size_t contig = play_cap - play_head;
        size_t want = PLAY_CHUNK_SAMPLES - n;
        if (want > play_count) {
          want = play_count;
        }
        if (want > contig) {
          want = contig;
        }
        memcpy(mono + n, play_buf + play_head, want * sizeof(int16_t));
        play_head = (play_head + want) % play_cap;
        play_count -= want;
        play_played_samples += want;
        n += want;
      }
    }
    bool empty = play_count == 0;
    bool ending = play_ending;
    bool primed = play_primed;
    xSemaphoreGive(play_mu);

    if (n == 0) {
      play_level *= 0.6f;
      if (ending && empty) {
        playing = false;
        play_ending = false;
        play_primed = false;
        play_level = 0.0f;
      } else if (primed && !ending) {
        play_underruns++;
      }
      write_silence(stereo, PLAY_CHUNK_SAMPLES);
      continue;
    }

    float acc = 0.0f;
    float gain = (float)volume / (float)AUDIO_VOLUME_MAX;
    for (size_t i = 0; i < n; ++i) {
      int16_t s = (int16_t)(mono[i] * gain);
      mono[i] = s;
      stereo[i * 2] = s;
      stereo[i * 2 + 1] = s;
      acc += (float)s * (float)s;
    }
    if (n < PLAY_CHUNK_SAMPLES) {
      memset(stereo + n * 2, 0, (PLAY_CHUNK_SAMPLES - n) * 2 * sizeof(int16_t));
    }
    play_level = sqrtf(acc / (float)n) / 32768.0f;
    write_stereo(stereo, PLAY_CHUNK_SAMPLES);
    send_bt_pcm(mono, n);
  }
}

void audio_io_init(void) {
  select_s3_dac();
  play_mu = xSemaphoreCreateMutex();
  play_cap = AUDIO_SAMPLE_RATE * 8;
  play_buf = (int16_t *)heap_caps_malloc(play_cap * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!play_buf) {
    play_buf = (int16_t *)malloc(play_cap * sizeof(int16_t));
  }
  init_tx(AUDIO_SAMPLE_RATE);
  init_rx();
  xTaskCreatePinnedToCore(playback_task, "playback", 4096, NULL, 6, NULL, 1);
}

void audio_set_volume(uint8_t vol) {
  if (vol > AUDIO_VOLUME_MAX) {
    vol = AUDIO_VOLUME_MAX;
  }
  volume = vol;
  link_send_volume((uint8_t)((vol * 127) / AUDIO_VOLUME_MAX));
}

uint8_t audio_get_volume(void) { return volume; }

size_t audio_read_mic(int16_t *dst, size_t samples) {
  size_t bytes_read = 0;
  if (i2s_channel_read(rx_chan, dst, samples * sizeof(int16_t), &bytes_read, 100) != ESP_OK) {
    return 0;
  }
  return bytes_read / sizeof(int16_t);
}

void audio_play_reset(void) {
  xSemaphoreTake(play_mu, portMAX_DELAY);
  play_head = play_tail = play_count = 0;
  play_ending = false;
  playing = false;
  play_level = 0.0f;
  play_queued_samples = 0;
  play_played_samples = 0;
  play_underruns = 0;
  play_primed = false;
  xSemaphoreGive(play_mu);
  link_send_stop();
}

bool audio_queue_wav_or_pcm(const uint8_t *data, size_t len) {
  const uint8_t *pcm = data;
  size_t pcm_len = len;
  uint32_t rate = AUDIO_SAMPLE_RATE;
  if (parse_wav(data, len, &pcm, &pcm_len, &rate)) {
    if (rate != play_rate && rate >= 8000 && rate <= 48000) {
      init_tx(rate);
    }
  }
  if (pcm_len < 2) {
    return false;
  }
  bool was_playing = playing;
  enqueue_samples((const int16_t *)pcm, pcm_len / 2);
  if (!was_playing) {
    link_send_play();
  }
  return true;
}

void audio_play_finish(void) { play_ending = true; }

bool audio_is_playing(void) { return playing; }

float audio_playback_level(void) { return play_level; }

uint32_t audio_playback_played_samples(void) { return play_played_samples; }

uint32_t audio_playback_queued_samples(void) { return play_queued_samples; }

uint32_t audio_playback_underruns(void) { return play_underruns; }
