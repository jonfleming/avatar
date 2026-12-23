#include "app_config.h"
#include "audio_io.h"
#include "avatar_ui.h"
#include "bidi_switch_knob.h"
#include "cst816.h"
#include "haptic.h"
#include "lcd_bl_pwm_bsp.h"
#include "lcd_bsp.h"
#include "lcd_config.h"
#include "link_uart.h"

#include <ArduinoJson.h>
#include <ArduinoWebsockets.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <math.h>
#include <mbedtls/base64.h>

using namespace websockets;

static const char *SESSION_UPDATE =
    "{\"type\":\"session.update\",\"session\":{\"type\":\"realtime\","
    "\"instructions\":\"You are Mira, a small animated companion living on a round desk gadget. "
    "Speak in short, warm, conversational sentences. Keep replies under 40 words.\","
    "\"audio\":{\"input\":{\"turn_detection\":{\"type\":\"server_vad\",\"threshold\":0.4,"
    "\"silence_duration_ms\":800,\"interrupt_response\":true}}}}}";

static const char *GREETING =
    "{\"type\":\"response.create\",\"response\":{\"output_modalities\":[\"audio\"],"
    "\"instructions\":\"Say 'How can I help?'\"}}";

static Preferences prefs;
static WebsocketsClient ws;
static WebServer portal(80);
static DNSServer dns;
static knob_handle_t knob = nullptr;
static EventGroupHandle_t knob_events = nullptr;

static String wifi_ssid;
static String wifi_pass;
static String server_host = AVATAR_DEFAULT_SERVER_HOST;
static String speaker_spec;
static bool portal_active = false;
static bool sta_ready = false;
static uint32_t last_speaker_scan_ms = 0;
static bool ws_connected = false;
static bool session_ready = false;
static bool talking = false;
static bool awaiting_reply = false;
static bool bt_greeted = false;
static bool bt_was_connected = false;
static uint32_t bt_connected_at_ms = 0;
static uint32_t last_ws_retry_ms = 0;
static uint32_t last_ping_ms = 0;
static int16_t mic_chunk[AUDIO_MIC_CHUNK_SAMPLES];
static char last_bt_status[48] = "";

struct VisemeCue {
  uint8_t viseme;
  uint32_t start_sample;
  uint32_t end_sample;
};

static const size_t VISEME_CAP = 96;
static VisemeCue viseme_cues[VISEME_CAP];
static size_t viseme_count = 0;

static void set_status(const char *text) { avatar_set_status(text); }
static void maybe_greet();

static void knob_left_cb(void *arg, void *data) {
  (void)arg;
  (void)data;
  xEventGroupSetBits(knob_events, BIT0);
}

static void knob_right_cb(void *arg, void *data) {
  (void)arg;
  (void)data;
  xEventGroupSetBits(knob_events, BIT1);
}

static bool host_is_ipv4(const String &host) {
  int dots = 0;
  if (host.isEmpty()) {
    return false;
  }
  for (size_t i = 0; i < host.length(); ++i) {
    char c = host[i];
    if (c == '.') {
      dots++;
    } else if (c < '0' || c > '9') {
      return false;
    }
  }
  return dots == 3;
}

static void load_settings() {
  prefs.begin("avatar", false);
  wifi_ssid = prefs.getString("ssid", "");
  wifi_pass = prefs.getString("pass", "");
  server_host = prefs.getString("host", AVATAR_DEFAULT_SERVER_HOST);
  speaker_spec = prefs.getString("speaker", "");
  if (server_host == AVATAR_LEGACY_SERVER_HOST) {
    server_host = AVATAR_DEFAULT_SERVER_HOST;
    prefs.putString("host", server_host);
  }
}

static void save_wifi(const String &ssid, const String &pass) {
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  wifi_ssid = ssid;
  wifi_pass = pass;
}

static void save_host(const String &host) {
  prefs.putString("host", host);
  server_host = host;
}

