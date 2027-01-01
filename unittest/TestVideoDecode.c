/* Copyright (c) 2012- PPSSPP Project.
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>. */

#include <libretro.h>
#include "Core/HW/AvcDecoder.h"
#include "Core/HW/MediaEngine.h"
#include "GPU/ge_constants.h"
#include "unittest/UnitTest.h"

typedef struct retro_video_decode_frame frame_t;

static struct decoder_mock
{
	int opens, closes, eager, deferred, readbacks, result;
	bool fail_readback, bad_stride, bad_dimensions, drain_ready, busy_once, stable_input;
	unsigned flags;
	const uint8_t *retry_input;
	size_t retry_size;
} mock;
static u8 plane_y[8], plane_u[2], plane_v[2];

static void reset_mock(void)
{
	memset(&mock, 0, sizeof(mock));
	mock.result = 1;
	mock.drain_ready = true;
	mock.stable_input = true;
	memset(plane_y, 19, sizeof(plane_y));
	memset(plane_u, 71, sizeof(plane_u));
	memset(plane_v, 137, sizeof(plane_v));
}

static void fill_frame(frame_t *frame, bool planes)
{
	memset(frame, 0, sizeof(*frame));
	frame->width = mock.bad_dimensions ? 8 : 4;
	frame->height = 2;
	frame->hardware = true;
	if (!planes)
		return;
	frame->planes[0] = plane_y;
	frame->planes[1] = plane_u;
	frame->planes[2] = plane_v;
	frame->strides[0] = mock.bad_stride ? 3 : 4;
	frame->strides[1] = frame->strides[2] = 2;
}

static void *mock_open(void)
{
	mock.opens++;
	return &mock;
}

static void mock_close(void *decoder)
{
	(void)decoder;
	mock.closes++;
}

static int mock_decode(void *decoder, const uint8_t *data, size_t size, frame_t *frame)
{
	(void)decoder;
	(void)data;
	(void)size;
	mock.eager++;
	fill_frame(frame, true);
	return mock.result;
}

static int mock_drain(void *decoder, frame_t *frame)
{
	(void)decoder;
	fill_frame(frame, true);
	return mock.result;
}

static int mock_decode_ex(void *decoder, const uint8_t *data, size_t size, frame_t *frame, unsigned flags)
{
	(void)decoder;
	if (mock.busy_once)
	{
		mock.busy_once = false;
		mock.retry_input = data;
		mock.retry_size = size;
		return 2;
	}
	if (mock.retry_input)
	{
		mock.stable_input = data == mock.retry_input && size == mock.retry_size;
		mock.retry_input = NULL;
	}
	mock.deferred++;
	mock.flags = flags;
	fill_frame(frame, false);
	return mock.result;
}

static int mock_drain_ex(void *decoder, frame_t *frame, unsigned flags)
{
	(void)decoder;
	mock.flags = flags;
	fill_frame(frame, false);
	if (!mock.drain_ready)
		return 0;
	mock.drain_ready = false;
	return 1;
}

static int mock_get_frame(void *decoder, frame_t *frame)
{
	(void)decoder;
	mock.readbacks++;
	if (mock.fail_readback)
		return -1;
	fill_frame(frame, true);
	return 1;
}

