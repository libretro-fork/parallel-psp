/* Where the emulated machine's sound goes. */

#pragma once

#include "Common/CommonTypes.h"

/* Stereo at 44100 Hz. The samples can be out of the range of 16 bits. */
void audio_output_push(const s32 *samples, int frames);
/* Drops what was not played yet. */
void audio_output_clear(void);
