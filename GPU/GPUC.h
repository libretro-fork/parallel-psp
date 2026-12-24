/* What system calls ask of the GPU, for C and C++ alike. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs the display lists that are ready. */
void gpu_process_lists(void);
/* A copy that may touch framebuffers: true if the GPU did all of it. */
bool gpu_memory_copy(u32 dest, u32 src, int size);
/* A fill that may be of a framebuffer: true if the GPU did all of it. */
bool gpu_memory_set(u32 dest, u8 value, int size);
/* A copy the CPU makes of what may be a decoded video frame. */
void gpu_notify_video_copy(u32 dest, u32 src, int size);
/* The CPU wrote 32-bit pixels, stride of them to a line, over what may be a framebuffer. */
void gpu_wrote_8888(u32 dest, int size, int stride);

#ifdef __cplusplus
}
#endif
