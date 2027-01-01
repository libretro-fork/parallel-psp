/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
 * The temporal upscaler's request, jitter and motion vector matching
 * (GPU/Common/temporal_upscaler.h), without a renderer. */
#include <math.h>
#include <string.h>

#include "GPU/Common/temporal_upscaler.h"
#include "unittest/UnitTest.h"

static struct retro_hw_upscaler_request g_request;
static bool g_requested;
static struct retro_hw_upscaler_inputs g_inputs;
static int g_inputCalls;

static bool GetRequest(void *context, struct retro_hw_upscaler_request *request)
{
	(void)context;
	if (g_requested)
		*request = g_request;
	return g_requested;
}

static void SetInputs(void *context, const struct retro_hw_upscaler_inputs *inputs)
{
	(void)context;
	g_inputs = *inputs;
	g_inputCalls++;
}

/* A triangle on the PSP's screen, moved right by x. */
static tu_draw_desc_t Triangle(const float *positions, float x, uint64_t signature)
{
	tu_draw_desc_t d;
	memset(&d, 0, sizeof(d));
	d.positions = positions;
	d.stride = 3 * sizeof(float);
	d.vertex_count = 3;
	d.to_screen[0] = d.to_screen[5] = d.to_screen[10] = d.to_screen[15] = 1.0f;
	d.to_screen[12] = x;
	d.scale_x = 2.0f / 480.0f;
	d.scale_y = 2.0f / 272.0f;
	d.viewport[2] = 960.0f;
	d.viewport[3] = 544.0f;
	d.scissor[2] = 960;
	d.scissor[3] = 544;
	d.signature = signature;
	d.depth = TU_DEPTH_GEQUAL;
	return d;
}

static void Record(const float *positions, float x, uint64_t signature)
{
	const tu_draw_desc_t d = Triangle(positions, x, signature);
	tu_record(&d);
}

