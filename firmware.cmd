@echo off
pushd C:\Projects\avatar\firmware
arduino-cli compile --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,PartitionScheme=huge_app" --libraries "C:\Projects\avatar\firmware\libraries"
arduino-cli upload -p COM10 --fqbn "esp32:esp32:esp32s3:FlashSize=16M,  PSRAM=opi,CDCOnBoot=cdc,PartitionScheme=huge_app"
popd