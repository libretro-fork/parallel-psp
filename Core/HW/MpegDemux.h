/* This is a simple version MpegDemux that can get media's audio stream.
 * Thanks to JPCSP project. */

#pragma once

#include "Core/HW/BufferQueue.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mpeg_demux mpeg_demux_t;

/* For size bytes at a time, of which the first offset are no packets. NULL without memory. */
mpeg_demux_t *mpeg_demux_new(int size, int offset);
void mpeg_demux_free(mpeg_demux_t *d);

/* All of it, or if there isn't the space nothing and false. */
bool mpeg_demux_add(mpeg_demux_t *d, const u8 *data, int size);
/* How much can be added. */
int mpeg_demux_space(const mpeg_demux_t *d);
/* Takes the audio out of what was added. False if nothing in it looks like a stream. */
bool mpeg_demux_run(mpeg_demux_t *d, int channel);
void mpeg_demux_set_channel(mpeg_demux_t *d, int channel);

/* The size of the next frame, 0 if there is none, and what it says of itself. The frame lies in the
 * queue until more is demuxed. */
int mpeg_demux_next_frame(mpeg_demux_t *d, const u8 **frame, int *code1, int *code2, s64 *pts);
bool mpeg_demux_has_frame(mpeg_demux_t *d);

void mpeg_demux_state(PointerWrap *p, mpeg_demux_t *d);

#ifdef __cplusplus
}
#endif
