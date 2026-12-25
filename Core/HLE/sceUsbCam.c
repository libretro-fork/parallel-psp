/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <stdlib.h>
#include <string.h>

#include "Common/Data/Format/JPEG.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceUsbCam.h"
#include "Core/HLE/sceUsbMic.h"

/* There is no camera: what a game gets is a red picture, as often as it should. */

typedef struct {
	int size;
	u32 unk;
	int gain;
	u32 unk2;
	int frequency;
} PspUsbCamSetupMicParam;

typedef struct {
	int size;
	int resolution;
	int jpegsize;
	int reverseflags;
	int delay;
	int complevel;
} PspUsbCamSetupStillParam;

typedef struct {
	int size;
	u32 unk;
	int resolution;
	int jpegsize;
	int complevel;
	u32 unk2;
	u32 unk3;
	int flip;
	int mirror;
	int delay;
	u32 unk4[5];
} PspUsbCamSetupStillExParam;

typedef struct {
	int size;
	int resolution;
	int framerate;
	int wb;
	int saturation;
	int brightness;
	int contrast;
	int sharpness;
	int effectmode;
	int framesize;
	u32 unk;
	int evlevel;
} PspUsbCamSetupVideoParam;

typedef struct {
	int size;
	u32 unk;
	int resolution;
	int framerate;
	u32 unk2;
	u32 unk3;
	int wb;
	int saturation;
	int brightness;
	int contrast;
	int sharpness;
	u32 unk4;
	u32 unk5;
	u32 unk6[3];
	int effectmode;
	u32 unk7;
	u32 unk8;
	u32 unk9;
	u32 unk10;
	u32 unk11;
	int framesize;
	u32 unk12;
	int evlevel;
} PspUsbCamSetupVideoExParam;

enum {
	MODE_UNUSED,
	MODE_STILL,
	MODE_VIDEO
};

enum {
	CONFIG_NONE,
	CONFIG_STILL,
	CONFIG_STILL_EX,
	CONFIG_VIDEO,
	CONFIG_VIDEO_EX
};

/* In save states as it is. */
typedef struct
{
	int mode;
	int type;
	PspUsbCamSetupMicParam mic;
	union
	{
		PspUsbCamSetupStillParam still;
		PspUsbCamSetupStillExParam still_ex;
		PspUsbCamSetupVideoParam video;
		PspUsbCamSetupVideoExParam video_ex;
	} u;
} cam_config_t;

static cam_config_t config;

/* The picture, as a JPEG. */
static u8 video_frame[40 * 1000];
static u32 video_frame_size;
static u32 next_video_frame;
/* When video capture started, which the frame clock counts from. Not saved in states, it only sets the phase. */
static u64 video_start_us;

static bool get_resolution(int *width, int *height)
{
	static const u16 sizes[9][2] = {
		{ 160, 120 }, { 176, 144 }, { 320, 240 }, { 352, 288 }, { 640, 480 },
		{ 1024, 768 }, { 1280, 960 }, { 480, 272 }, { 360, 272 }
	};
	static const u8 ex[9] = { 0, 1, 2, 3, 8, 7, 4, 5, 6 };
	int resolution;

	switch (config.type)
	{
	case CONFIG_STILL:
	case CONFIG_VIDEO:
		resolution = config.u.still.resolution;
		break;
	case CONFIG_STILL_EX:
	case CONFIG_VIDEO_EX:
		resolution = config.u.still_ex.resolution;
		break;
	default:
		return false;
	}
	if (resolution < 0 || resolution >= 9)
		return false;
	if (config.type == CONFIG_STILL_EX || config.type == CONFIG_VIDEO_EX)
		resolution = ex[resolution];
	*width  = sizes[resolution][0];
	*height = sizes[resolution][1];
	return true;
}

/* A solid red surface for camera detection (e.g., Invizimals) */
static void make_video_frame(void)
{
	int width, height, i;
	u8 *rgb;

	memset(video_frame, 0, sizeof(video_frame));
	video_frame_size = 0;
	if (!get_resolution(&width, &height))
		return;
	rgb = (u8 *)calloc(width * height, 3);
	if (!rgb)
		return;
	for (i = 0; i < width * height; i++)
		rgb[i * 3] = 255;
	video_frame_size = (u32)JpegEncodeRGB(video_frame, sizeof(video_frame), rgb, width, height, 60);
	free(rgb);
}

void __UsbCamInit(void)
{
	memset(&config, 0, sizeof(config));
	memset(video_frame, 0, sizeof(video_frame));
	video_frame_size = 0;
	next_video_frame = 0;
	video_start_us   = 0;
}

