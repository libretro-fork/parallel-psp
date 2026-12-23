// Copyright (c) 2020- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.
#include "ppsspp_config.h"
#include "Camera.h"
#include "Core/Config.h"

#include "Common/Data/Format/JPEG.h"

void __cameraDummyImage(int width, int height, unsigned char** outData, int* outLen) {
	unsigned char *rgbData = (unsigned char *)malloc(3 * width * height);
	if (!rgbData) {
		*outData = nullptr;
		return;
	}

	// Generate a solid RED surface for camera detection (e.g., Invizimals)
	// RGB: (255, 0, 0) = Red
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			rgbData[3 * (y * width + x) + 0] = 255;  // Red channel: full intensity
			rgbData[3 * (y * width + x) + 1] = 0;    // Green channel: off
			rgbData[3 * (y * width + x) + 2] = 0;    // Blue channel: off
		}
	}

	const size_t bound = JpegEncodeBound(width, height);
	*outData = (unsigned char*)malloc(bound);
	*outLen = *outData ? (int)JpegEncodeRGB(*outData, bound, rgbData, width, height, 60) : 0;
	free(rgbData);
	if (*outLen > 0) {
		// The bound is the worst case, many times what a flat picture takes.
		unsigned char *fitted = (unsigned char *)realloc(*outData, *outLen);
		if (fitted)
			*outData = fitted;
	}
}
