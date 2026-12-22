#include "haptic.h"
#include "lcd_config.h"

#include "driver/i2c.h"
#include "esp_log.h"

static const char *TAG = "haptic";
static const uint8_t DRV2605_ADDR = 0x5A;
static bool haptic_ok = false;

static bool write_reg(uint8_t reg, uint8_t value) {
  uint8_t buf[2] = {reg, value};
  return i2c_master_write_to_device(I2C_NUM_0, DRV2605_ADDR, buf, sizeof(buf), pdMS_TO_TICKS(100)) == ESP_OK;
}

void haptic_init(void) {
  uint8_t mode = 0x00;
  if (i2c_master_write_read_device(I2C_NUM_0, DRV2605_ADDR, &mode, 1, &mode, 1, pdMS_TO_TICKS(100)) != ESP_OK) {
    ESP_LOGW(TAG, "DRV2605 not found");
    haptic_ok = false;
    return;
  }
  write_reg(0x01, 0x00);
  write_reg(0x1A, 0xB6);
  write_reg(0x1D, 0xA8);
  write_reg(0x03, 0x06);
  haptic_ok = true;
}

void haptic_play(uint8_t effect) {
  if (!haptic_ok) {
    return;
  }
  write_reg(0x04, effect);
  write_reg(0x05, 0x00);
  write_reg(0x0C, 0x01);
}
