# Animated AI Avatar

Voice companion for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8. The round 360×360 screen draws a local 2D face. Speech goes over Wi-Fi to Hugging Face speech-to-speech.

## What runs where

- **Board (ESP32-S3):** microphone capture, push-to-talk, speaker playback, face animation, knob volume, haptics
- **Speech backend:** the existing speech-to-speech server on port **8765**, published as `wss://speech.techion.net/v1/realtime`
- **Second chip (ESP32-U4WDH):** Bluetooth A2DP source firmware in `firmware_bt/`. It receives 16 kHz speech from the S3 over the inter-chip UART and streams it to a Bluetooth speaker. It also drives the DAC mute line high so the 3.5 mm jack still works.

USB-C orientation selects which MCU you flash. The S3 side enumerates as USB Serial/JTAG.

The old `server/` Whisper/Ollama/SAPI brain is retired. Start speech-to-speech with visemes enabled so the mouth can follow `--enable_visemes` cues.

A LAN IPv4 host uses `ws://<ip>:8765/v1/realtime`. A hostname uses `wss://<host>/v1/realtime`.

## Firmware

Arduino ESP32 core 3.2+ is required. From this repo:

```powershell
arduino-cli compile --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,PartitionScheme=huge_app" --libraries "C:\Projects\avatar\firmware\libraries" C:\Projects\avatar\firmware
arduino-cli upload -p COM3 --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,PartitionScheme=huge_app" C:\Projects\avatar\firmware
```

The `avatar-setup` access point stays available after Wi-Fi connects. Join it and open `http://192.168.4.1`, or open the knob LAN address such as `http://10.0.0.42`. The page sets Wi-Fi, speech host, and Bluetooth speaker. Leave the password blank to keep the saved one. Serial command `wifi` clears saved credentials. Serial command `host speech.techion.net` updates the speech host. Serial command `speaker Flow|F8:3D:C6:B7:0C:39` selects a Bluetooth sink. Use `host 10.0.0.47` to talk to a LAN speech-to-speech instance on port 8765.

## Controls

- Hold the screen to talk, release to send
- Tap while the avatar is speaking to stop
- Turn the knob for volume
- Plug headphones or powered speakers into the 3.5 mm jack, or pair a Bluetooth speaker

## Bluetooth speaker

Classic Bluetooth lives only on the ESP32-U4WDH. Flip the USB-C plug 180 degrees to flash that chip:

```powershell
arduino-cli compile --fqbn "esp32:esp32:esp32" --libraries "C:\Projects\avatar\firmware_bt\libraries" C:\Projects\avatar\firmware_bt
arduino-cli upload -p COM14 --fqbn "esp32:esp32:esp32" C:\Projects\avatar\firmware_bt
```

Put the speaker in pairing mode, or leave Bluetooth Audio Receiver open on Flow. The default target is `Flow` at `F8:3D:C6:B7:0C:39`. Choose another sink from the S3 config page. On the U4WDH serial console:

- `scan` lists speakers seen so far
- `speaker K07` saves a name filter and reconnects
- `speaker` clears the filter and accepts the first audio device
- `tone` plays a 440 Hz test tone
- `status` prints the current connection

The previous U4WDH image is in `backups/esp32-u4wdh-before-avatar.bin`. Restore it with esptool if you want the factory Bluetooth firmware back.

The S3 sends speech to the U4WDH as 16 kHz mono PCM. That fits this UART when the receiver grants credits; CD-quality stereo would not.

## Hardware notes used by this firmware

Display, touch, PDM mic, I2S DAC, and knob init follow Waveshare’s demo BSP. GPIO0 is driven high so the S3 owns the PCM5100A through the CH445P mux. The panel is brought up with the SH8601 QSPI driver and Waveshare’s init table.
