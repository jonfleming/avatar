#include "avatar_ui.h"
#include "lcd_bsp.h"
#include "lcd_config.h"

#include <Arduino.h>
#include <math.h>
#include <string.h>
#include "lvgl.h"

static lv_obj_t *face;
static lv_obj_t *eye_l;
static lv_obj_t *eye_r;
static lv_obj_t *pupil_l;
static lv_obj_t *pupil_r;
static lv_obj_t *mouth;
static lv_obj_t *blush_l;
static lv_obj_t *blush_r;
static lv_obj_t *status;
static lv_obj_t *hint;

static char emotion[16] = "idle";
static float mouth_level = 0.0f;
static uint8_t viseme = 0;
static uint32_t next_blink_ms = 0;
static uint32_t blink_until_ms = 0;
static bool blinking = false;

static lv_color_t rgb(uint8_t r, uint8_t g, uint8_t b) { return lv_color_make(r, g, b); }

static void style_circle(lv_obj_t *obj, lv_color_t color) {
  lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(obj, color, 0);
  lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(obj, 0, 0);
  lv_obj_set_style_pad_all(obj, 0, 0);
}

static void apply_emotion_locked(void) {
  lv_color_t face_color = rgb(255, 214, 170);
  lv_color_t blush = rgb(255, 150, 150);
  lv_opa_t blush_opa = LV_OPA_TRANSP;
  int eye_h = 46;
  int pupil = 18;

  if (strcmp(emotion, "happy") == 0) {
    blush_opa = LV_OPA_70;
    eye_h = 28;
  } else if (strcmp(emotion, "shy") == 0) {
    blush_opa = LV_OPA_COVER;
    eye_h = 34;
  } else if (strcmp(emotion, "sad") == 0) {
    face_color = rgb(232, 196, 168);
    eye_h = 38;
  } else if (strcmp(emotion, "surprised") == 0) {
    eye_h = 56;
    pupil = 14;
  } else if (strcmp(emotion, "listening") == 0) {
    eye_h = 50;
  } else if (strcmp(emotion, "thinking") == 0) {
    eye_h = 40;
  }

  lv_obj_set_style_bg_color(face, face_color, 0);
  lv_obj_set_size(eye_l, 46, blinking ? 6 : eye_h);
  lv_obj_set_size(eye_r, 46, blinking ? 6 : eye_h);
  lv_obj_set_size(pupil_l, pupil, blinking ? 4 : pupil);
  lv_obj_set_size(pupil_r, pupil, blinking ? 4 : pupil);
  lv_obj_set_style_bg_opa(blush_l, blush_opa, 0);
  lv_obj_set_style_bg_opa(blush_r, blush_opa, 0);
  lv_obj_set_style_bg_color(blush_l, blush, 0);
  lv_obj_set_style_bg_color(blush_r, blush, 0);
}

static void apply_mouth_locked(void) {
  int open = (int)(mouth_level * 42.0f);
  if (viseme > 0) {
    open = viseme * 6;
  }
  if (open < 8) {
    open = 8;
  }
  int width = 54 + (int)(mouth_level * 28.0f);
  if (strcmp(emotion, "happy") == 0 && mouth_level < 0.08f) {
    width = 72;
    open = 16;
  }
  lv_obj_set_size(mouth, width, open);
  lv_obj_align(mouth, LV_ALIGN_CENTER, 0, 58);
}

void avatar_ui_create(void) {
  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, rgb(12, 16, 28), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

  face = lv_obj_create(scr);
  lv_obj_set_size(face, 280, 280);
  lv_obj_center(face);
  style_circle(face, rgb(255, 214, 170));
  lv_obj_clear_flag(face, LV_OBJ_FLAG_SCROLLABLE);

  eye_l = lv_obj_create(face);
  eye_r = lv_obj_create(face);
  style_circle(eye_l, rgb(255, 255, 255));
  style_circle(eye_r, rgb(255, 255, 255));
  lv_obj_set_size(eye_l, 46, 46);
  lv_obj_set_size(eye_r, 46, 46);
  lv_obj_align(eye_l, LV_ALIGN_CENTER, -52, -28);
  lv_obj_align(eye_r, LV_ALIGN_CENTER, 52, -28);

  pupil_l = lv_obj_create(eye_l);
  pupil_r = lv_obj_create(eye_r);
  style_circle(pupil_l, rgb(36, 42, 68));
  style_circle(pupil_r, rgb(36, 42, 68));
  lv_obj_set_size(pupil_l, 18, 18);
  lv_obj_set_size(pupil_r, 18, 18);
  lv_obj_center(pupil_l);
  lv_obj_center(pupil_r);

  blush_l = lv_obj_create(face);
  blush_r = lv_obj_create(face);
  style_circle(blush_l, rgb(255, 150, 150));
  style_circle(blush_r, rgb(255, 150, 150));
  lv_obj_set_size(blush_l, 36, 18);
  lv_obj_set_size(blush_r, 36, 18);
  lv_obj_align(blush_l, LV_ALIGN_CENTER, -78, 18);
  lv_obj_align(blush_r, LV_ALIGN_CENTER, 78, 18);
  lv_obj_set_style_bg_opa(blush_l, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_opa(blush_r, LV_OPA_TRANSP, 0);

  mouth = lv_obj_create(face);
  lv_obj_set_style_radius(mouth, 18, 0);
  lv_obj_set_style_bg_color(mouth, rgb(176, 64, 84), 0);
  lv_obj_set_style_border_width(mouth, 0, 0);
  lv_obj_set_size(mouth, 54, 10);
  lv_obj_align(mouth, LV_ALIGN_CENTER, 0, 58);

  status = lv_label_create(scr);
  lv_obj_set_style_text_color(status, rgb(230, 236, 255), 0);
  lv_obj_set_style_text_font(status, &lv_font_montserrat_16, 0);
  lv_label_set_text(status, "starting");
  lv_obj_align(status, LV_ALIGN_BOTTOM_MID, 0, -28);

  hint = lv_label_create(scr);
  lv_obj_set_style_text_color(hint, rgb(150, 164, 196), 0);
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_label_set_text(hint, "hold screen to talk");
  lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 22);

  next_blink_ms = millis() + 1800;
}

void avatar_ui_tick(void) {
  uint32_t now = millis();
  if (!blinking && now >= next_blink_ms) {
    blinking = true;
    blink_until_ms = now + 120;
  } else if (blinking && now >= blink_until_ms) {
    blinking = false;
    next_blink_ms = now + 1600 + (now % 1800);
  }

  if (!lcd_lvgl_lock(20)) {
    return;
  }
  apply_emotion_locked();
  apply_mouth_locked();
  lcd_lvgl_unlock();
}

void avatar_set_emotion(const char *value) {
  if (!value || !value[0]) {
    return;
  }
  strncpy(emotion, value, sizeof(emotion) - 1);
  emotion[sizeof(emotion) - 1] = 0;
}

void avatar_set_status(const char *text) {
  const char *next = text ? text : "";
  if (!lcd_lvgl_lock(10)) {
    return;
  }
  const char *current = lv_label_get_text(status);
  if (!current || strcmp(current, next) != 0) {
    lv_label_set_text(status, next);
  }
  lcd_lvgl_unlock();
}

void avatar_set_mouth_level(float level) {
  if (level < 0.0f) {
    level = 0.0f;
  }
  if (level > 1.0f) {
    level = 1.0f;
  }
  mouth_level = level;
  viseme = 0;
}

void avatar_set_viseme(uint8_t value) { viseme = value; }
