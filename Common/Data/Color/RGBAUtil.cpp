#include "Common/Data/Color/RGBAUtil.h"

template <typename T>
static T clamp(T f, T low, T high) {
	if (f < low)
		return low;
	if (f > high)
		return high;
	return f;
}

uint32_t colorBlend(uint32_t rgb1, uint32_t rgb2, float alpha) {
	const float invAlpha = (1.0f - alpha);
	int r = (int)(((rgb1 >> 0) & 0xFF) * alpha + ((rgb2 >> 0) & 0xFF) * invAlpha);
	int g = (int)(((rgb1 >> 8) & 0xFF) * alpha + ((rgb2 >> 8) & 0xFF) * invAlpha);
	int b = (int)(((rgb1 >> 16) & 0xFF) * alpha + ((rgb2 >> 16) & 0xFF) * invAlpha);
	int a = (int)(((rgb1 >> 24) & 0xFF) * alpha + ((rgb2 >> 24) & 0xFF) * invAlpha);

	uint32_t c = clamp(a, 0, 255) << 24;
	c |= clamp(b, 0, 255) << 16;
	c |= clamp(g, 0, 255) << 8;
	c |= clamp(r, 0, 255);
	return c;
}

uint32_t alphaMul(uint32_t color, float alphaMul) {
	const uint32_t rgb = color & 0xFFFFFF;
	int32_t alpha = color >> 24;
	alpha = (int32_t)(alpha * alphaMul);
	if (alpha < 0)
		alpha = 0;
	if (alpha > 255)
		alpha = 255;
	return (alpha << 24) | rgb;
}

uint32_t rgba(float r, float g, float b, float alpha) {
	uint32_t color = (int)(alpha * 255.0f) << 24;
	color |= (int)(b * 255.0f) << 16;
	color |= (int)(g * 255.0f) << 8;
	color |= (int)(r * 255.0f);
	return color;
}