/* Where a position lands, in pixels of a 960x544 frame. */
static void ToPixels(const float m[16], const float *p, float *x, float *y)
{
	const float cx = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
	const float cy = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
	const float cw = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15];
	*x = (cx / cw * 0.5f + 0.5f) * 960.0f;
	*y = (cy / cw * 0.5f + 0.5f) * 544.0f;
}
bool TestTemporalUpscaler(void)
{
	static const float first[9] = { 100, 100, 1000, 200, 100, 1000, 100, 200, 1000 };
	static const float second[9] = { 100, 110, 1000, 200, 110, 1000, 100, 210, 1000 };
	struct retro_hw_render_upscaler_interface iface;
	struct retro_hw_upscaler_image none;
	float written[6 * 8];
	uint32_t fb, back;
	tu_frame_t frame;
	float jitterX, jitterY, x, y, px, py, nextJitterX, nextJitterY, shownJitterX;
	int i;

	memset(&iface, 0, sizeof(iface));
	memset(&none, 0, sizeof(none));
	memset(written, 0, sizeof(written));
	iface.interface_version = RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION;
	iface.get_request = GetRequest;
	iface.set_inputs = SetInputs;
	memset(&g_request, 0, sizeof(g_request));
	g_request.output_width = 1920;
	g_request.output_height = 1088;
	g_request.render_width = 960;
	g_request.render_height = 540;
	g_request.min_render_width = 480;
	g_request.min_render_height = 270;
	g_request.max_render_width = 1920;
	g_request.max_render_height = 1088;
	g_requested = true;
	g_inputCalls = 0;

	/* No interface, or a renderer that draws no vectors: no request is taken. */
	tu_set_interface(NULL);
	tu_set_supported(false);
	EXPECT_EQ_INT(tu_poll_factor(10), 0);
	tu_set_interface(&iface);
	EXPECT_EQ_INT(tu_poll_factor(10), 0);
	tu_set_supported(true);
	/* 960 wide is asked for: twice the PSP's 480. */
	EXPECT_EQ_INT(tu_poll_factor(10), 2);
	EXPECT_TRUE(tu_active());
	/* A request no scale fits. */
	g_request.min_render_width = 500;
	g_request.max_render_width = 900;
	EXPECT_EQ_INT(tu_poll_factor(10), 0);
	g_request.min_render_width = 480;
	g_request.max_render_width = 1920;
	g_request.render_width = 1500;
	EXPECT_EQ_INT(tu_poll_factor(10), 3);
	g_request.render_width = 960;
	EXPECT_EQ_INT(tu_poll_factor(10), 2);

	fb = 0x04000000;

	/* A framebuffer not displayed yet, or at another scale, is not jittered or kept. */
	tu_begin_draw(fb, false, 2);
	EXPECT_FALSE(tu_recording());
	tu_begin_draw(fb, true, 1);
	EXPECT_FALSE(tu_recording());
	EXPECT_FALSE(tu_resolve(fb, 2, 0, 0, 960, 544, &frame));

	/* The first frame: nothing to match, everything stands still, history starts over. */
	tu_begin_draw(fb, true, 2);
	EXPECT_TRUE(tu_recording());
	tu_jitter(&jitterX, &jitterY);
	EXPECT_TRUE(fabs(jitterX) <= 0.25f && fabs(jitterY) <= 0.25f);
	Record(first, 0.0f, 1);
	EXPECT_TRUE(tu_resolve(fb, 2, 0, 0, 960, 544, &frame));
	EXPECT_EQ_INT(frame.num_draws, 1);
	EXPECT_EQ_INT(frame.num_vertices, 3);
	EXPECT_TRUE(frame.reset);
	EXPECT_TRUE(frame.depth_inverted);
	EXPECT_APPROX_EQ_FLOAT(frame.jitter_x, jitterX * 2.0f);
	EXPECT_APPROX_EQ_FLOAT(frame.jitter_y, jitterY * 2.0f);
	EXPECT_APPROX_EQ_FLOAT(frame.scale_x, 480.0f);
	EXPECT_APPROX_EQ_FLOAT(frame.scale_y, 272.0f);
	ToPixels(frame.draws[0].cur, first, &x, &y);
	ToPixels(frame.draws[0].prev, first, &px, &py);
	EXPECT_TRUE(px == x && py == y);
	/* PSP (100, 100) at twice the size, moved by the jitter. */
	EXPECT_TRUE(fabs(x - (200.0f + frame.jitter_x)) < 0.01f && fabs(y - (200.0f + frame.jitter_y)) < 0.01f);
	tu_submit(&none, &none, &frame);
	EXPECT_EQ_INT(g_inputCalls, 1);
	EXPECT_TRUE((g_inputs.flags & RETRO_HW_UPSCALER_RESET) != 0);
	EXPECT_TRUE((g_inputs.flags & RETRO_HW_UPSCALER_DEPTH_INVERTED) != 0);

	/* The next: the same draw 3 PSP pixels right by its matrix and 10 down by its
	 * vertices, and one never seen. The jitter differs and is in neither vector. */
	tu_begin_draw(fb, true, 2);
	tu_jitter(&nextJitterX, &nextJitterY);
	EXPECT_TRUE(nextJitterX != jitterX || nextJitterY != jitterY);
	Record(second, 3.0f, 1);
	Record(first, 50.0f, 2);
	EXPECT_TRUE(tu_resolve(fb, 2, 0, 0, 960, 544, &frame));
	EXPECT_EQ_INT(frame.num_draws, 2);
	EXPECT_FALSE(frame.reset);
	EXPECT_EQ_INT(frame.num_vertices, 6);
	/* Where a vertex is and where it was, written side by side as a renderer takes them. */
	tu_frame_vertices(written, 8 * sizeof(float), written + 4, 8 * sizeof(float));
	ToPixels(frame.draws[0].cur, written, &x, &y);
	ToPixels(frame.draws[0].prev, written + 4, &px, &py);
	EXPECT_TRUE(fabs((px - x) + 6.0f) < 0.01f && fabs((py - y) + 20.0f) < 0.01f);
	ToPixels(frame.draws[1].cur, written + 3 * 8, &x, &y);
	ToPixels(frame.draws[1].prev, written + 3 * 8 + 4, &px, &py);
	EXPECT_TRUE(fabs(px - x) < 0.001f && fabs(py - y) < 0.001f);

	/* Shown again with nothing drawn: the same jitter, no motion. */
	shownJitterX = frame.jitter_x;
	EXPECT_TRUE(tu_resolve(fb, 2, 0, 0, 960, 544, &frame));
	EXPECT_EQ_INT(frame.num_draws, 0);
	EXPECT_APPROX_EQ_FLOAT(frame.jitter_x, shownJitterX);

	/* Two draws sent alike are matched in the order sent. */
	tu_begin_draw(fb, true, 2);
	Record(first, 0.0f, 7);
	Record(first, 100.0f, 7);
	EXPECT_TRUE(tu_resolve(fb, 2, 0, 0, 960, 544, &frame));
	tu_begin_draw(fb, true, 2);
	Record(first, 1.0f, 7);
	Record(first, 102.0f, 7);
	EXPECT_TRUE(tu_resolve(fb, 2, 0, 0, 960, 544, &frame));
	EXPECT_EQ_INT(frame.num_draws, 2);
	ToPixels(frame.draws[0].cur, first, &x, &y);
	ToPixels(frame.draws[0].prev, first, &px, &py);
	EXPECT_TRUE(fabs((px - x) + 2.0f) < 0.01f);
	ToPixels(frame.draws[1].cur, first, &x, &y);
	ToPixels(frame.draws[1].prev, first, &px, &py);
	EXPECT_TRUE(fabs((px - x) + 4.0f) < 0.01f);

	/* Games draw into two framebuffers in turn: a draw was where the frame shown before
	 * had it, in the other, not where this one had it two frames ago. */
	back = 0x04088000;
	tu_reset();
	for (i = 0; i < 6; i++)
	{
		const uint32_t target = i & 1 ? back : fb;
		tu_begin_draw(target, true, 2);
		Record(i & 1 ? second : first, 5.0f * i, 7);
		EXPECT_TRUE(tu_resolve(target, 2, 0, 0, 960, 544, &frame));
		EXPECT_EQ_INT(frame.num_draws, 1);
		if (i == 0)
			continue;
		tu_frame_vertices(written, 8 * sizeof(float), written + 4, 8 * sizeof(float));
		ToPixels(frame.draws[0].cur, written, &x, &y);
		ToPixels(frame.draws[0].prev, written + 4, &px, &py);
		/* Right and down by 5 and 10 PSP pixels: the way back is to the left and up. */
		EXPECT_TRUE(fabs((px - x) + 10.0f) < 0.01f);
		EXPECT_TRUE(fabs((py - y) - (i & 1 ? -20.0f : 20.0f)) < 0.01f);
		/* Shown for a second frame, as at 30 a second. */
		EXPECT_TRUE(tu_resolve(target, 2, 0, 0, 960, 544, &frame));
		EXPECT_EQ_INT(frame.num_draws, 0);
	}
	/* Back to the other without drawing it, then a new one: nothing says where that was. */
	EXPECT_TRUE(tu_resolve(fb, 2, 0, 0, 960, 544, &frame));
	EXPECT_EQ_INT(frame.num_draws, 0);
	tu_begin_draw(back, true, 2);
	Record(first, 60.0f, 7);
	EXPECT_TRUE(tu_resolve(back, 2, 0, 0, 960, 544, &frame));
	tu_frame_vertices(written, 8 * sizeof(float), written + 4, 8 * sizeof(float));
	ToPixels(frame.draws[0].cur, written, &x, &y);
	ToPixels(frame.draws[0].prev, written + 4, &px, &py);
	EXPECT_TRUE(fabs(px - x) < 0.001f && fabs(py - y) < 0.001f);

	/* A reset starts the history over; a frame shown from an offset moves its scissor. */
	tu_reset();
	tu_begin_draw(fb, true, 2);
	Record(first, 0.0f, 7);
	EXPECT_TRUE(tu_resolve(fb, 2, 32, 0, 960, 544, &frame));
	EXPECT_TRUE(frame.reset);
	EXPECT_EQ_INT(frame.draws[0].scissor[2], 928);
	EXPECT_APPROX_EQ_FLOAT(frame.draws[0].viewport[0], -32.0f);

	/* The request gone, frames are drawn as ever. */
	g_requested = false;
	EXPECT_EQ_INT(tu_poll_factor(10), 0);
	EXPECT_FALSE(tu_begin_draw(fb, true, 2));
	EXPECT_FALSE(tu_recording());
	tu_set_supported(false);
	tu_set_interface(NULL);
	return true;
}
