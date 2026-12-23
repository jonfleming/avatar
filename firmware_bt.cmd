@echo off
pushd C:\Projects\avatar\firmware_bt
arduino-cli compile --fqbn "esp32:esp32:esp32" --libraries "C:\Projects\avatar\firmware_bt\libraries" C:\Projects\avatar\firmware_bt
arduino-cli upload -p COM6 --fqbn "esp32:esp32:esp32"
popd