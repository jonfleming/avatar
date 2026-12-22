# Animated AI Avatar

Voice companion for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8. The round 360×360 screen draws a local 2D face. Speech goes over Wi-Fi to a nearby PC, which runs speech-to-text, an LLM personality, and text-to-speech.

## What runs where

- **Board (ESP32-S3):** microphone capture, push-to-talk, speaker playback, face animation, knob volume, haptics
- **PC brain (`server/`):** Whisper STT, Ollama LLM, Windows speech TTS, emotion tags
- **Second chip (ESP32-U4WDH):** leave the factory firmware in place. It owns the DAC mute line. If playback is silent, restore `ESP32-KNOB_ESP32_0.bin` from the Waveshare demo package.

USB-C orientation selects which MCU you flash. The S3 side enumerates as USB Serial/JTAG.

## Brain

```powershell
cd C:\Projects\avatar\server
uv venv
.\.venv\Scripts\Activate.ps1
uv pip install -r requirements.txt
copy .env.example .env
python server.py
```

Ollama should be running locally with the model named in `.env`. Set `DEMO_MODE=true` to skip STT/LLM and hear a canned reply.

The server listens on port **8770**.

## Firmware

Arduino ESP32 core 3.2+ is required. From this repo:

```powershell
arduino-cli compile --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,PartitionScheme=huge_app" --libraries "C:\Projects\avatar\firmware\libraries" C:\Projects\avatar\firmware
arduino-cli upload -p COM3 --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,PartitionScheme=huge_app" C:\Projects\avatar\firmware
```

On first boot the board starts the `avatar-setup` access point. Join it, open `http://192.168.4.1`, and enter Wi-Fi plus the PC address (`10.0.0.47` on this machine unless it changed). Serial command `wifi` clears saved credentials. Serial command `host 10.0.0.47` updates the brain address.

## Controls

- Hold the screen to talk, release to send
- Tap while the avatar is speaking to stop
- Turn the knob for volume
- Plug headphones or powered speakers into the 3.5 mm jack

## Hardware notes used by this firmware

Display, touch, PDM mic, I2S DAC, and knob init follow Waveshare’s demo BSP. GPIO0 is driven high so the S3 owns the PCM5100A through the CH445P mux. The panel is brought up with the SH8601 QSPI driver and Waveshare’s init table.