void __UsbCamDoState(PointerWrap *p)
{
	/* Older states didn't save the camera, so leave it off. */
	if (state_loading(p))
		memset(&config, 0, sizeof(config));
	if (!state_section(p, "sceUsbCam", 0, 1))
		return;
	STATE_DO(p, config);
	if (state_loading(p) && config.mode == MODE_VIDEO)
		make_video_frame();
	state_section_end(p, "sceUsbCam");
}

static bool get_param(void *param, u32 addr, u32 size)
{
	if (!IsValidRange(addr, size))
		return false;
	memcpy(param, GetPointerUnchecked(addr), size);
	return true;
}

static int sceUsbCamSetupMic(u32 paramAddr, u32 workareaAddr, int wasize)
{
	(void)workareaAddr;
	(void)wasize;
	get_param(&config.mic, paramAddr, sizeof(config.mic));
	return hleLogInfo(LOG_sceMisc, 0);
}

static int sceUsbCamStartMic(void)
{
	return hleLogInfo(LOG_sceMisc, 0, "UNIMPL");
}

static int sceUsbCamStopMic(void)
{
	return hleLogInfo(LOG_sceMisc, 0, "UNIMPL");
}

static int read_mic(u32 bufAddr, u32 size, bool block)
{
	if (!IsValidAddress(bufAddr))
		return hleLogError(LOG_sceMisc, -1, "invalid addresses");
	return hleLogDebug(LOG_sceMisc, __MicInput(size >> 1, config.mic.frequency, bufAddr, MIC_CAMERA, block));
}

static int sceUsbCamReadMicBlocking(u32 bufAddr, u32 size)
{
	return read_mic(bufAddr, size, true);
}

static int sceUsbCamReadMic(u32 bufAddr, u32 size)
{
	return read_mic(bufAddr, size, false);
}

static int sceUsbCamGetMicDataLength(void)
{
	return hleLogDebug(LOG_sceMisc, __MicReadDataLength());
}

static int sceUsbCamSetupVideo(u32 paramAddr, u32 workareaAddr, int wasize)
{
	(void)workareaAddr;
	(void)wasize;
	get_param(&config.u.video, paramAddr, sizeof(config.u.video));
	config.type = CONFIG_VIDEO;
	return hleLogDebug(LOG_sceMisc, 0);
}

static int sceUsbCamSetupVideoEx(u32 paramAddr, u32 workareaAddr, int wasize)
{
	(void)workareaAddr;
	(void)wasize;
	get_param(&config.u.video_ex, paramAddr, sizeof(config.u.video_ex));
	config.type = CONFIG_VIDEO_EX;
	return hleLogDebug(LOG_sceMisc, 0);
}

static int sceUsbCamStartVideo(void)
{
	make_video_frame();
	video_start_us = coretiming_us();
	config.mode    = MODE_VIDEO;
	return hleLogInfo(LOG_sceMisc, 0);
}

static int sceUsbCamStopVideo(void)
{
	config.mode = MODE_UNUSED;
	return hleLogInfo(LOG_sceMisc, 0);
}

/* How often the camera delivers a frame, from the framerate in the setup params
 * (PSPSDK's PSP_USBCAM_FRAMERATE_*: 3.75, 5, 7.5, 10, 15, 20, 30 and 60 fps). */
static int frame_interval_us(void)
{
	static const int intervals[] = { 266667, 200000, 133333, 100000, 66667, 50000, 33333, 16667 };
	const int framerate = config.type == CONFIG_VIDEO_EX ? config.u.video_ex.framerate : config.u.video.framerate;

	return framerate < 0 || framerate >= 8 ? 33333 : intervals[framerate];
}

static u32 read_video_frame(u32 bufAddr, u32 size)
{
	const u32 count = video_frame_size < size ? video_frame_size : size;

	if (IsValidRange(bufAddr, size))
		MemcpyToGuest(bufAddr, video_frame, count);
	return count;
}

static int sceUsbCamReadVideoFrameBlocking(u32 bufAddr, u32 size)
{
	const u32 count = read_video_frame(bufAddr, size);
	/* This blocks until the camera's next frame. Returning at once lets a high-priority capture thread
	 * (Go!Edit's bhCameraGetJpeg) spin in its read loop and starve the rest of the game. */
	const int interval = frame_interval_us();
	const int wait     = interval - (int)((coretiming_us() - video_start_us) % interval);

	return hleDelayResult(hleLogDebug(LOG_sceMisc, count), "camera frame", wait);
}

static int sceUsbCamReadVideoFrame(u32 bufAddr, u32 size)
{
	next_video_frame = read_video_frame(bufAddr, size);
	return hleLogDebug(LOG_sceMisc, 0);
}

