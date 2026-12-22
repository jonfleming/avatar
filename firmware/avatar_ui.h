#ifndef AVATAR_UI_H
#define AVATAR_UI_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void avatar_ui_create(void);
void avatar_ui_tick(void);
void avatar_set_emotion(const char *emotion);
void avatar_set_status(const char *text);
void avatar_set_mouth_level(float level);
void avatar_set_viseme(uint8_t viseme);

#ifdef __cplusplus
}
#endif

#endif
