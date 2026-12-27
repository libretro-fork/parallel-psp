/* What system calls ask of the GPU, for C and C++ alike. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "GPU/ge_constants.h"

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
/* The CPU wrote pixels of a GEBufferFormat, stride of them to a line, over what may be a framebuffer. */
void gpu_wrote_pixels(u32 dest, int size, int stride, int format);
/* Guest memory changed, and what the GPU has of it is probably old. */
void gpu_memory_changed(u32 address, int size);
/* All of it may have. */
void gpu_all_memory_changed(void);
/* For a new program, if there is a GPU. */
void gpu_reinitialize(void);

/* Frames that were recorded, run by the guest's code from that address on, which calls
 * __KernelGPUReplay. */
void gpu_replay_write_code(u32 address);
enum {
	GPU_REPLAY_DONE,   /* with the frame */
	GPU_REPLAY_ERROR,
	GPU_REPLAY_BREAK   /* to be called again right away */
};
int gpu_replay_run(const char *path);

/* Runs a display list of the core's own, with no interrupts for the game. args is a PspGeListArgs of the guest's. */
void gpu_run_own_list(u32 list, u32 end, u32 args);
/* The frames there were. */
int gpu_flip_count(void);

/* A decoded picture that stays on the GPU: a Draw::Texture. */
typedef struct gpu_video gpu_video_t;
struct video_hw_frame;

bool gpu_video_supported(void);
/* Takes the frame's lease with it, but not if it returns NULL. */
gpu_video_t *gpu_video_import(const struct video_hw_frame *frame);
void gpu_video_add_ref(gpu_video_t *video);
void gpu_video_release(gpu_video_t *video);
/* To 32-bit pixels, or as Y, Cb, Cr and nothing for each of them. stride is in pixels. */
bool gpu_video_read(gpu_video_t *video, u8 *pixels, int stride);
bool gpu_video_read_planes(gpu_video_t *video, u8 *pixels, int stride);
/* Makes it what is at the address, in 32-bit pixels. */
bool gpu_video_write(gpu_video_t *video, u32 address, int stride, int width, int height);
/* Closes a decoder once the GPU has done with its pictures. False if nothing does that. */
bool gpu_video_close_decoder(void (*close)(void *), void *decoder);

#ifdef __cplusplus
}
#endif
