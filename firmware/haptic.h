#ifndef HAPTIC_H
#define HAPTIC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void haptic_init(void);
void haptic_play(uint8_t effect);

#ifdef __cplusplus
}
#endif

#endif
