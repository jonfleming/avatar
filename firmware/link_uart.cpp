#include "link_uart.h"
#include "link_proto.h"

#include <Arduino.h>
#include <string.h>

static HardwareSerial LinkSerial(1);
static uint16_t tx_credits = 0;
static bool bt_connected = false;
static char bt_status[48] = "bt idle";
static char speaker_list[512] = "";
static char speaker_target[64] = "";

static uint8_t rx_buf[8 + LINK_MAX_PAYLOAD];
static uint16_t rx_len = 0;
static uint16_t rx_need = 0;
static uint8_t rx_state = 0;
static uint8_t rx_type = 0;
static uint16_t rx_payload_len = 0;

static void send_frame(uint8_t type, const uint8_t *payload, uint16_t len) {
  if (len > LINK_MAX_PAYLOAD) {
    return;
  }
  uint8_t header[5] = {LINK_MAGIC0, LINK_MAGIC1, type, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8)};
  LinkSerial.write(header, sizeof(header));
  if (len && payload) {
    LinkSerial.write(payload, len);
  }
  uint8_t crc = link_crc(type, len, payload ? payload : (const uint8_t *)"");
  LinkSerial.write(crc);
}

static void handle_frame(uint8_t type, const uint8_t *payload, uint16_t len) {
  if (type == LINK_CREDIT && len >= 2) {
    tx_credits = (uint16_t)payload[0] | ((uint16_t)payload[1] << 8);
  } else if (type == LINK_STATUS && len > 0) {
    size_t n = len < sizeof(bt_status) - 1 ? len : sizeof(bt_status) - 1;
    memcpy(bt_status, payload, n);
    bt_status[n] = 0;
    bt_connected = strstr(bt_status, "connected") != nullptr;
  } else if (type == LINK_HELLO) {
    send_frame(LINK_HELLO, nullptr, 0);
  } else if (type == LINK_SPEAKERS) {
    size_t n = len < sizeof(speaker_list) - 1 ? len : sizeof(speaker_list) - 1;
    memcpy(speaker_list, payload, n);
    speaker_list[n] = 0;
  } else if (type == LINK_SPEAKER && len > 0) {
    size_t n = len < sizeof(speaker_target) - 1 ? len : sizeof(speaker_target) - 1;
    memcpy(speaker_target, payload, n);
    speaker_target[n] = 0;
  }
}

static void feed_byte(uint8_t b) {
  switch (rx_state) {
    case 0:
      rx_state = (b == LINK_MAGIC0) ? 1 : 0;
      break;
    case 1:
      rx_state = (b == LINK_MAGIC1) ? 2 : 0;
      break;
    case 2:
      rx_type = b;
      rx_state = 3;
      break;
    case 3:
      rx_payload_len = b;
      rx_state = 4;
      break;
    case 4:
      rx_payload_len |= (uint16_t)b << 8;
      if (rx_payload_len > LINK_MAX_PAYLOAD) {
        rx_state = 0;
      } else if (rx_payload_len == 0) {
        rx_state = 6;
      } else {
        rx_len = 0;
        rx_need = rx_payload_len;
        rx_state = 5;
      }
      break;
    case 5:
      rx_buf[rx_len++] = b;
      if (rx_len >= rx_need) {
        rx_state = 6;
      }
      break;
    case 6:
      if (b == link_crc(rx_type, rx_payload_len, rx_buf)) {
        handle_frame(rx_type, rx_buf, rx_payload_len);
      }
      rx_state = 0;
      break;
    default:
      rx_state = 0;
      break;
  }
}

void link_uart_init(void) {
  LinkSerial.setRxBufferSize(4096);
  LinkSerial.begin(LINK_BAUD, SERIAL_8N1, 48, 38);
  send_frame(LINK_HELLO, nullptr, 0);
}

void link_uart_poll(void) {
  while (LinkSerial.available() > 0) {
    feed_byte((uint8_t)LinkSerial.read());
  }
}

void link_send_play(void) { send_frame(LINK_PLAY, nullptr, 0); }

void link_send_stop(void) {
  send_frame(LINK_STOP, nullptr, 0);
  tx_credits = 0;
}

void link_send_volume(uint8_t volume) { send_frame(LINK_VOLUME, &volume, 1); }

bool link_send_pcm(const int16_t *samples, size_t count) {
  if (!samples || count == 0) {
    return true;
  }
  size_t bytes = count * sizeof(int16_t);
  if (bytes > LINK_MAX_PAYLOAD) {
    bytes = LINK_MAX_PAYLOAD;
  }
  if (tx_credits < bytes) {
    return false;
  }
  send_frame(LINK_PCM, (const uint8_t *)samples, (uint16_t)bytes);
  tx_credits = (uint16_t)(tx_credits - bytes);
  return count * sizeof(int16_t) == bytes;
}

bool link_bt_connected(void) { return bt_connected; }

const char *link_bt_status(void) { return bt_status; }

void link_send_speaker(const char *spec) {
  if (!spec) {
    return;
  }
  send_frame(LINK_SPEAKER, (const uint8_t *)spec, (uint16_t)strlen(spec));
}

void link_request_speakers(void) { send_frame(LINK_SCAN, nullptr, 0); }

const char *link_speaker_list(void) { return speaker_list; }

const char *link_speaker_target(void) { return speaker_target; }
