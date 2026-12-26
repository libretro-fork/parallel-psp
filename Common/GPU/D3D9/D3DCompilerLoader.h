#pragma once

#include "ppsspp_config.h"

#include "Common/CommonWindows.h"
#include <d3dcompiler.h>

/* The shader compiler for Direct3D 9 and 11: the frontend's, or the system's. */

#ifdef __cplusplus
extern "C" {
#endif

extern pD3DCompile ptr_D3DCompile;

/* False if there is none. */
bool LoadD3DCompilerDynamic(void);

#ifdef __cplusplus
}
#endif