static bool test_deferred(void)
{
	struct retro_video_decode_interface iface;
	u8 input = 0;
	memset(&iface, 0, sizeof(iface));
	iface.interface_version = 2;
	iface.open = mock_open;
	iface.close = mock_close;
	iface.decode = mock_decode;
	iface.drain = mock_drain;
	iface.decode_ex = mock_decode_ex;
	iface.drain_ex = mock_drain_ex;
	iface.get_frame = mock_get_frame;
	reset_mock();
	avc_set_frontend_decoder(&iface);
	{
		avc_decoder_t *decoder = avc_decoder_new();
		int before;

		EXPECT_TRUE(avc_decoder_decode(decoder, &input, 1, true));
		EXPECT_EQ_INT(avc_decoder_width(decoder), 4);
		EXPECT_EQ_INT(avc_decoder_height(decoder), 2);
		EXPECT_TRUE(!avc_decoder_plane(decoder, 0));
		EXPECT_EQ_INT(avc_decoder_stride(decoder, 0), 0);
		EXPECT_EQ_INT(mock.flags, RETRO_VIDEO_DECODE_DEFER_PLANES);
		/* Discard one output by decoding the next, without touching CPU planes. */
		EXPECT_TRUE(avc_decoder_decode(decoder, &input, 1, true));
		EXPECT_EQ_INT(mock.readbacks, 0);
		EXPECT_EQ_INT(mock.deferred, 2);
		EXPECT_TRUE(avc_decoder_materialize(decoder));
		EXPECT_TRUE(avc_decoder_materialize(decoder));
		EXPECT_EQ_INT(mock.readbacks, 1);
		EXPECT_EQ_INT(avc_decoder_plane(decoder, 0)[0], 19);
		EXPECT_EQ_INT(avc_decoder_stride(decoder, 0), 4);
		EXPECT_TRUE(avc_decoder_drain(decoder, true));
		EXPECT_TRUE(!avc_decoder_plane(decoder, 0));
		EXPECT_TRUE(avc_decoder_materialize(decoder));
		EXPECT_EQ_INT(mock.readbacks, 2);
		EXPECT_TRUE(!avc_decoder_drain(decoder, true));
		EXPECT_TRUE(!avc_decoder_materialize(decoder));
		EXPECT_EQ_INT(mock.readbacks, 2);
		EXPECT_TRUE(avc_decoder_decode(decoder, &input, 1, true));
		mock.fail_readback = true;
		EXPECT_TRUE(!avc_decoder_materialize(decoder));
		EXPECT_TRUE(!avc_decoder_has_frame(decoder));
		EXPECT_EQ_INT(avc_decoder_result(decoder), -2);
		EXPECT_TRUE(!avc_decoder_materialize(decoder));
		EXPECT_EQ_INT(mock.readbacks, 3);
		mock.fail_readback = false;
		EXPECT_TRUE(avc_decoder_decode(decoder, &input, 1, true));
		mock.bad_stride = true;
		EXPECT_TRUE(!avc_decoder_materialize(decoder));
		mock.bad_stride = false;
		EXPECT_TRUE(avc_decoder_decode(decoder, &input, 1, true));
		mock.bad_dimensions = true;
		EXPECT_TRUE(!avc_decoder_materialize(decoder));
		mock.bad_dimensions = false;
		avc_decoder_flush(decoder);
		EXPECT_TRUE(!avc_decoder_materialize(decoder));
		EXPECT_TRUE(avc_decoder_decode(decoder, &input, 1, false));
		EXPECT_EQ_INT(mock.eager, 1);
		before = mock.readbacks;
		EXPECT_TRUE(avc_decoder_materialize(decoder));
		EXPECT_EQ_INT(mock.readbacks, before);
		avc_decoder_free(decoder);
	}
	EXPECT_EQ_INT(mock.opens, mock.closes);
	/* A PSMF busy result must preserve the exact access unit and timestamp. */
	reset_mock();
	mock.busy_once = true;
	mock.drain_ready = false;
	{
		static const u8 pes[] = { 0, 0, 1, 0xe0, 0, 13, 0x80, 0, 0, 0, 0, 1, 0x65, 0x80, 0, 0, 1, 0x41, 0x80 };
		static const u8 padding[] = { 0, 0, 1, 0xbe, 7, 0xe7 };
		static u8 header[2048], packet[2048];
		media_engine_t *engine;

		memset(packet, 0xff, sizeof(packet));
		memcpy(header, "PSMF0015", 8);
		header[10] = header[14] = 8;  /* offset and data size: 2048, big endian. */
		header[0x81] = 1;
		header[0x82] = 0xe0;
		memcpy(packet, pes, sizeof(pes));
		memcpy(packet + sizeof(pes), padding, sizeof(padding));
		engine = media_engine_new();
		EXPECT_TRUE(media_engine_load(engine, header, (int)sizeof(header), 8192));
		EXPECT_EQ_INT(media_engine_add(engine, packet, (int)sizeof(packet)), 2048);
		EXPECT_TRUE(!media_engine_step(engine, GE_CMODE_32BIT_ABGR8888, true));
		EXPECT_TRUE(media_engine_is_busy(engine));
		EXPECT_TRUE(!media_engine_video_ended(engine));
		EXPECT_EQ_INT(media_engine_video_time(engine), 0);
		EXPECT_EQ_INT(mock.readbacks, 0);
		EXPECT_TRUE(media_engine_step(engine, GE_CMODE_32BIT_ABGR8888, true));
		EXPECT_TRUE(mock.stable_input);
		EXPECT_TRUE(!media_engine_is_busy(engine));
		EXPECT_EQ_INT(mock.readbacks, 0);
		EXPECT_EQ_INT(mock.deferred, 1);
		EXPECT_TRUE(media_engine_step(engine, GE_CMODE_32BIT_ABGR8888, false));
		EXPECT_EQ_INT(mock.readbacks, 1);
		EXPECT_EQ_INT(mock.deferred, 2);
		EXPECT_TRUE(!media_engine_step(engine, GE_CMODE_32BIT_ABGR8888, false));
		EXPECT_TRUE(media_engine_video_ended(engine));
		media_engine_free(engine);
	}
	EXPECT_EQ_INT(mock.opens, mock.closes);
	/* A v1 frontend still supplies eager planes when the core asks to defer. */
	iface.interface_version = 1;
	iface.decode_ex = NULL;
	iface.drain_ex = NULL;
	iface.get_frame = NULL;
	reset_mock();
	{
		avc_decoder_t *decoder = avc_decoder_new();
		EXPECT_TRUE(avc_decoder_decode(decoder, &input, 1, true));
		EXPECT_TRUE(avc_decoder_materialize(decoder));
		EXPECT_EQ_INT(mock.eager, 1);
		EXPECT_EQ_INT(mock.deferred, 0);
		EXPECT_EQ_INT(mock.readbacks, 0);
		avc_decoder_free(decoder);
	}
	EXPECT_EQ_INT(mock.opens, mock.closes);
	return true;
}

bool TestDeferredVideoDecode(void)
{
	const bool ok = test_deferred();
	avc_set_frontend_decoder(NULL);
	return ok;
}