static int sceUsbCamPollReadVideoFrameEnd(void)
{
	return hleLogVerbose(LOG_sceMisc, next_video_frame);
}

static int sceUsbCamSetupStill(u32 paramAddr)
{
	get_param(&config.u.still, paramAddr, sizeof(config.u.still));
	config.type = CONFIG_STILL;
	return hleLogInfo(LOG_sceMisc, 0, "UNIMPL");
}

static int sceUsbCamSetupStillEx(u32 paramAddr)
{
	get_param(&config.u.still_ex, paramAddr, sizeof(config.u.still_ex));
	config.type = CONFIG_STILL_EX;
	return hleLogInfo(LOG_sceMisc, 0, "UNIMPL");
}

static int sceUsbCamAutoImageReverseSW(int on)
{
	(void)on;
	return hleLogInfo(LOG_sceMisc, 0, "UNIMPL");
}

static int sceUsbCamGetLensDirection(void)
{
	return hleLogInfo(LOG_sceMisc, 0, "UNIMPL");
}

static int sceUsbCamSetReverseMode(int reverseflags)
{
	(void)reverseflags;
	return hleLogInfo(LOG_sceMisc, 0, "UNIMPL");
}

HLE_WRAP3(HLE_RET, sceUsbCamSetupMic, N, N, N)
HLE_WRAP0(HLE_RET, sceUsbCamStartMic)
HLE_WRAP0(HLE_RET, sceUsbCamStopMic)
HLE_WRAP2(HLE_RET, sceUsbCamReadMicBlocking, N, N)
HLE_WRAP2(HLE_RET, sceUsbCamReadMic, N, N)
HLE_WRAP0(HLE_RET, sceUsbCamGetMicDataLength)
HLE_WRAP3(HLE_RET, sceUsbCamSetupVideo, N, N, N)
HLE_WRAP3(HLE_RET, sceUsbCamSetupVideoEx, N, N, N)
HLE_WRAP0(HLE_RET, sceUsbCamStartVideo)
HLE_WRAP0(HLE_RET, sceUsbCamStopVideo)
HLE_WRAP2(HLE_RET, sceUsbCamReadVideoFrameBlocking, N, N)
HLE_WRAP2(HLE_RET, sceUsbCamReadVideoFrame, N, N)
HLE_WRAP0(HLE_RET, sceUsbCamPollReadVideoFrameEnd)
HLE_WRAP1(HLE_RET, sceUsbCamSetupStill, N)
HLE_WRAP1(HLE_RET, sceUsbCamSetupStillEx, N)
HLE_WRAP1(HLE_RET, sceUsbCamAutoImageReverseSW, N)
HLE_WRAP0(HLE_RET, sceUsbCamGetLensDirection)
HLE_WRAP1(HLE_RET, sceUsbCamSetReverseMode, N)

