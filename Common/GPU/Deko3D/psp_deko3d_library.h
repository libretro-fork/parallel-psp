/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef COMMON_GPU_DEKO3D_PSP_DEKO3D_LIBRARY_H
#define COMMON_GPU_DEKO3D_PSP_DEKO3D_LIBRARY_H

/* The deko3d library (drako3d on the Switch 2) is the frontend's: every
 * function of it that the device core calls is here, referred to weakly. The
 * core links with a frontend that has none of it, and such a frontend is not
 * asked for a deko3d context (pdk3d_library_there()). A call new to the device
 * core goes in both lists. C89. */
#include <boolean.h>
#include <libretro_deko3d.h>

RETRO_BEGIN_DECLS

bool pdk3d_library_there(void);

RETRO_END_DECLS

#define PDK3D_LIBRARY(F) \
	F(dkCmdBufAddMemory) F(dkCmdBufBarrier) F(dkCmdBufBindBlendStates) F(dkCmdBufBindColorState) \
	F(dkCmdBufBindColorWriteState) F(dkCmdBufBindDepthStencilState) F(dkCmdBufBindIdxBuffer) \
	F(dkCmdBufBindImageDescriptorSet) F(dkCmdBufBindRasterizerState) F(dkCmdBufBindRenderTargets) \
	F(dkCmdBufBindSamplerDescriptorSet) F(dkCmdBufBindShaders) F(dkCmdBufBindTextures) \
	F(dkCmdBufBindUniformBuffers) F(dkCmdBufBindVtxAttribState) F(dkCmdBufBindVtxBufferState) \
	F(dkCmdBufBindVtxBuffers) F(dkCmdBufClear) F(dkCmdBufClearColor) F(dkCmdBufClearDepthStencil) \
	F(dkCmdBufCopyBufferToImage) F(dkCmdBufCopyImage) F(dkCmdBufCopyImageToBuffer) F(dkCmdBufCreate) \
	F(dkCmdBufDestroy) F(dkCmdBufDraw) F(dkCmdBufDrawIndexed) F(dkCmdBufFinishList) F(dkCmdBufReplayCmds) \
	F(dkCmdBufSetBlendConst) F(dkCmdBufSetScissors) F(dkCmdBufSetStencil) F(dkCmdBufSetViewports) \
	F(dkFenceWait) F(dkImageDescriptorInitialize) F(dkImageInitialize) F(dkImageLayoutGetAlignment) \
	F(dkImageLayoutGetSize) F(dkImageLayoutInitialize) F(dkMemBlockCreate) F(dkMemBlockDestroy) \
	F(dkMemBlockFlushCpuCache) F(dkMemBlockGetCpuAddr) F(dkMemBlockGetGpuAddr) F(dkQueueCreate) \
	F(dkQueueDestroy) F(dkQueueFlush) F(dkQueueIsInErrorState) F(dkQueueSignalFence) \
	F(dkQueueSubmitCommands) F(dkQueueWaitIdle) F(dkSamplerDescriptorInitialize) F(dkShaderInitialize) \
	F(dkShaderIsValid)

#pragma weak dkCmdBufAddMemory
#pragma weak dkCmdBufBarrier
#pragma weak dkCmdBufBindBlendStates
#pragma weak dkCmdBufBindColorState
#pragma weak dkCmdBufBindColorWriteState
#pragma weak dkCmdBufBindDepthStencilState
#pragma weak dkCmdBufBindIdxBuffer
#pragma weak dkCmdBufBindImageDescriptorSet
#pragma weak dkCmdBufBindRasterizerState
#pragma weak dkCmdBufBindRenderTargets
#pragma weak dkCmdBufBindSamplerDescriptorSet
#pragma weak dkCmdBufBindShaders
#pragma weak dkCmdBufBindTextures
#pragma weak dkCmdBufBindUniformBuffers
#pragma weak dkCmdBufBindVtxAttribState
#pragma weak dkCmdBufBindVtxBufferState
#pragma weak dkCmdBufBindVtxBuffers
#pragma weak dkCmdBufClear
#pragma weak dkCmdBufClearColor
#pragma weak dkCmdBufClearDepthStencil
#pragma weak dkCmdBufCopyBufferToImage
#pragma weak dkCmdBufCopyImage
#pragma weak dkCmdBufCopyImageToBuffer
#pragma weak dkCmdBufCreate
#pragma weak dkCmdBufDestroy
#pragma weak dkCmdBufDraw
#pragma weak dkCmdBufDrawIndexed
#pragma weak dkCmdBufFinishList
#pragma weak dkCmdBufReplayCmds
#pragma weak dkCmdBufSetBlendConst
#pragma weak dkCmdBufSetScissors
#pragma weak dkCmdBufSetStencil
#pragma weak dkCmdBufSetViewports
#pragma weak dkFenceWait
#pragma weak dkImageDescriptorInitialize
#pragma weak dkImageInitialize
#pragma weak dkImageLayoutGetAlignment
#pragma weak dkImageLayoutGetSize
#pragma weak dkImageLayoutInitialize
#pragma weak dkMemBlockCreate
#pragma weak dkMemBlockDestroy
#pragma weak dkMemBlockFlushCpuCache
#pragma weak dkMemBlockGetCpuAddr
#pragma weak dkMemBlockGetGpuAddr
#pragma weak dkQueueCreate
#pragma weak dkQueueDestroy
#pragma weak dkQueueFlush
#pragma weak dkQueueIsInErrorState
#pragma weak dkQueueSignalFence
#pragma weak dkQueueSubmitCommands
#pragma weak dkQueueWaitIdle
#pragma weak dkSamplerDescriptorInitialize
#pragma weak dkShaderInitialize
#pragma weak dkShaderIsValid

#endif