static void save_speaker(const String &spec) {
  speaker_spec = spec;
  prefs.putString("speaker", speaker_spec);
  if (speaker_spec.length()) {
    link_send_speaker(speaker_spec.c_str());
  }
}

static String html_escape(const String &value) {
  String out;
  out.reserve(value.length());
  for (size_t i = 0; i < value.length(); ++i) {
    char c = value[i];
    if (c == '&') {
      out += "&amp;";
    } else if (c == '<') {
      out += "&lt;";
    } else if (c == '>') {
      out += "&gt;";
    } else if (c == '"') {
      out += "&quot;";
    } else {
      out += c;
    }
  }
  return out;
}

static String current_speaker_label() {
  if (speaker_spec.length()) {
    return speaker_spec;
  }
  if (link_speaker_target()[0]) {
    return String(link_speaker_target());
  }
  return String("Flow");
}

static String portal_page(const char *notice) {
  link_request_speakers();
  link_uart_poll();
  String current = current_speaker_label();
  String html;
  html.reserve(1800);
  html += "<html><body style='font-family:sans-serif;padding:24px'>";
  html += "<h2>Avatar setup</h2>";
  if (notice && notice[0]) {
    html += "<p>";
    html += notice;
    html += "</p>";
  }
  html += "<p>Bluetooth: ";
  html += html_escape(String(link_bt_status()));
  html += "<br>Speaker: ";
  html += html_escape(current);
  html += "</p>";
  html += "<form method='POST' action='/save'>";
  html += "Wi-Fi SSID<br><input name='ssid' value='";
  html += html_escape(wifi_ssid);
  html += "'><br><br>Password<br><input name='pass' type='password' placeholder='leave blank to keep'><br><br>";
  html += "Speech host<br><input name='host' value='";
  html += html_escape(server_host);
  html += "'><br><br>Speaker<br><select name='speaker'>";
  html += "<option value=''>Keep current</option>";
  String list = String(link_speaker_list());
  int start = 0;
  while (start < (int)list.length()) {
    int end = list.indexOf('\n', start);
    if (end < 0) {
      end = list.length();
    }
    String entry = list.substring(start, end);
    entry.trim();
    if (entry.length()) {
      html += "<option value='";
      html += html_escape(entry);
      html += "'";
      if (current.startsWith(entry) || entry.startsWith(current) || current == entry) {
        html += " selected";
      }
      html += ">";
      html += html_escape(entry);
      html += "</option>";
    }
    start = end + 1;
  }
  html += "</select><br><br>Or type a speaker name or name|MAC<br>";
  html += "<input name='speaker_custom' placeholder='Flow|F8:3D:C6:B7:0C:39'><br><br>";
  html += "<button type='submit'>Save</button></form>";
  html += "<p>Join <b>avatar-setup</b> or open this page on the knob LAN address.</p>";
  html += "</body></html>";
  return html;
}

static void start_portal() {
  portal_active = true;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(WIFI_AP_SSID);
  dns.start(53, "*", WiFi.softAPIP());
  portal.on("/", HTTP_GET, []() { portal.send(200, "text/html", portal_page("")); });
  portal.on("/save", HTTP_POST, []() {
    bool wifi_changed = false;
    if (portal.arg("ssid").length() && portal.arg("ssid") != wifi_ssid) {
      wifi_changed = true;
    }
    if (portal.arg("ssid").length()) {
      String pass = portal.arg("pass");
      if (pass.isEmpty()) {
        pass = wifi_pass;
      } else if (pass != wifi_pass) {
        wifi_changed = true;
      }
      save_wifi(portal.arg("ssid"), pass);
    }
    if (portal.arg("host").length()) {
      save_host(portal.arg("host"));
    }
    String chosen = portal.arg("speaker_custom");
    chosen.trim();
    if (chosen.isEmpty()) {
      chosen = portal.arg("speaker");
      chosen.trim();
    }
    if (chosen.length()) {
      save_speaker(chosen);
    }
    if (wifi_changed || !sta_ready) {
      portal.send(200, "text/html", "Saved. Rebooting...");
      delay(500);
      ESP.restart();
      return;
    }
    ws_connected = false;
    session_ready = false;
    bt_greeted = false;
    portal.send(200, "text/html", portal_page("Saved."));
  });
  portal.onNotFound([]() {
    portal.sendHeader("Location", "/", true);
    portal.send(302, "text/plain", "");
  });
  portal.begin();
  Serial.printf("Portal AP %s  ip=%s\n", WIFI_AP_SSID, WiFi.softAPIP().toString().c_str());
}

