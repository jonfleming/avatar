#include "BluetoothA2DPSource.h"
#include "link_proto.h"

#include <Preferences.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const int DAC_MUTE_GPIO = 32;
static const uint32_t SRC_RATE = 16000;
static const uint32_t DST_RATE = 44100;
static const size_t PCM_CAP = 16000;  // 1 second of 16 kHz mono

BluetoothA2DPSource a2dp_source;
Preferences prefs;
HardwareSerial LinkSerial(1);

static int16_t pcm_buf[PCM_CAP];
static volatile size_t pcm_head = 0;
static volatile size_t pcm_tail = 0;
static volatile size_t pcm_count = 0;
static portMUX_TYPE pcm_mux = portMUX_INITIALIZER_UNLOCKED;

static const char *DEFAULT_SPEAKER = "Flow";
static const uint8_t DEFAULT_SPEAKER_MAC[6] = {0xF8, 0x3D, 0xC6, 0xB7, 0x0C, 0x39};

static String speaker_name;
static uint8_t speaker_mac[6] = {0};
static bool have_speaker_mac = false;
static String found_speakers[12];
static String found_macs[12];
static int found_count = 0;
static bool tone_mode = false;
static float tone_phase = 0.0f;
static float resample_pos = 0.0f;
static int16_t last_sample = 0;
static uint8_t volume = 90;
static bool play_primed = false;
static const size_t PREBUFFER_SAMPLES = 1600;

static uint8_t rx_buf[8 + LINK_MAX_PAYLOAD];
static uint16_t rx_len = 0;
static uint16_t rx_need = 0;
static uint8_t rx_state = 0;
static uint8_t rx_type = 0;
static uint16_t rx_payload_len = 0;

static size_t pcm_free() { return PCM_CAP - pcm_count; }

static void pcm_clear() {
  portENTER_CRITICAL(&pcm_mux);
  pcm_head = pcm_tail = pcm_count = 0;
  portEXIT_CRITICAL(&pcm_mux);
  resample_pos = 0.0f;
  last_sample = 0;
}

static void pcm_push(const int16_t *samples, size_t count) {
  portENTER_CRITICAL(&pcm_mux);
  for (size_t i = 0; i < count; ++i) {
    if (pcm_count >= PCM_CAP) {
      pcm_head = (pcm_head + 1) % PCM_CAP;
      pcm_count--;
    }
    pcm_buf[pcm_tail] = samples[i];
    pcm_tail = (pcm_tail + 1) % PCM_CAP;
    pcm_count++;
  }
  portEXIT_CRITICAL(&pcm_mux);
}

static bool pcm_pop(int16_t *sample) {
  bool ok = false;
  portENTER_CRITICAL(&pcm_mux);
  if (pcm_count > 0) {
    *sample = pcm_buf[pcm_head];
    pcm_head = (pcm_head + 1) % PCM_CAP;
    pcm_count--;
    ok = true;
  }
  portEXIT_CRITICAL(&pcm_mux);
  return ok;
}

static void send_frame(uint8_t type, const uint8_t *payload, uint16_t len) {
  if (len > LINK_MAX_PAYLOAD) {
    return;
  }
  uint8_t header[5] = {LINK_MAGIC0, LINK_MAGIC1, type, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8)};
  LinkSerial.write(header, sizeof(header));
  if (len && payload) {
    LinkSerial.write(payload, len);
  }
  LinkSerial.write(link_crc(type, len, payload ? payload : (const uint8_t *)""));
}

static void send_credit() {
  uint16_t free_bytes = (uint16_t)(pcm_free() * sizeof(int16_t));
  uint8_t payload[2] = {(uint8_t)(free_bytes & 0xFF), (uint8_t)(free_bytes >> 8)};
  send_frame(LINK_CREDIT, payload, 2);
}

static void send_status(const char *text) {
  send_frame(LINK_STATUS, (const uint8_t *)text, (uint16_t)strlen(text));
  Serial.println(text);
}

static void send_speaker_target() {
  String spec = speaker_name;
  if (have_speaker_mac) {
    char mac[18];
    snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", speaker_mac[0], speaker_mac[1],
             speaker_mac[2], speaker_mac[3], speaker_mac[4], speaker_mac[5]);
    spec += "|";
    spec += mac;
  }
  send_frame(LINK_SPEAKER, (const uint8_t *)spec.c_str(), (uint16_t)spec.length());
}

static void send_speaker_list() {
  String list;
  for (int i = 0; i < found_count; ++i) {
    list += found_speakers[i];
    if (found_macs[i].length()) {
      list += "|";
      list += found_macs[i];
    }
    list += "\n";
  }
  send_frame(LINK_SPEAKERS, (const uint8_t *)list.c_str(), (uint16_t)list.length());
}

