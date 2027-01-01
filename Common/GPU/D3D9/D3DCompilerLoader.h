#pragma once

#include <boolean.h>

#include "ppsspp_config.h"

#ifndef COBJMACROS
#define COBJMACROS
#endif

#include "Common/CommonWindows.h"
#include <d3dcompiler.h>

/* The shader compiler for Direct3D 9 and 11: the frontend's, or the system's. */

#ifdef __cplusplus
extern "C" {
#endif

extern pD3DCompile ptr_D3DCompile;

/* False if there is none. */
bool LoadD3DCompilerDynamic(void);

/* HLSL to bytecode. NULL if it has errors, which are logged. flags are D3DCOMPILE_x. */
ID3DBlob *d3d_compile(const char *code, const char *target, unsigned flags);

#ifdef __cplusplus
}
#endif