static bool connect_wifi() {
  if (wifi_ssid.isEmpty()) {
    return false;
  }
  WiFi.mode(WIFI_AP_STA);
  WiFi.setHostname(WIFI_HOSTNAME);
  WiFi.begin(wifi_ssid.c_str(), wifi_pass.c_str());
  set_status("wifi...");
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 15000) {
    delay(200);
  }
  if (WiFi.status() != WL_CONNECTED) {
    return false;
  }
  sta_ready = true;
  Serial.printf("WiFi %s\n", WiFi.localIP().toString().c_str());
  Serial.printf("Config http://%s/\n", WiFi.localIP().toString().c_str());
  return true;
}

static void send_json(const char *json) {
  if (ws_connected) {
    ws.send(json);
  }
}

static bool b64_encode(const uint8_t *src, size_t src_len, char *dst, size_t dst_len, size_t *out_len) {
  size_t written = 0;
  int rc = mbedtls_base64_encode((unsigned char *)dst, dst_len, &written, src, src_len);
  if (rc != 0) {
    return false;
  }
  if (written < dst_len) {
    dst[written] = 0;
  }
  *out_len = written;
  return true;
}

static void send_pcm_append(const int16_t *samples, size_t count) {
  if (!ws_connected || !session_ready || !samples || count == 0) {
    return;
  }
  char b64[920];
  size_t b64_len = 0;
  if (!b64_encode((const uint8_t *)samples, count * sizeof(int16_t), b64, sizeof(b64), &b64_len)) {
    return;
  }
  String payload;
  payload.reserve(b64_len + 48);
  payload += "{\"type\":\"input_audio_buffer.append\",\"audio\":\"";
  payload += b64;
  payload += "\"}";
  ws.send(payload);
}

static void send_silence_ms(uint16_t ms) {
  int16_t zeros[AUDIO_MIC_CHUNK_SAMPLES] = {0};
  uint16_t sent = 0;
  while (sent < ms) {
    send_pcm_append(zeros, AUDIO_MIC_CHUNK_SAMPLES);
    sent += (AUDIO_MIC_CHUNK_SAMPLES * 1000) / AUDIO_SAMPLE_RATE;
    ws.poll();
  }
}

static uint8_t mouth_from_ms_viseme(int viseme) {
  switch (viseme) {
    case 0:
      return 0;
    case 1:
    case 2:
    case 9:
    case 10:
    case 11:
      return 7;
    case 3:
    case 4:
    case 5:
    case 6:
      return 5;
    case 21:
      return 1;
    default:
      return 3;
  }
}

static void clear_visemes() { viseme_count = 0; }

static void append_visemes(JsonArray cues) {
  for (JsonObject cue : cues) {
    if (viseme_count >= VISEME_CAP) {
      memmove(viseme_cues, viseme_cues + 1, (VISEME_CAP - 1) * sizeof(VisemeCue));
      viseme_count = VISEME_CAP - 1;
    }
    float start_s = cue["start_s"] | 0.0f;
    float end_s = cue["end_s"] | start_s;
    viseme_cues[viseme_count++] = {
        mouth_from_ms_viseme(cue["viseme"] | 0),
        (uint32_t)(start_s * AUDIO_SAMPLE_RATE),
        (uint32_t)(end_s * AUDIO_SAMPLE_RATE),
    };
  }
}

