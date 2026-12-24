#ifndef RGBA_UTIL_H
#define RGBA_UTIL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* alpha is how much of the first color there is. */
uint32_t colorBlend(uint32_t color, uint32_t color2, float alpha);
uint32_t alphaMul(uint32_t color, float alpha);

#ifdef __cplusplus
}
#endif

#endif
