/* See comment in header for the purpose of the code in this file. */

#pragma once

/* It's worth detecting rectangles, and among them those that do 1:1 texture mapping (like a sprite), as
 * their texture coordinates need no interpolation. */

#include "GPU/Software/Rasterizer.h"

struct BinManager;

/* Darkstalkers' stretch blit, which is left to the output (SoftGpu.cpp) */
enum
{
	DS_STRETCH_OFF,
	DS_STRETCH_NORMAL,
	DS_STRETCH_WIDE
};

#ifdef __cplusplus
extern "C" {
#endif

extern int g_DarkStalkerStretch;

/* Returns true if the normal path should be skipped. */
bool rectangle_fast_path(const VertexData *v0, const VertexData *v1, struct BinManager *binner);
void draw_sprite(const VertexData *v0, const VertexData *v1, const BinCoords *range, const RasterizerState *state);

/* Whether these are a rectangle, and then its top left and bottom right vertex */
bool rectangle_from_strip(const RasterizerState *state, const ClipVertexData *data, int *tlIndex, int *brIndex);
bool rectangle_from_fan(const RasterizerState *state, const ClipVertexData *data, int *tlIndex, int *brIndex);
/* Two triangles */
bool rectangle_from_pair(const RasterizerState *state, const ClipVertexData *data, int *tlIndex, int *brIndex);
/* Two rectangles that are one */
bool rectangle_from_slices(const RasterizerState *state, const ClipVertexData *data);
bool rectangle_matches_triangles(const RasterizerState *state, const VertexData *a, const VertexData *b);

#ifdef __cplusplus
}
#endif
