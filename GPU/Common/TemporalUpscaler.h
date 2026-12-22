// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// The frontend's temporal upscaler (RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE,
// DLSS, FSR, XeSS): the render scale it asks for, the jitter each frame is drawn
// under, and the motion vectors of what a frame drew.
//
// The GE hands the renderer model-space vertices with their matrices, or screen-space
// ones. Each opaque draw into a framebuffer the game displays is kept: its positions as
// decoded (after skinning and morphing) and the matrix that takes them to the PSP's
// screen. When that framebuffer is displayed, a draw is matched with the draw of the
// frame shown before that was sent the same way (vertex type, primitive, counts,
// texture) with the same ordinal among those, and the motion vector pass draws it
// again: each vertex where it is, with where the matched draw's vertex was. A draw
// without a match stands still. Draws blended over the frame that write no depth are
// not kept: they move with what is under them.
//
// Runs on the thread that executes GE commands, except Submit().

#include <cstdint>
#include <vector>

#include <libretro.h>

struct MotionDraw {
	// Position to clip space, now and the frame before: GLSL mat4, column-major.
	float cur[16];
	float prev[16];
	uint32_t firstVertex;
	uint32_t vertexCount;
	uint32_t firstIndex;
	uint32_t indexCount;  // 0: not indexed.
	float viewport[4];    // x, y, w, h in pixels of the frame's images.
	int32_t scissor[4];
	uint8_t topology;     // MotionTopology
	uint8_t cull;         // MotionCull
	uint8_t depth;        // MotionDepth
	uint8_t clamp;        // depth is clamped, not clipped
};

enum MotionTopology : uint8_t { MOTION_TRIANGLE_LIST, MOTION_TRIANGLE_STRIP, MOTION_TRIANGLE_FAN, MOTION_TOPOLOGY_COUNT };
enum MotionCull : uint8_t { MOTION_CULL_NONE, MOTION_CULL_FRONT, MOTION_CULL_BACK, MOTION_CULL_COUNT };
// What a draw is tested with against the depth the frame left: nothing, or its own
// comparison made inclusive.
enum MotionDepth : uint8_t { MOTION_DEPTH_ALWAYS, MOTION_DEPTH_LEQUAL, MOTION_DEPTH_GEQUAL, MOTION_DEPTH_COUNT };

// What Record() is told of a draw.
struct MotionDrawDesc {
	// Four floats a vertex (x, y, z, w) when hasW, else three.
	const void *positions;
	uint32_t stride;
	uint32_t vertexCount;
	bool hasW;
	const uint16_t *indices;  // nullptr: the vertices in order.
	uint32_t indexCount;
	// Position to the PSP's screen, homogeneous, the drawing offset taken off.
	float toScreen[16];
	// The screen to the render target: (x + offset) * scale - 1.
	float offsetX, offsetY;
	float scaleX, scaleY;
	float viewport[4];
	int32_t scissor[4];
	uint64_t signature;
	uint8_t topology, cull, depth, clamp;
};

// The motion vector pass of a displayed frame, valid until the next Resolve().
struct MotionFrame {
	const MotionDraw *draws;
	const float *positions;      // four floats a vertex
	const float *prevPositions;
	const uint16_t *indices;
	uint32_t numDraws;
	uint32_t numVertices;
	uint32_t numIndices;
	// The frame within its framebuffer, in render pixels.
	int srcX, srcY;
	int width, height;
	// Half the viewport: what a unit of the stored vectors is, in pixels.
	float scaleX, scaleY;
	float jitterX, jitterY;
	float frameTimeMs;
	bool reset;
	// Depth runs 1 near to 0 far: what most of the frame's draws were tested as.
	bool depthInverted;
};

class TemporalUpscaler {
public:
	// The interface the frontend answered with, nullptr when the context goes.
	void SetInterface(const retro_hw_render_upscaler_interface *iface);
	bool HasInterface() const { return iface_ != nullptr; }

	// Once a frame, before it runs: the render scale (1 to maxFactor times the PSP's
	// 480x272) the frontend's request is best served with, 0 when it has none or none
	// fits. The one chosen stands while it fits.
	int PollFactor(int maxFactor);
	bool Active() const { return factor_ != 0; }
	int Factor() const { return factor_; }
	// The renderer in use draws no motion vectors: frames are shown as they are.
	void SetSupported(bool supported) { supported_ = supported; }

	// The next frame does not follow the last (a reset, a state load, a new size).
	void Reset();
	// Once per frame shown, with its rate.
	void FrameShown(double hz);

	// Before a draw into the framebuffer at fbAddress, rendered at scale: true when the
	// jitter the draw is placed with differs from the last draw's.
	bool BeginDraw(uint32_t fbAddress, bool displayed, int scale);
	// The jitter of the draw begun last, in PSP pixels: added to its positions.
	void Jitter(float *x, float *y) const { *x = jitter_[0]; *y = jitter_[1]; }
	// Whether the draw begun last is kept.
	bool Recording() const { return target_ != nullptr; }
	void Record(const MotionDrawDesc &desc);

	// The framebuffer at fbAddress is displayed, from (srcX, srcY), in render pixels.
	// False when it brings no motion vectors.
	bool Resolve(uint32_t fbAddress, int scale, int srcX, int srcY, int width, int height, MotionFrame *out);

	// The frame's inputs, before its picture is handed over. Any thread.
	void Submit(const retro_hw_upscaler_image &motion, const retro_hw_upscaler_image &depth, const MotionFrame &frame);

	static uint64_t Hash(uint64_t h, uint32_t word) {
		return (h ^ word) * 0x100000001b3ULL;
	}
	static uint64_t HashInit() { return 0xcbf29ce484222325ULL; }

private:
	struct Kept {
		uint64_t signature;
		float toScreen[16];
		uint32_t firstVertex;
		uint32_t vertexCount;
		int32_t next;  // the next of its signature, in the order sent
	};
	struct Rec {
		MotionDrawDesc desc;  // positions and indices are in the target's own memory
		uint32_t firstVertex;
		uint32_t firstIndex;
	};
	struct Slot {
		uint64_t signature;
		int32_t next;  // the first of its signature not matched yet
		uint32_t generation;
	};
	struct Target {
		uint32_t address = 0;
		bool used = false;
		bool drawn = false;   // drawn into since it was displayed
		bool overflow = false;
		bool depthInverted = false;
		uint32_t nearLess = 0, nearGreater = 0;
		uint32_t jitterIndex = 0;
		uint32_t lastUse = 0;
		std::vector<Rec> recs;
		std::vector<float> positions;
		std::vector<uint16_t> indices;
		std::vector<Kept> kept;
		std::vector<float> keptPositions;
		std::vector<Slot> table;
		uint32_t generation = 0;
	};
	enum { MAX_TARGETS = 4 };

	Target *FindTarget(uint32_t address, bool create);
	void JitterOf(uint32_t index, float *x, float *y) const;

	const retro_hw_render_upscaler_interface *iface_ = nullptr;
	retro_hw_upscaler_request request_{};
	retro_hw_upscaler_inputs inputs_{};
	bool supported_ = false;
	int factor_ = 0;
	bool resetPending_ = true;
	uint32_t jitterCounter_ = 0;
	uint32_t useCounter_ = 0;
	double elapsedMs_ = 0.0;
	float jitter_[2]{};
	Target *target_ = nullptr;
	Target targets_[MAX_TARGETS];
	std::vector<MotionDraw> draws_;
	std::vector<float> prevPositions_;
};

extern TemporalUpscaler g_temporalUpscaler;
