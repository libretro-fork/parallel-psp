/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceMp4.h"

static u32 sceMp4Init(void) {
	return hleLogInfo(LOG_ME, 0);
}

static u32 sceMp4Finish(void) {
	return hleLogError(LOG_ME, 0);
}

static u32 sceMp4Create(u32 mp4, u32 callbacks, u32 readBufferAddr, u32 readBufferSize) {
	ERROR_LOG(LOG_ME, "UNIMPL sceMp4Create(mp4 %i,callbacks %08x,readBufferAddr %08x,readBufferSize %i)", mp4, callbacks, readBufferAddr, readBufferSize);
	return 0;
}

static u32 sceMp4GetNumberOfSpecificTrack(void) {
	return hleLogError(LOG_ME, 1, "UNIMPL");
}

static u32 sceMp4GetMovieInfo(u32 mp4, u32 unknown2) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4TrackSampleBufAvailableSize(u32 mp4, u32 trackAddr, u32 writableSamplesAddr, u32 writableBytesAddr) {
	return hleLogError(LOG_ME, 0, "unimplemented");
}

static u32 sceMp4Delete(u32 mp4) {
	return hleLogError(LOG_ME, 0, "unimplemented");
}

static u32 sceMp4AacDecodeInitResource(int unknown) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4InitAu(u32 mp4, u32 unknown2, u32 auAddr) {
	/* unknown2 = return value of sceMpegAvcResourceGetAvcEsBuf() */
	return hleLogError(LOG_ME, 0, "UNIMPL (mp4 %i,unknown2 %08x,auAddr %08x)", mp4, unknown2, auAddr);
}

static u32 sceMp4GetAvcAu(u32 mp4, u32 unknown2, u32 auAddr, u32 unknown4)
{
	/* unknown2 = return value of sceMpegAvcResourceGetAvcEsBuf() */
	return hleLogError(LOG_ME, 0, "UNIMPL (mp4 %i,unknown2 %08x,auAddr %08x,unknown4 %08x)", mp4, unknown2, auAddr, unknown4);
}

static u32 sceMp4GetAvcTrackInfoData(void) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4TrackSampleBufConstruct(u32 mp4, u32 unknown2, u32 unknown3, u32 unknown4, u32 unknown5, u32 unknown6, u32 unknown7) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4TrackSampleBufQueryMemSize(u32 unknown1, u32 unknown2, u32 unknown3, u32 unknown4, u32 unknown5)
{
	u32 value = (unknown2 * unknown3 > unknown4 << 1 ? unknown2 * unknown3 : unknown4 << 1) + (unknown2 << 6) + unknown5 + 256;
	return hleLogWarning(LOG_ME, value);
}

static u32 sceMp4AacDecode(u32 mp4, u32 auAddr, u32 bufferAddr, u32 init, u32 frequency) {
	/* Decode audio:
	 * - init: 1 at first call, 0 afterwards
	 * - frequency: 44100 */
	return hleLogError(LOG_ME, 0, "mp4 %i, auAddr %08x, bufferAddr %08x, init %i, frequency %i ", mp4, auAddr, bufferAddr, init, frequency);
	/* This is hack
	 * return -1; */
}

