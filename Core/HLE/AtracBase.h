/* The two ways to play Atrac3 and Atrac3+: AtracCtx2.c, which keeps everything in the game's memory as the
 * PSP does, and the older AtracCtx.c, for old states and where the library has no memory. */

#pragma once

#include "Core/HLE/sceAudiocodec.h"
#include "Core/HW/AudioDecoder.h"
#include "Core/MemMapC.h"
#include "Core/Util/AtracTrack.h"

/* The "state" member of SceAtracIdInfo. */
typedef enum
{
	ATRAC_STATUS_UNINITIALIZED = 0,  /* bad state */

	ATRAC_STATUS_NO_DATA = 1,

	/* The entire file is loaded into memory, no further file access needed. */
	ATRAC_STATUS_ALL_DATA_LOADED = 2,

	/* The buffer is sized to fit the entire file, but it's only partially loaded, so you can start playback before loading the whole file. */
	ATRAC_STATUS_HALFWAY_BUFFER = 3,

	/* In these ones, the buffer is smaller than the file, and data is streamed into it as needed for playback.
	 * These are the most complex modes, both to implement and use. */
	ATRAC_STATUS_STREAMED_WITHOUT_LOOP = 4,
	ATRAC_STATUS_STREAMED_LOOP_FROM_END = 5,
	/* This means there's additional audio after the loop.
	 * i.e. ~~before loop~~ [ ~~this part loops~~ ] ~~after loop~~
	 * The "fork in the road" means a second buffer is needed for the second path. */
	ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER = 6,

	/* In this mode, the only API to call is sceAtracLowLevelDecode, which decodes a stream packet by packet without any other metadata. */
	ATRAC_STATUS_LOW_LEVEL = 8,

	/* This mode is for using an Atrac context as the audio source for an sceSas channel. Not used a lot (Sol Trigger). */
	ATRAC_STATUS_FOR_SCESAS = 16,

	/* Bitwise-and the status with this to check for any of the streaming modes in a single test. */
	ATRAC_STATUS_STREAMED_MASK = 4
} AtracStatus;

typedef struct
{
	s32 decodePos;        /* Sample position in the song that we'll next be decoding from. */
	s32 endSample;        /* Last sample index of the track. */
	s32 loopStart;        /* Start of the loop (sample index) */
	s32 loopEnd;          /* End of the loop (sample index) */
	s32 firstValidSample; /* Seems to be the number of skipped samples at the start. After SetID, decodePos will match this. Was previously misnamed 'samplesPerChan'. */
	u8 numSkipFrames;      /* This is 1 for a single frame when a loop is triggered, otherwise seems to stay at 0. Likely mis-named. */
	u8 state;             /* State enum, see AtracStatus. */
	u8 curBuffer;         /* Current buffer (1 == second, 2 == done?) Previously unk */
	u8 numChan;           /* Number of audio channels, usually 2 but 1 is possible. */
	u16 sampleSize;       /* Size in bytes of an encoded audio frame. */
	u16 codec;            /* Codec. 0x1000 is Atrac3+, 0x1001 is Atrac3. See the PSP_CODEC_ enum (only these two are supported). */
	s32 dataOff;          /* File offset in bytes where the Atrac3+ frames start appearing. The first dummy packet starts here. */
	s32 curFileOff;       /* File offset in bytes corresponding to the start of next packet that will be *decoded* (on the next call to sceAtracDecodeData). */
	s32 fileDataEnd;      /* File size in bytes. */
	s32 loopNum;          /* Current loop counter. If 0, will not loop. -1 loops for ever, positive numbers get decremented on the loop end. So to play a song 3 times and then end, set this to 2. */
	s32 streamDataByte;   /* Number of bytes of queued/buffered/uploaded data. In full and half-way modes, this isn't decremented as you decode. */
	s32 streamOff;        /* Streaming modes only: The byte offset inside the RAM buffer where sceAtracDecodeData will read from next. ONLY points to even packet boundaries. */
	s32 secondStreamOff;  /* A kind of stream position in the secondary buffer. */
	u32 buffer;           /* Address in RAM of the main buffer. */
	u32 secondBuffer;     /* Address in RAM of the second buffer, or 0 if not used. */
	u32 bufferByte;       /* Size in bytes of the main buffer. */
	u32 secondBufferByte; /* Size in bytes of the second buffer. */
	/* Offset 72 here.
	 * make sure the size is 128 */
	u32 unk[14];
} SceAtracIdInfo;