static uint8_t current_viseme() {
  uint32_t played = audio_playback_played_samples();
  for (size_t i = 0; i < viseme_count; ++i) {
    if (played >= viseme_cues[i].start_sample && played <= viseme_cues[i].end_sample) {
      return viseme_cues[i].viseme;
    }
  }
  return 0;
}

static bool speaking_ui = false;

static void play_audio_delta(const char *b64) {
  if (!b64 || !b64[0]) {
    return;
  }
  size_t b64_len = strlen(b64);
  size_t pcm_cap = (b64_len * 3) / 4 + 4;
  uint8_t *pcm = (uint8_t *)malloc(pcm_cap);
  if (!pcm) {
    return;
  }
  size_t pcm_len = 0;
  int rc = mbedtls_base64_decode(pcm, pcm_cap, &pcm_len, (const unsigned char *)b64, b64_len);
  if (rc == 0 && pcm_len >= 2) {
    audio_queue_wav_or_pcm(pcm, pcm_len);
    awaiting_reply = false;
    if (!speaking_ui) {
      speaking_ui = true;
      avatar_set_emotion("happy");
      set_status("speaking");
    }
  }
  free(pcm);
}

static bool extract_json_string(const String &payload, const char *key, String &out) {
  String needle = String("\"") + key + "\":\"";
  int start = payload.indexOf(needle);
  if (start < 0) {
    needle = String("\"") + key + "\": \"";
    start = payload.indexOf(needle);
  }
  if (start < 0) {
    return false;
  }
  start += needle.length();
  int end = payload.indexOf('"', start);
  if (end < 0) {
    return false;
  }
  out = payload.substring(start, end);
  return out.length() > 0;
}

static void handle_json(const String &payload) {
  if (payload.indexOf("output_audio.delta") >= 0 || payload.indexOf("\"response.audio.delta\"") >= 0) {
    String delta;
    if (extract_json_string(payload, "delta", delta)) {
      play_audio_delta(delta.c_str());
    }
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, payload)) {
    Serial.println("JSON parse failed");
    return;
  }
  const char *type = doc["type"] | "";
  if (strcmp(type, "session.created") == 0) {
    send_json(SESSION_UPDATE);
  } else if (strcmp(type, "response.created") == 0) {
    audio_play_reset();
    clear_visemes();
    speaking_ui = false;
  } else if (strcmp(type, "session.updated") == 0) {
    session_ready = true;
    set_status("hold to talk");
    avatar_set_emotion("idle");
    Serial.println("realtime session ready");
    maybe_greet();
  } else if (strcmp(type, "input_audio_buffer.speech_started") == 0) {
    if (!talking) {
      avatar_set_emotion("listening");
    }
  } else if (strcmp(type, "input_audio_buffer.speech_stopped") == 0 ||
             strcmp(type, "input_audio_buffer.committed") == 0) {
    if (!talking) {
      awaiting_reply = true;
      avatar_set_emotion("thinking");
      set_status("thinking");
      haptic_play(7);
    }
  } else if (strcmp(type, "speech_to_speech.output_audio.visemes") == 0) {
    append_visemes(doc["visemes"].as<JsonArray>());
  } else if (strcmp(type, "response.output_audio.done") == 0 ||
             strcmp(type, "response.audio.done") == 0 ||
             strcmp(type, "response.done") == 0) {
    audio_play_finish();
    Serial.printf("playback underruns=%u queued=%u\n", (unsigned)audio_playback_underruns(),
                  (unsigned)audio_playback_queued_samples());
    if (!audio_is_playing()) {
      awaiting_reply = false;
      speaking_ui = false;
      set_status("hold to talk");
    }
  } else if (strcmp(type, "response.output_audio_transcript.done") == 0 ||
             strcmp(type, "response.audio_transcript.done") == 0) {
    const char *text = doc["transcript"] | "";
    if (text[0]) {
      Serial.printf("reply: %s\n", text);
    }
  } else if (strcmp(type, "error") == 0) {
    const char *message = doc["error"]["message"] | "error";
    Serial.printf("realtime error: %s\n", message);
    set_status(message);
    avatar_set_emotion("sad");
    awaiting_reply = false;
  }
}

