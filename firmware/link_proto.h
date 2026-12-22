#ifndef LINK_PROTO_H
#define LINK_PROTO_H

#include <stdint.h>

#define LINK_BAUD 921600
#define LINK_MAGIC0 0xA5
#define LINK_MAGIC1 0x5A
#define LINK_MAX_PAYLOAD 512

enum {
  LINK_HELLO = 1,
  LINK_CREDIT = 2,
  LINK_PCM = 3,
  LINK_PLAY = 4,
  LINK_STOP = 5,
  LINK_STATUS = 6,
  LINK_VOLUME = 7,
  LINK_SPEAKER = 8,
  LINK_SCAN = 9,
  LINK_SPEAKERS = 10,
};

static inline uint8_t link_crc(uint8_t type, uint16_t len, const uint8_t *payload) {
  uint8_t crc = type ^ (uint8_t)(len & 0xFF) ^ (uint8_t)(len >> 8);
  for (uint16_t i = 0; i < len; ++i) {
    crc ^= payload[i];
  }
  return crc;
}

#endif
