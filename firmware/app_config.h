#ifndef APP_CONFIG_H
#define APP_CONFIG_H

#define AVATAR_WS_PORT 443
#define AVATAR_WS_LAN_PORT 8765
#define AVATAR_WS_PATH "/v1/realtime"
#define AVATAR_DEFAULT_SERVER_HOST "speech.techion.net"
#define AVATAR_LEGACY_SERVER_HOST "10.0.0.47"

#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_MIC_CHUNK_SAMPLES 320
#define AUDIO_VOLUME_MAX 50
#define AUDIO_VOLUME_DEFAULT 18

#define WIFI_AP_SSID "avatar-setup"
#define WIFI_HOSTNAME "avatar-knob"

#define I2S_MUX_GPIO 0
#define KNOB_PIN_A 8
#define KNOB_PIN_B 7
#define PDM_CLK_PIN 45
#define PDM_DATA_PIN 46
#define I2S_BCLK_PIN 39
#define I2S_WS_PIN 40
#define I2S_DOUT_PIN 41

#endif