static void maybe_greet() {
  bool connected = link_bt_connected();
  if (!connected) {
    bt_greeted = false;
    bt_was_connected = false;
    return;
  }
  if (!bt_was_connected) {
    bt_was_connected = true;
    bt_connected_at_ms = millis();
  }
  if (bt_greeted || !ws_connected || !session_ready || talking || awaiting_reply || audio_is_playing()) {
    return;
  }
  if (millis() - bt_connected_at_ms < 400) {
    return;
  }
  bt_greeted = true;
  awaiting_reply = true;
  avatar_set_emotion("thinking");
  set_status("greeting");
  send_json(GREETING);
  Serial.println("greeting sent");
}

static void connect_ws() {
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }
  set_status("connecting brain");
  session_ready = false;
  bt_greeted = false;
  String url;
  if (server_host.startsWith("ws://") || server_host.startsWith("wss://")) {
    url = server_host;
  } else if (host_is_ipv4(server_host)) {
    url = "ws://" + server_host + ":" + String(AVATAR_WS_LAN_PORT) + AVATAR_WS_PATH;
  } else {
    url = "wss://" + server_host + AVATAR_WS_PATH;
  }
  ws.setInsecure();
  ws_connected = ws.connect(url);
  if (ws_connected) {
    set_status("starting session");
    Serial.printf("WS connected to %s\n", url.c_str());
  } else {
    set_status("brain offline");
    Serial.printf("WS connect failed: %s\n", url.c_str());
  }
}

static void start_talk() {
  if (!ws_connected || !session_ready || talking) {
    return;
  }
  talking = true;
  awaiting_reply = false;
  speaking_ui = false;
  bt_greeted = true;
  audio_play_reset();
  clear_visemes();
  send_json("{\"type\":\"response.cancel\"}");
  avatar_set_emotion("listening");
  set_status("listening");
  haptic_play(1);
}

static void stop_talk() {
  if (!talking) {
    return;
  }
  talking = false;
  awaiting_reply = true;
  send_silence_ms(900);
  send_json("{\"type\":\"input_audio_buffer.commit\"}");
  avatar_set_emotion("thinking");
  set_status("thinking");
}

