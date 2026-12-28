// Copyright (c) 2026- PPSSPP Project.
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.
//
// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/
//
// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include "ext/basis_universal/basisu_transcoder.h"

#include "GPU/Common/Ktx2.h"

struct ktx2 {
	basist::ktx2_transcoder transcoder;
	basist::ktx2_transcoder_state state;
};

ktx2_t *ktx2_open(const u8 *data, size_t size) {
	// Makes tables, once.
	static const bool started = (basist::basisu_transcoder_init(), true);
	(void)started;

	ktx2_t *ktx = new ktx2_t();
	if (size > 0xFFFFFFFFU || !ktx->transcoder.init(data, (uint32_t)size) ||
		!(ktx->transcoder.is_etc1s() || ktx->transcoder.is_uastc()) || ktx->transcoder.get_layers() > 1 || !ktx->transcoder.start_transcoding()) {
		delete ktx;
		return nullptr;
	}
	return ktx;
}

void ktx2_close(ktx2_t *ktx) {
	delete ktx;
}

int ktx2_level_count(const ktx2_t *ktx) {
	return (int)ktx->transcoder.get_levels();
}

bool ktx2_is_etc1s(const ktx2_t *ktx) {
	return ktx->transcoder.is_etc1s();
}

size_t ktx2_level_size(ktx2_t *ktx, int level, replaced_format_t format, int *width, int *height) {
	basist::ktx2_image_level_info info{};
	if (!ktx->transcoder.get_image_level_info(info, level, 0, 0))
		return 0;
	*width = info.m_orig_width;
	*height = info.m_orig_height;
	const int blockSize = replaced_block_size(format);
	return blockSize ? (size_t)info.m_total_blocks * blockSize : (size_t)info.m_orig_width * info.m_orig_height * 4;
}

bool ktx2_decode(ktx2_t *ktx, int level, replaced_format_t format, u8 *out, size_t size) {
	basist::transcoder_texture_format target;
	switch (format) {
	case REPLACED_BC1: target = basist::transcoder_texture_format::cTFBC1; break;
	case REPLACED_BC7: target = basist::transcoder_texture_format::cTFBC7_RGBA; break;
	case REPLACED_ETC2: target = basist::transcoder_texture_format::cTFETC1_RGB; break;
	case REPLACED_ASTC: target = basist::transcoder_texture_format::cTFASTC_4x4_RGBA; break;
	default: target = basist::transcoder_texture_format::cTFRGBA32; break;
	}

	basist::ktx2_image_level_info info{};
	int width, height;
	if (!ktx->transcoder.get_image_level_info(info, level, 0, 0) || size < ktx2_level_size(ktx, level, format, &width, &height))
		return false;
	const bool blocks = replaced_block_size(format) != 0;
	ktx->state.clear();
	return ktx->transcoder.transcode_image_level(level, 0, 0, out, blocks ? info.m_total_blocks : info.m_orig_width * info.m_orig_height,
		target, 0, blocks ? info.m_num_blocks_x : info.m_orig_width, height, -1, -1, &ktx->state);
}
