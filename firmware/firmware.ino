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

using namespace websockets;

static Preferences prefs;
static WebsocketsClient ws;
static WebServer portal(80);
static DNSServer dns;
static knob_handle_t knob = nullptr;
static EventGroupHandle_t knob_events = nullptr;

static String wifi_ssid;
static String wifi_pass;
static String server_host = AVATAR_DEFAULT_SERVER_HOST;
static bool portal_active = false;
static bool ws_connected = false;
static bool talking = false;
static bool awaiting_reply = false;
static uint32_t last_ws_retry_ms = 0;
static uint32_t last_ping_ms = 0;
static int16_t mic_chunk[AUDIO_MIC_CHUNK_SAMPLES];
static char last_bt_status[48] = "";

static void set_status(const char *text) { avatar_set_status(text); }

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

static void load_settings() {
  prefs.begin("avatar", false);
  wifi_ssid = prefs.getString("ssid", "");
  wifi_pass = prefs.getString("pass", "");
  server_host = prefs.getString("host", AVATAR_DEFAULT_SERVER_HOST);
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

static void start_portal() {
  portal_active = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP(WIFI_AP_SSID);
  dns.start(53, "*", WiFi.softAPIP());
  portal.on("/", HTTP_GET, []() {
    portal.send(200, "text/html",
                "<html><body style='font-family:sans-serif;padding:24px'>"
                "<h2>Avatar setup</h2>"
                "<form method='POST' action='/save'>"
                "Wi-Fi SSID<br><input name='ssid'><br><br>"
                "Password<br><input name='pass' type='password'><br><br>"
                "Brain host<br><input name='host' value='" +
                    server_host +
                    "'><br><br>"
                    "<button type='submit'>Save</button></form></body></html>");
  });
  portal.on("/save", HTTP_POST, []() {
    save_wifi(portal.arg("ssid"), portal.arg("pass"));
    if (portal.arg("host").length()) {
      save_host(portal.arg("host"));
    }
    portal.send(200, "text/html", "Saved. Rebooting...");
    delay(500);
    ESP.restart();
  });
  portal.onNotFound([]() { portal.sendHeader("Location", "/", true); portal.send(302, "text/plain", ""); });
  portal.begin();
  set_status("join avatar-setup");
  Serial.printf("Portal AP %s  ip=%s\n", WIFI_AP_SSID, WiFi.softAPIP().toString().c_str());
}

static bool connect_wifi() {
  if (wifi_ssid.isEmpty()) {
    return false;
  }
  WiFi.mode(WIFI_STA);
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
  Serial.printf("WiFi %s\n", WiFi.localIP().toString().c_str());
  return true;
}

static void handle_json(const String &payload) {
  JsonDocument doc;
  if (deserializeJson(doc, payload)) {
    return;
  }
  const char *type = doc["type"] | "";
  if (strcmp(type, "status") == 0) {
    const char *state = doc["state"] | "";
    const char *text = doc["text"] | state;
    set_status(text);
    if (strcmp(state, "listening") == 0) {
      avatar_set_emotion("listening");
    } else if (strcmp(state, "thinking") == 0) {
      avatar_set_emotion("thinking");
      haptic_play(7);
    } else if (strcmp(state, "speaking") == 0) {
      avatar_set_emotion(doc["emotion"] | "happy");
    } else if (strcmp(state, "idle") == 0) {
      awaiting_reply = false;
      avatar_set_emotion(doc["emotion"] | "idle");
      avatar_set_mouth_level(0);
    }
  } else if (strcmp(type, "emotion") == 0) {
    avatar_set_emotion(doc["emotion"] | "idle");
  } else if (strcmp(type, "viseme") == 0) {
    avatar_set_viseme(doc["v"] | 0);
  } else if (strcmp(type, "audio_done") == 0) {
    audio_play_finish();
  } else if (strcmp(type, "error") == 0) {
    set_status(doc["text"] | "error");
    avatar_set_emotion("sad");
    awaiting_reply = false;
  }
}

static void connect_ws() {
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }
  set_status("connecting brain");
  ws_connected = ws.connect(server_host.c_str(), AVATAR_WS_PORT, AVATAR_WS_PATH);
  if (ws_connected) {
    set_status("hold to talk");
    avatar_set_emotion("idle");
    Serial.printf("WS connected to %s:%d\n", server_host.c_str(), AVATAR_WS_PORT);
  } else {
    set_status("brain offline");
    Serial.println("WS connect failed");
  }
}

static void send_json(const char *json) {
  if (ws_connected) {
    ws.send(json);
  }
}

static void start_talk() {
  if (!ws_connected || talking) {
    return;
  }
  talking = true;
  awaiting_reply = false;
  audio_play_reset();
  send_json("{\"type\":\"listen_start\"}");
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
  send_json("{\"type\":\"listen_end\"}");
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
  } else if (line == "bt") {
    Serial.printf("link %s\n", link_bt_status());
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
    if (message.isBinary()) {
      audio_queue_wav_or_pcm((const uint8_t *)message.c_str(), message.length());
    } else if (message.isText()) {
      handle_json(message.data());
    }
  });
  ws.onEvent([](WebsocketsEvent event, String data) {
    (void)data;
    if (event == WebsocketsEvent::ConnectionClosed) {
      ws_connected = false;
      set_status("brain offline");
    }
  });

  if (!connect_wifi()) {
    start_portal();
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
    delay(5);
    return;
  }

  if (ws_connected) {
    ws.poll();
    if (millis() - last_ping_ms > 15000) {
      send_json("{\"type\":\"ping\"}");
      last_ping_ms = millis();
    }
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
  } else if (pressed && audio_is_playing()) {
    audio_play_reset();
    send_json("{\"type\":\"stop\"}");
    awaiting_reply = false;
    avatar_set_emotion("idle");
    set_status("hold to talk");
  }

  if (talking && ws_connected) {
    size_t n = audio_read_mic(mic_chunk, AUDIO_MIC_CHUNK_SAMPLES);
    if (n > 0) {
      ws.sendBinary((const char *)mic_chunk, n * sizeof(int16_t));
      float acc = 0;
      for (size_t i = 0; i < n; ++i) {
        acc += (float)mic_chunk[i] * (float)mic_chunk[i];
      }
      avatar_set_mouth_level(sqrtf(acc / (float)n) / 8000.0f);
    }
  } else if (audio_is_playing()) {
    avatar_set_mouth_level(audio_playback_level() * 6.0f);
    set_status("speaking");
  } else if (!awaiting_reply && !talking) {
    if (link_bt_connected()) {
      set_status("bt speaker");
    }
    avatar_set_mouth_level(0);
  }

  delay(5);
}