static void handle_serial() {
  if (!Serial.available()) {
    return;
  }
  String line = Serial.readStringUntil('\n');
  line.trim();
  if (line == "wifi") {
    prefs.remove("ssid");
    prefs.remove("pass");
    ESP.restart();
  } else if (line.startsWith("host ")) {
    save_host(line.substring(5));
    Serial.printf("host=%s\n", server_host.c_str());
    ws_connected = false;
    session_ready = false;
    bt_greeted = false;
  } else if (line == "bt") {
    Serial.printf("link %s\n", link_bt_status());
  } else if (line.startsWith("speaker ")) {
    save_speaker(line.substring(8));
    Serial.printf("speaker=%s\n", speaker_spec.c_str());
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("avatar boot");

  load_settings();
  Touch_Init();
  lcd_lvgl_Init();
  lcd_bl_pwm_bsp_init(LCD_PWM_MODE_200);
  if (lcd_lvgl_lock(-1)) {
    avatar_ui_create();
    lcd_lvgl_unlock();
  }

  audio_io_init();
  link_uart_init();
  haptic_init();

  knob_events = xEventGroupCreate();
  knob_config_t cfg = {
      .gpio_encoder_a = KNOB_PIN_A,
      .gpio_encoder_b = KNOB_PIN_B,
  };
  knob = iot_knob_create(&cfg);
  if (knob) {
    iot_knob_register_cb(knob, KNOB_LEFT, knob_left_cb, NULL);
    iot_knob_register_cb(knob, KNOB_RIGHT, knob_right_cb, NULL);
  }

  ws.onMessage([](WebsocketsMessage message) {
    if (message.isText()) {
      handle_json(message.data());
    }
  });
  ws.onEvent([](WebsocketsEvent event, String data) {
    (void)data;
    if (event == WebsocketsEvent::ConnectionClosed) {
      ws_connected = false;
      session_ready = false;
      bt_greeted = false;
      set_status("brain offline");
    }
  });

  start_portal();
  if (speaker_spec.length()) {
    link_send_speaker(speaker_spec.c_str());
  }
  if (!connect_wifi()) {
    set_status("join avatar-setup");
  } else {
    connect_ws();
  }
}

void loop() {
  handle_serial();
  link_uart_poll();
  if (strcmp(last_bt_status, link_bt_status()) != 0) {
    strncpy(last_bt_status, link_bt_status(), sizeof(last_bt_status) - 1);
    last_bt_status[sizeof(last_bt_status) - 1] = 0;
    Serial.printf("link %s\n", last_bt_status);
  }
  avatar_ui_tick();

  if (portal_active) {
    dns.processNextRequest();
    portal.handleClient();
    if (millis() - last_speaker_scan_ms > 4000) {
      last_speaker_scan_ms = millis();
      link_request_speakers();
    }
    if (!sta_ready) {
      delay(5);
      return;
    }
  }

  if (ws_connected) {
    ws.poll();
    if (millis() - last_ping_ms > 15000) {
      ws.ping();
      last_ping_ms = millis();
    }
    maybe_greet();
  } else if (WiFi.status() == WL_CONNECTED && millis() - last_ws_retry_ms > 3000) {
    last_ws_retry_ms = millis();
    connect_ws();
  }

  EventBits_t bits = xEventGroupWaitBits(knob_events, BIT0 | BIT1, pdTRUE, pdFALSE, 0);
  if (bits & BIT0) {
    uint8_t vol = audio_get_volume();
    if (vol > 0) {
      audio_set_volume(vol - 1);
    }
    char buf[24];
    snprintf(buf, sizeof(buf), "vol %u", audio_get_volume());
    set_status(buf);
  }
  if (bits & BIT1) {
    uint8_t vol = audio_get_volume();
    if (vol < AUDIO_VOLUME_MAX) {
      audio_set_volume(vol + 1);
    }
    char buf[24];
    snprintf(buf, sizeof(buf), "vol %u", audio_get_volume());
    set_status(buf);
  }

  uint16_t x = 0, y = 0;
  bool pressed = getTouch(&x, &y);
  if (pressed && !talking && !audio_is_playing()) {
    start_talk();
  } else if (!pressed && talking) {
    stop_talk();
  } else if (pressed && (audio_is_playing() || awaiting_reply)) {
    audio_play_reset();
    clear_visemes();
    send_json("{\"type\":\"response.cancel\"}");
    awaiting_reply = false;
    speaking_ui = false;
    avatar_set_emotion("idle");
    set_status("hold to talk");
  }

  if (talking && ws_connected) {
    size_t n = audio_read_mic(mic_chunk, AUDIO_MIC_CHUNK_SAMPLES);
    if (n > 0) {
      send_pcm_append(mic_chunk, n);
      float acc = 0;
      for (size_t i = 0; i < n; ++i) {
        acc += (float)mic_chunk[i] * (float)mic_chunk[i];
      }
      avatar_set_mouth_level(sqrtf(acc / (float)n) / 8000.0f);
    }
  } else if (audio_is_playing()) {
    uint8_t viseme = current_viseme();
    if (viseme > 0) {
      avatar_set_viseme(viseme);
    } else {
      avatar_set_mouth_level(audio_playback_level() * 6.0f);
    }
  } else if (!awaiting_reply && !talking) {
    speaking_ui = false;
    if (link_bt_connected()) {
      set_status("bt speaker");
    }
    avatar_set_mouth_level(0);
    clear_visemes();
  }

  delay(audio_is_playing() || awaiting_reply ? 1 : 5);
}