static u32 sceMp4GetAacAu(u32 mp4, u32 unknown2, u32 auAddr, u32 unknown4) {
	/* unknown4: pointer to a 40-bytes structure */
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4GetSampleInfo(void) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4GetSampleNumWithTimeStamp(void) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4TrackSampleBufFlush(void) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4AacDecodeInit(int unknown) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4GetAacTrackInfoData(void) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4GetNumberOfMetaData(void) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4RegistTrack(u32 mp4, u32 unknown2, u32 unknown3, u32 callbacks, u32 unknown5) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp4SearchSyncSampleNum(void) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 mp4msv_3C2183C7(u32 unknown1, u32 unknown2) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 mp4msv_9CA13D1A(u32 unknown1, u32 unknown2) {
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

HLE_WRAP0(HLE_RET, sceMp4Init)
HLE_WRAP0(HLE_RET, sceMp4Finish)
HLE_WRAP4(HLE_RET, sceMp4Create, N, N, N, N)
HLE_WRAP1(HLE_RET, sceMp4Delete, N)
HLE_WRAP0(HLE_RET, sceMp4GetNumberOfMetaData)
HLE_WRAP2(HLE_RET, sceMp4GetMovieInfo, N, N)
HLE_WRAP0(HLE_RET, sceMp4GetNumberOfSpecificTrack)
HLE_WRAP5(HLE_RET, sceMp4RegistTrack, N, N, N, N, N)
HLE_WRAP5(HLE_RET, sceMp4TrackSampleBufQueryMemSize, N, N, N, N, N)
HLE_WRAP7(HLE_RET, sceMp4TrackSampleBufConstruct, N, N, N, N, N, N, N)
HLE_WRAP0(HLE_RET, sceMp4GetAvcTrackInfoData)
HLE_WRAP0(HLE_RET, sceMp4GetAacTrackInfoData)
HLE_WRAP1(HLE_RET, sceMp4AacDecodeInitResource, N)
HLE_WRAP1(HLE_RET, sceMp4AacDecodeInit, N)
HLE_WRAP0(HLE_RET, sceMp4TrackSampleBufFlush)
HLE_WRAP0(HLE_RET, sceMp4GetSampleNumWithTimeStamp)
HLE_WRAP0(HLE_RET, sceMp4GetSampleInfo)
HLE_WRAP0(HLE_RET, sceMp4SearchSyncSampleNum)
HLE_WRAP4(HLE_RET, sceMp4TrackSampleBufAvailableSize, N, N, N, N)
HLE_WRAP4(HLE_RET, sceMp4GetAacAu, N, N, N, N)
HLE_WRAP5(HLE_RET, sceMp4AacDecode, N, N, N, N, N)
HLE_WRAP4(HLE_RET, sceMp4GetAvcAu, N, N, N, N)
HLE_WRAP3(HLE_RET, sceMp4InitAu, N, N, N)
HLE_WRAP2(HLE_RET, mp4msv_3C2183C7, N, N)
HLE_WRAP2(HLE_RET, mp4msv_9CA13D1A, N, N)

static const HLEFunction sceMp4[] = {
	{0x68651CBC, &Wrap_sceMp4Init, "sceMp4Init", 'x', ""},
	{0x9042B257, &Wrap_sceMp4Finish, "sceMp4Finish", 'x', ""},
	{0xB1221EE7, &Wrap_sceMp4Create, "sceMp4Create", 'x', "xxxx"},
	{0x538C2057, &Wrap_sceMp4Delete, "sceMp4Delete", 'x', "x"},
	{0x113E9E7B, &Wrap_sceMp4GetNumberOfMetaData, "sceMp4GetNumberOfMetaData", 'x', ""},
	{0x7443AF1D, &Wrap_sceMp4GetMovieInfo, "sceMp4GetMovieInfo", 'x', "xx"},
	{0x5EB65F26, &Wrap_sceMp4GetNumberOfSpecificTrack, "sceMp4GetNumberOfSpecificTrack", 'x', ""},
	{0x7ADFD01C, &Wrap_sceMp4RegistTrack, "sceMp4RegistTrack", 'x', "xxxxx"},
	{0xBCA9389C, &Wrap_sceMp4TrackSampleBufQueryMemSize, "sceMp4TrackSampleBufQueryMemSize", 'x', "xxxxx"},
	{0x9C8F4FC1, &Wrap_sceMp4TrackSampleBufConstruct, "sceMp4TrackSampleBufConstruct", 'x', "xxxxxxx"},
	{0x0F0187D2, &Wrap_sceMp4GetAvcTrackInfoData, "sceMp4GetAvcTrackInfoData", 'x', ""},
	{0x9CE6F5CF, &Wrap_sceMp4GetAacTrackInfoData, "sceMp4GetAacTrackInfoData", 'x', ""},
	{0x4ED4AB1E, &Wrap_sceMp4AacDecodeInitResource, "sceMp4AacDecodeInitResource", 'x', "i"},
	{0x10EE0D2C, &Wrap_sceMp4AacDecodeInit, "sceMp4AacDecodeInit", 'x', "i"},
	{0x496E8A65, &Wrap_sceMp4TrackSampleBufFlush, "sceMp4TrackSampleBufFlush", 'x', ""},
	{0xB4B400D1, &Wrap_sceMp4GetSampleNumWithTimeStamp, "sceMp4GetSampleNumWithTimeStamp", 'x', ""},
	{0xF7C51EC1, &Wrap_sceMp4GetSampleInfo, "sceMp4GetSampleInfo", 'x', ""},
	{0x74A1CA3E, &Wrap_sceMp4SearchSyncSampleNum, "sceMp4SearchSyncSampleNum", 'x', ""},
	{0xD8250B75, NULL, "sceMp4PutSampleNum", '?', ""},
	{0x8754ECB8, &Wrap_sceMp4TrackSampleBufAvailableSize, "sceMp4TrackSampleBufAvailableSize", 'x', "xppp"},
	{0x31BCD7E0, NULL, "sceMp4TrackSampleBufPut", '?', ""},
	{0x5601A6F0, &Wrap_sceMp4GetAacAu, "sceMp4GetAacAu", 'x', "xxxx"},
	{0x7663CB5C, &Wrap_sceMp4AacDecode, "sceMp4AacDecode", 'x', "xxxxx"},
	{0x503A3CBA, &Wrap_sceMp4GetAvcAu, "sceMp4GetAvcAu", 'x', "xxxx"},
	{0x01C76489, NULL, "sceMp4TrackSampleBufDestruct", '?', ""},
	{0x6710FE77, NULL, "sceMp4UnregistTrack", '?', ""},
	{0x5D72B333, NULL, "sceMp4AacDecodeExit", '?', ""},
	{0x7D332394, NULL, "sceMp4AacDecodeTermResource", '?', ""},
	{0x131BDE57, &Wrap_sceMp4InitAu, "sceMp4InitAu", 'x', "xxx"},
	{0x17EAA97D, NULL, "sceMp4GetAvcAuWithoutSampleBuf", '?', ""},
	{0x28CCB940, NULL, "sceMp4GetTrackEditList", '?', ""},
	{0x3069C2B5, NULL, "sceMp4GetAvcParamSet", '?', ""},
	{0xD2AC9A7E, NULL, "sceMp4GetMetaData", '?', ""},
	{0x4FB5B756, NULL, "sceMp4GetMetaDataInfo", '?', ""},
	{0x427BEF7F, NULL, "sceMp4GetTrackNumOfEditList", '?', ""},
	{0x532029B8, NULL, "sceMp4GetAacAuWithoutSampleBuf", '?', ""},
	{0xA6C724DC, NULL, "sceMp4GetSampleNum", '?', ""},
	{0x3C2183C7, NULL, "mp4msv_3C2183C7", '?', ""},
	{0x9CA13D1A, NULL, "mp4msv_9CA13D1A", '?', ""},
};

static const HLEFunction mp4msv[] = {
	{0x3C2183C7, &Wrap_mp4msv_3C2183C7, "mp4msv_3C2183C7", 'x', "xx"},
	{0x9CA13D1A, &Wrap_mp4msv_9CA13D1A, "mp4msv_9CA13D1A", 'x', "xx"},
};

void Register_sceMp4(void) {
	RegisterHLEModule("sceMp4", ARRAY_SIZE(sceMp4), sceMp4);
}

void Register_mp4msv(void) {
	RegisterHLEModule("mp4msv", ARRAY_SIZE(mp4msv), mp4msv);
}
