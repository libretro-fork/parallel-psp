/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <retro_posix_source.h>

#include <math.h>

#include "Core/Config.h"
#include "GPU/Common/DisplayRect.h"

void CalculateDisplayOutputRect(FRect *rc, float pixelWidth, float pixelHeight)
{
	const float origRatio = 480.0f / 272.0f;
	const float frameRatio = pixelWidth / pixelHeight;
	float outW = pixelWidth;
	float outH = pixelHeight;

	if (origRatio > frameRatio)
		outH = pixelWidth / origRatio;
	else
		outW = pixelHeight * origRatio;

	/* Ye olde 1080p hack: If the display aspect ratio is 16:9, cut off one line from the top and bottom. */
	if (g_Config.bDisplayCropTo16x9 && fabsf(frameRatio - 16.0f / 9.0f) < 0.0001f)
	{
		outW *= 272.0f / 270.0f;
		outH *= 272.0f / 270.0f;
	}

	rc->x = floorf(pixelWidth * 0.5f - outW * 0.5f);
	rc->y = floorf(pixelHeight * 0.5f - outH * 0.5f);
	rc->w = floorf(outW);
	rc->h = floorf(outH);
}
