#include "Common/Data/Color/RGBAUtil.h"

static uint32_t to_byte(int v)
{
   return v < 0 ? 0 : v > 255 ? 255 : (uint32_t)v;
}

#define CHANNEL(c, shift) ((int)(((c) >> (shift)) & 0xff))
#define BLEND(shift) (to_byte((int)(CHANNEL(color, shift) * alpha \
         + CHANNEL(color2, shift) * other)) << (shift))

uint32_t colorBlend(uint32_t color, uint32_t color2, float alpha)
{
   const float other = 1.0f - alpha;
   return BLEND(24) | BLEND(16) | BLEND(8) | BLEND(0);
}

uint32_t alphaMul(uint32_t color, float alpha)
{
   return (to_byte((int)((int)(color >> 24) * alpha)) << 24)
      | (color & 0xffffff);
}