static bool parse_mac(const String &text, uint8_t *mac) {
  unsigned int b[6];
  if (sscanf(text.c_str(), "%02x:%02x:%02x:%02x:%02x:%02x", &b[0], &b[1], &b[2], &b[3], &b[4],
             &b[5]) != 6) {
    return false;
  }
  for (int i = 0; i < 6; ++i) {
    mac[i] = (uint8_t)b[i];
  }
  return true;
}

static void apply_speaker(String spec) {
  spec.trim();
  String name = spec;
  String mac_text;
  int bar = spec.indexOf('|');
  if (bar >= 0) {
    name = spec.substring(0, bar);
    mac_text = spec.substring(bar + 1);
    name.trim();
    mac_text.trim();
  }
  speaker_name = name;
  prefs.putString("speaker", speaker_name);
  have_speaker_mac = parse_mac(mac_text, speaker_mac);
  if (have_speaker_mac) {
    prefs.putBytes("mac", speaker_mac, 6);
  } else {
    prefs.remove("mac");
  }
  Serial.printf("speaker=%s\n", speaker_name.c_str());
  ESP.restart();
}

static void handle_frame(uint8_t type, const uint8_t *payload, uint16_t len) {
  if (type == LINK_PCM && len >= 2) {
    pcm_push((const int16_t *)payload, len / 2);
    send_credit();
  } else if (type == LINK_PLAY) {
    pcm_clear();
    play_primed = false;
    send_credit();
    send_status(a2dp_source.is_connected() ? "bt connected" : "bt waiting");
  } else if (type == LINK_STOP) {
    pcm_clear();
    play_primed = false;
    send_credit();
  } else if (type == LINK_VOLUME && len >= 1) {
    volume = payload[0];
    a2dp_source.set_volume(volume);
  } else if (type == LINK_HELLO) {
    send_frame(LINK_HELLO, nullptr, 0);
    send_credit();
    send_status(a2dp_source.is_connected() ? "bt connected" : "bt scanning");
    send_speaker_target();
    send_speaker_list();
  } else if (type == LINK_SPEAKER && len > 0) {
    String spec;
    spec.reserve(len + 1);
    for (uint16_t i = 0; i < len; ++i) {
      spec += (char)payload[i];
    }
    apply_speaker(spec);
  } else if (type == LINK_SCAN) {
    send_speaker_target();
    send_speaker_list();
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

static bool mac_matches(const uint8_t *address) {
  return have_speaker_mac && address && memcmp(address, speaker_mac, 6) == 0;
}

static bool name_matches(const char *ssid) {
  if (!ssid || !ssid[0]) {
    return false;
  }
  if (speaker_name.isEmpty()) {
    return true;
  }
  String candidate(ssid);
  candidate.toLowerCase();
  String wanted = speaker_name;
  wanted.toLowerCase();
  return candidate.indexOf(wanted) >= 0;
}

static bool on_ssid(const char *ssid, esp_bd_addr_t address, int rssi) {
  char label[40];
  if (ssid && ssid[0]) {
    snprintf(label, sizeof(label), "%s", ssid);
  } else if (address) {
    snprintf(label, sizeof(label), "%02X:%02X:%02X:%02X:%02X:%02X",
             address[0], address[1], address[2], address[3], address[4], address[5]);
  } else {
    snprintf(label, sizeof(label), "unknown");
  }
  Serial.printf("found %s rssi=%d\n", label, rssi);
  char mac_text[18] = "";
  if (address) {
    snprintf(mac_text, sizeof(mac_text), "%02X:%02X:%02X:%02X:%02X:%02X", address[0], address[1],
             address[2], address[3], address[4], address[5]);
  }
  if (found_count < 12) {
    bool seen = false;
    for (int i = 0; i < found_count; ++i) {
      if (found_speakers[i] == label || (mac_text[0] && found_macs[i] == mac_text)) {
        seen = true;
        break;
      }
    }
    if (!seen) {
      found_speakers[found_count] = label;
      found_macs[found_count] = mac_text;
      found_count++;
      send_speaker_list();
    }
  }
  char status[48];
  snprintf(status, sizeof(status), "found %s", label);
  send_status(status);
  if (mac_matches(address) || name_matches(ssid)) {
    Serial.printf("connecting to %s\n", label);
    send_status("bt connecting");
    return true;
  }
  send_status("bt scanning");
  return false;
}

static int16_t next_source_sample() {
  if (tone_mode) {
    int16_t sample = (int16_t)(9000.0f * sinf(tone_phase));
    tone_phase += 2.0f * PI * 440.0f / (float)SRC_RATE;
    if (tone_phase > 2.0f * PI) {
      tone_phase -= 2.0f * PI;
    }
    return sample;
  }
  if (!play_primed) {
    if (pcm_count >= PREBUFFER_SAMPLES) {
      play_primed = true;
    } else {
      return 0;
    }
  }
  int16_t sample = last_sample;
  if (pcm_pop(&sample)) {
    last_sample = sample;
  } else {
    last_sample = (int16_t)(last_sample * 0.9f);
    sample = last_sample;
  }
  return sample;
}

static int32_t get_data_frames(Frame *frame, int32_t frame_count) {
  const float step = (float)SRC_RATE / (float)DST_RATE;
  for (int i = 0; i < frame_count; ++i) {
    while (resample_pos >= 1.0f) {
      last_sample = next_source_sample();
      resample_pos -= 1.0f;
    }
    int16_t sample = last_sample;
    frame[i].channel1 = sample;
    frame[i].channel2 = sample;
    resample_pos += step;
  }
  return frame_count;
}

static void connection_changed(esp_a2d_connection_state_t state, void *obj) {
  (void)obj;
  if (state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
    Serial.println("bt connected");
    send_status("bt connected");
  } else if (state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
    Serial.println("bt disconnected");
    send_status("bt scanning");
  }
}

static void handle_serial() {
  if (!Serial.available()) {
    return;
  }
  String line = Serial.readStringUntil('\n');
  line.trim();
  if (line == "scan") {
    Serial.printf("speakers seen: %d\n", found_count);
    for (int i = 0; i < found_count; ++i) {
      Serial.println(found_speakers[i]);
    }
  } else if (line.startsWith("speaker ")) {
    apply_speaker(line.substring(8));
  } else if (line == "speaker") {
    prefs.remove("speaker");
    prefs.remove("mac");
    Serial.println("speaker=any");
    ESP.restart();
  } else if (line == "tone") {
    tone_mode = true;
    Serial.println("tone on");
  } else if (line == "stop") {
    tone_mode = false;
    pcm_clear();
    Serial.println("tone off");
  } else if (line == "status") {
    Serial.printf("connected=%d speaker=%s free=%u\n", a2dp_source.is_connected(),
                  speaker_name.c_str(), (unsigned)pcm_free());
  }
}

void setup() {
  pinMode(DAC_MUTE_GPIO, OUTPUT);
  digitalWrite(DAC_MUTE_GPIO, HIGH);

  Serial.begin(115200);
  delay(200);
  Serial.println("avatar bt boot");

  prefs.begin("avatar-bt", false);
  speaker_name = prefs.getString("speaker", DEFAULT_SPEAKER);
  have_speaker_mac = prefs.getBytes("mac", speaker_mac, 6) == 6;
  if (!have_speaker_mac && speaker_name.equalsIgnoreCase(DEFAULT_SPEAKER)) {
    memcpy(speaker_mac, DEFAULT_SPEAKER_MAC, 6);
    have_speaker_mac = true;
  }
  if (speaker_name.length()) {
    Serial.printf("target speaker: %s\n", speaker_name.c_str());
  } else {
    Serial.println("target speaker: first audio device found");
  }

  LinkSerial.setRxBufferSize(8192);
  LinkSerial.begin(LINK_BAUD, SERIAL_8N1, 18, 23);

  a2dp_source.set_local_name("AvatarKnob");
  a2dp_source.set_ssid_callback(on_ssid);
  a2dp_source.set_data_callback_in_frames(get_data_frames);
  a2dp_source.set_on_connection_state_changed(connection_changed);
  a2dp_source.set_ssp_enabled(true);
  a2dp_source.set_pin_code("0000", ESP_BT_PIN_TYPE_FIXED);
  a2dp_source.set_valid_cod_service(0xFFFF);
  if (have_speaker_mac) {
    a2dp_source.set_auto_reconnect(speaker_mac, 8);
  } else {
    a2dp_source.set_auto_reconnect(true);
  }
  a2dp_source.set_volume(volume);
  a2dp_source.start();
  a2dp_source.set_connectable(true);
  a2dp_source.set_discoverability(ESP_BT_GENERAL_DISCOVERABLE);
  send_status("bt scanning");
}

void loop() {
  handle_serial();
  while (LinkSerial.available() > 0) {
    feed_byte((uint8_t)LinkSerial.read());
  }
  static uint32_t last_credit_ms = 0;
  if (millis() - last_credit_ms >= 8) {
    send_credit();
    last_credit_ms = millis();
  }
  delay(2);
}
