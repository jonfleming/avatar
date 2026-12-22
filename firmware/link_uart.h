#ifndef LINK_UART_H
#define LINK_UART_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void link_uart_init(void);
void link_uart_poll(void);
void link_send_play(void);
void link_send_stop(void);
void link_send_volume(uint8_t volume);
bool link_send_pcm(const int16_t *samples, size_t count);
bool link_bt_connected(void);
const char *link_bt_status(void);
void link_send_speaker(const char *spec);
void link_request_speakers(void);
const char *link_speaker_list(void);
const char *link_speaker_target(void);

#ifdef __cplusplus
}
#endif

#endif
