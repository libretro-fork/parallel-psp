/* What system calls ask of the GPU, for C and C++ alike. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"
#include "GPU/DisplayList.h"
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
/* What framebuffers have there, into the guest's memory. */
void gpu_read_back(u32 address, int size);
/* The same for what is a framebuffer already, or its depth. */
void gpu_copy_onto_itself(u32 address, int size, bool depth);
/* The guest's memory into a framebuffer: its colors, or the stencil only. */
void gpu_write_color(u32 address, int size);
void gpu_write_stencil(u32 address, int size);
/* What there is to draw yet with what is in memory now. */
void gpu_flush(void);
/* What is drawn in the background goes to memory. Nothing before there is a GPU. */
void gpu_flush_pending(void);
/* The CPU changed memory for sure. */
void gpu_memory_written(u32 address, int size);
/* A texture changed for sure, even if it looks the same. */
void gpu_texture_rewritten(u32 address, int size);
/* A copy the CPU makes of what may be a decoded video frame. */
void gpu_notify_video_copy(u32 dest, u32 src, int size);
/* The CPU wrote pixels of a GEBufferFormat, stride of them to a line, over what may be a framebuffer. */
void gpu_wrote_pixels(u32 dest, int size, int stride, int format);
/* Guest memory changed, and what the GPU has of it is probably old. */
void gpu_memory_changed(u32 address, int size);
/* All of it may have. */
void gpu_all_memory_changed(void);
/* The one that draws, a GPUCORE_*, with what sceDisplay shows. False if the frontend's context isn't good for it. From
 * the thread that goes on to draw. */
bool gpu_start(int core);
void gpu_stop(void);
/* The frontend's draw context, for gpu_start(). NULL if there is no frontend */
struct DrawContext;
extern struct DrawContext *(*gpu_frontend_draw)(void);

/* What the frontend tells it. All of these need a GPU. */
void gpu_device_lost(void);
void gpu_device_restore(struct DrawContext *draw);
void gpu_notify_config_changed(void);
void gpu_notify_display_resized(void);
void gpu_notify_render_resized(void);
/* A frame of the host's: what the guest draws goes into it. It can be left open for another run. */
void gpu_begin_host_frame(void);
void gpu_continue_host_frame(void);
void gpu_end_host_frame(void);
/* Then what sceDisplay shows, first to where it is to be shown from */
void gpu_prepare_display(void);
void gpu_show_display(void);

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
void gpu_replay_unload(void);
/* What that needs of display lists: a new one, with no interrupts for the game, and to let it go on. run is whether the
 * GPU has something to do then, which is left to the caller. */
u32 gpu_replay_enqueue(u32 list, u32 stall, bool *run);
void gpu_replay_update_stall(u32 list, u32 stall, bool *run);
/* When one is done, -1 if that isn't known */
s64 gpu_list_ticks(u32 list);

/* Display lists, by their number: what sceGe is made of. The queue goes on after those that let it. The same
 * errors as sceGe's. */
struct PspGeListArgs;
DisplayList *gpu_list(int list);
u32 gpu_list_enqueue(u32 list, u32 stall, int sub_intr_base, const struct PspGeListArgs *args, bool head);
u32 gpu_list_dequeue(int list);
u32 gpu_list_update_stall(int list, u32 stall);
int gpu_list_sync(int list, int mode);
u32 gpu_draw_sync(int mode);
u32 gpu_continue(void);
u32 gpu_break(int mode);
void gpu_interrupt_start(int list);
void gpu_interrupt_end(int list);
/* type is one of GPU_SYNC_*. */
void gpu_sync_end(int type, int list, bool woke_threads);
/* The game knows that it's done with drawing: textures may have changed since. */
void gpu_synced(void);
/* That, and the threads that waited for it go on. */
void gpu_waiters_done(void);
bool gpu_busy(void);
/* The commands and matrices, 512 words. NULL only makes the ones there are count again. */
void gpu_save_context(u32 *context);
void gpu_restore_context(const u32 *context);
/* As the game sees them. False for no GE_MTX_*. */
bool gpu_get_matrix(int type, u32 *matrix);
/* The same with what makes them commands. False without a GPU, too. */
bool gpu_get_matrix_commands(int type, u32 *matrix, u32 command);
/* The game sees those of gstate again. */
void gpu_reset_matrices(void);
u32 gpu_get_command(int cmd);
int gpu_get_stack(int index, u32 stack);
u32 gpu_set_address_translation(u32 value);

/* What sceDisplay shows. */
void gpu_show_framebuffer(u32 address, int stride, int format);
/* Whether there is something new in it, or in the one that is drawn to. */
bool gpu_framebuffer_dirty(void);
bool gpu_framebuffer_really_dirty(void);
void gpu_set_framebuffer_dirty(bool dirty);
/* What is still to be drawn */
void gpu_finish_drawing(void);
/* Without framebuffers of its own (Skip Buffer Effects) */
bool gpu_draws_to_output(void);
/* The game shows one that the frontend hasn't had yet. */
bool gpu_picture_done(void);
void gpu_count_flip(void);
/* Whether the next frame isn't drawn. */
void gpu_skip_frame(bool skip);
/* The end of a frame of the guest's. */
void gpu_psp_frame(void);
/* The registers, and what the rest of the GPU has. */
void gpu_state_do_state(PointerWrap *p);
void gpu_do_state(PointerWrap *p);

/* Runs a display list of the core's own, with no interrupts for the game. args is a PspGeListArgs of the guest's. */
void gpu_run_own_list(u32 list, u32 end, u32 args);
/* The frames there were. */
int gpu_flip_count(void);

/* A decoded picture that stays on the GPU: a DrawTexture. */
typedef struct gpu_video gpu_video_t;
struct video_hw_frame;

bool gpu_video_supported(void);
/* Whether the address is of a video the CPU decodes, and how many of those there are */
bool gpu_is_video(u32 address);
int gpu_video_count(void);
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
