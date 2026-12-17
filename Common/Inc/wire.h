#pragma once
/* Little-endian field access for wire and flash formats. */
#include <stdint.h>
#include <string.h>

static inline void wr_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void wr_u32(uint8_t *p, uint32_t v) { wr_u16(p, (uint16_t)v); wr_u16(p + 2, (uint16_t)(v >> 16)); }
static inline void wr_f32(uint8_t *p, float f) { uint32_t v; memcpy(&v, &f, 4); wr_u32(p, v); }
static inline uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd_u32(const uint8_t *p) { return rd_u16(p) | ((uint32_t)rd_u16(p + 2) << 16); }
static inline float rd_f32(const uint8_t *p) { const uint32_t v = rd_u32(p); float f; memcpy(&f, &v, 4); return f; }