static const HLEFunction sceUsbCam[] = {
	{ 0X03ED7A82, &Wrap_sceUsbCamSetupMic,              "sceUsbCamSetupMic",                       'i', "xxi" },
	{ 0X2E930264, NULL,                                    "sceUsbCamSetupMicEx",                     '?', "" },
	{ 0X82A64030, &Wrap_sceUsbCamStartMic,                "sceUsbCamStartMic",                       'i', "" },
	{ 0X5145868A, &Wrap_sceUsbCamStopMic,                 "sceUsbCamStopMic",                        'i', "" },
	{ 0X36636925, &Wrap_sceUsbCamReadMicBlocking,        "sceUsbCamReadMicBlocking",                'i', "xx" },
	{ 0X3DC0088E, &Wrap_sceUsbCamReadMic,                "sceUsbCamReadMic",                        'i', "xx" },
	{ 0XB048A67D, NULL,                                    "sceUsbCamWaitReadMicEnd",                 '?', "" },
	{ 0XF8847F60, NULL,                                    "sceUsbCamPollReadMicEnd",                 '?', "" },
	{ 0X5778B452, &Wrap_sceUsbCamGetMicDataLength,        "sceUsbCamGetMicDataLength",               'i', "" },
	{ 0X08AEE98A, NULL,                                    "sceUsbCamSetMicGain",                     '?', "" },

	{ 0X17F7B2FB, &Wrap_sceUsbCamSetupVideo,            "sceUsbCamSetupVideo",                     'i', "xxi" },
	{ 0XCFE9E999, &Wrap_sceUsbCamSetupVideoEx,          "sceUsbCamSetupVideoEx",                   'i', "xxi" },
	{ 0X574A8C3F, &Wrap_sceUsbCamStartVideo,              "sceUsbCamStartVideo",                     'i', "" },
	{ 0X6CF32CB9, &Wrap_sceUsbCamStopVideo,               "sceUsbCamStopVideo",                      'i', "" },
	{ 0X7DAC0C71, &Wrap_sceUsbCamReadVideoFrameBlocking, "sceUsbCamReadVideoFrameBlocking",         'i', "xx" },
	{ 0X99D86281, &Wrap_sceUsbCamReadVideoFrame,         "sceUsbCamReadVideoFrame",                 'i', "xx" },
	{ 0XF90B2293, NULL,                                    "sceUsbCamWaitReadVideoFrameEnd",          '?', "" },
	{ 0X41E73E95, &Wrap_sceUsbCamPollReadVideoFrameEnd,   "sceUsbCamPollReadVideoFrameEnd",          'i', "" },
	{ 0XDF9D0C92, NULL,                                    "sceUsbCamGetReadVideoFrameSize",          '?', "" },

	{ 0X3F0CF289, &Wrap_sceUsbCamSetupStill,              "sceUsbCamSetupStill",                     'i', "x" },
	{ 0X0A41A298, &Wrap_sceUsbCamSetupStillEx,            "sceUsbCamSetupStillEx",                   'i', "x" },
	{ 0X61BE5CAC, NULL,                                    "sceUsbCamStillInputBlocking",             '?', "" },
	{ 0XFB0A6C5D, NULL,                                    "sceUsbCamStillInput",                     '?', "" },
	{ 0X7563AFA1, NULL,                                    "sceUsbCamStillWaitInputEnd",              '?', "" },
	{ 0X1A46CFE7, NULL,                                    "sceUsbCamStillPollInputEnd",              '?', "" },
	{ 0XA720937C, NULL,                                    "sceUsbCamStillCancelInput",               '?', "" },
	{ 0XE5959C36, NULL,                                    "sceUsbCamStillGetInputLength",            '?', "" },

	{ 0XF93C4669, &Wrap_sceUsbCamAutoImageReverseSW,      "sceUsbCamAutoImageReverseSW",             'i', "i" },
	{ 0X11A1F128, NULL,                                    "sceUsbCamGetAutoImageReverseState",       '?', "" },
	{ 0X4C34F553, &Wrap_sceUsbCamGetLensDirection,        "sceUsbCamGetLensDirection",               'i', "" },

	{ 0X383E9FA8, NULL,                                    "sceUsbCamGetSaturation",                  '?', "" },
	{ 0X6E205974, NULL,                                    "sceUsbCamSetSaturation",                  '?', "" },
	{ 0X70F522C5, NULL,                                    "sceUsbCamGetBrightness",                  '?', "" },
	{ 0X4F3D84D5, NULL,                                    "sceUsbCamSetBrightness",                  '?', "" },
	{ 0XA063A957, NULL,                                    "sceUsbCamGetContrast",                    '?', "" },
	{ 0X09C26C7E, NULL,                                    "sceUsbCamSetContrast",                    '?', "" },
	{ 0XFDB68C23, NULL,                                    "sceUsbCamGetSharpness",                   '?', "" },
	{ 0X622F83CC, NULL,                                    "sceUsbCamSetSharpness",                   '?', "" },
	{ 0X994471E0, NULL,                                    "sceUsbCamGetImageEffectMode",             '?', "" },
	{ 0XD4876173, NULL,                                    "sceUsbCamSetImageEffectMode",             '?', "" },
	{ 0X2BCD50C0, NULL,                                    "sceUsbCamGetEvLevel",                     '?', "" },
	{ 0X1D686870, NULL,                                    "sceUsbCamSetEvLevel",                     '?', "" },
	{ 0XD5279339, NULL,                                    "sceUsbCamGetReverseMode",                 '?', "" },
	{ 0X951BEDF5, &Wrap_sceUsbCamSetReverseMode,          "sceUsbCamSetReverseMode",                 'i', "i" },
	{ 0X9E8AAF8D, NULL,                                    "sceUsbCamGetZoom",                        '?', "" },
	{ 0XC484901F, NULL,                                    "sceUsbCamSetZoom",                        '?', "" },
	{ 0XAA7D94BA, NULL,                                    "sceUsbCamGetAntiFlicker",                 '?', "" },
	{ 0X6784E6A8, NULL,                                    "sceUsbCamSetAntiFlicker",                 '?', "" },

	{ 0XD293A100, NULL,                                    "sceUsbCamRegisterLensRotationCallback",   '?', "" },
	{ 0X41EE8797, NULL,                                    "sceUsbCamUnregisterLensRotationCallback", '?', "" },
};

void Register_sceUsbCam(void)
{
	RegisterHLEModule("sceUsbCam", ARRAY_SIZE(sceUsbCam), sceUsbCam);
}