/* One of these structs is allocated for each Atrac context.
 * The raw codec state is stored in 'codec'.
 * The internal playback state is stored in 'info', and that is used for all state keeping in AtracCtx2.c,
 * imitating what happens on hardware as closely as possible. Both are 128 bytes. */
typedef struct
{
	SceAudiocodecCodec codec;
	SceAtracIdInfo info;
} SceAtracContext;

typedef struct
{
	u32 writePosPtr;
	u32 writableBytes;
	u32 minWriteBytes;
	u32 filePos;
} AtracSingleResetBufferInfo;

typedef struct
{
	AtracSingleResetBufferInfo first;
	AtracSingleResetBufferInfo second;
} AtracResetBufferInfo;

typedef struct
{
	int encodedChannels;
	int outputChannels;
	int bytesPerFrame;
} Atrac3LowLevelParams;

#define PSP_ATRAC_ALLDATA_IS_ON_MEMORY             -1
#define PSP_ATRAC_NONLOOP_STREAM_DATA_IS_ON_MEMORY -2
#define PSP_ATRAC_LOOP_STREAM_DATA_IS_ON_MEMORY    -3

typedef struct atrac atrac_t;

/* What a game asks about one. */
typedef struct
{
	int state;         /* ATRAC_STATUS_* */
	int codec;
	int channels;
	int frame_bytes;
	int loops;         /* that are left, or below 0 */
	int loop_status;
	u32 error;         /* of the codec */
} atrac_props_t;

/* Where a file is in memory. */
typedef struct
{
	u32 buffer;
	u32 read_size;
	u32 buffer_size;
	u32 file_size;     /* only for AA3 */
	int out_channels;
	bool aa3;
} atrac_source_t;

/* These return 0 or an error if they don't say something else. */
typedef struct
{
	int version;       /* 1 or 2, in states */
	void (*free)(atrac_t *a);
	void (*state)(PointerWrap *p, atrac_t *a);
	/* Before every call: takes over what the game changed in the context. */
	void (*refresh)(atrac_t *a);
	void (*props)(atrac_t *a, atrac_props_t *props);
	/* The game wants to have the context in its memory, at a->context. */
	void (*show_context)(atrac_t *a, int id);

	int (*set_data)(atrac_t *a, const atrac_track_t *track, const atrac_source_t *source);
	void (*init_low_level)(atrac_t *a, const Atrac3LowLevelParams *params, int codec);
	int (*set_loops)(atrac_t *a, int loops);
	int (*sound_sample)(atrac_t *a, int *end, int *loop_start, int *loop_end);

	int (*next_position)(atrac_t *a, int *position);
	u32 (*next_samples)(atrac_t *a);
	int (*remaining_frames)(atrac_t *a);
	/* out has room for a frame of out_channels, and out_addr is where the game wants it. */
	int (*decode)(atrac_t *a, s16 *out, u32 out_addr, int *samples, int *finish, int *remains);

	void (*stream_info)(atrac_t *a, u32 *write_addr, u32 *writable, u32 *file_offset);
	int (*add_data)(atrac_t *a, u32 size);
	int (*second_buffer_info)(atrac_t *a, u32 *file_offset, u32 *size);
	int (*set_second_buffer)(atrac_t *a, u32 buffer, u32 size);
	/* delay is set if frames were decoded for it. */
	int (*reset_info)(atrac_t *a, AtracResetBufferInfo *info, int sample, bool *delay);
	int (*reset)(atrac_t *a, int sample, int first_size, int second_size, bool *delay);

	/* As the source of an SAS voice */
	void (*sas_start)(atrac_t *a);
	int (*sas_add)(atrac_t *a, u32 address, u32 size);
	void (*sas_decode)(atrac_t *a, s16 *out, int *samples, int *finish);
} atrac_ops_t;

struct atrac
{
	const atrac_ops_t *ops;
	u32 context;         /* address of the SceAtracContext, 0 for none */
	u16 out_channels;
	int skipped_frames;  /* that the last set_data decoded and threw away, to get to the first sample */
	bool on_sas;         /* a voice plays it, so the SAS thread may be decoding it */
	audio_decoder_t decoder;
};

/* For an address of a context, or 0 for one that a state is loaded into. NULL without memory. */
atrac_t *atrac2_new(u32 context, int codec);
atrac_t *atrac1_new(int id, int codec);

/* joint_stereo only matters for Atrac3. Take it from the track header where there is one. */
void atrac_open_decoder(atrac_t *a, int codec, int frame_bytes, int channels, bool joint_stereo);
