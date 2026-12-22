// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
#include <cmath>
#include <cstring>

#include "GPU/Common/TemporalUpscaler.h"

TemporalUpscaler g_temporalUpscaler;

// Past this a target that is never displayed again stops keeping its draws.
static const size_t MAX_TARGET_FLOATS = 16 * 1024 * 1024;
// PSP depth steps a draw may differ by from the depth the frame left there:
// what the colour pass rounds and clamps differently.
static const float DEPTH_SLACK = 4.0f / 65536.0f;

void TemporalUpscaler::SetInterface(const retro_hw_render_upscaler_interface *iface) {
	iface_ = iface;
	factor_ = 0;
	memset(&request_, 0, sizeof(request_));
	Reset();
}

void TemporalUpscaler::Reset() {
	resetPending_ = true;
	target_ = nullptr;
	jitter_[0] = jitter_[1] = 0.0f;
	for (Target &t : targets_) {
		t.used = false;
		t.recs.clear();
		t.positions.clear();
		t.indices.clear();
		t.kept.clear();
		t.keptPositions.clear();
	}
}

void TemporalUpscaler::FrameShown(double hz) {
	if (hz > 0.0)
		elapsedMs_ += 1000.0 / hz;
	// None handed over for a second: unknown, as after no picture.
	if (elapsedMs_ > 1000.0)
		elapsedMs_ = 0.0;
}

int TemporalUpscaler::PollFactor(int maxFactor) {
	retro_hw_upscaler_request request{};
	int factor = 0;
	if (iface_ && supported_ && iface_->get_request(iface_->handle, &request) && request.render_width && request.render_height) {
		const bool same = request.render_width == request_.render_width && request.render_height == request_.render_height &&
			request.min_render_width == request_.min_render_width && request.max_render_width == request_.max_render_width &&
			request.min_render_height == request_.min_render_height && request.max_render_height == request_.max_render_height;
		if (same && factor_ != 0) {
			factor = factor_;
		} else {
			unsigned best = ~0u;
			for (int f = 1; f <= maxFactor; f++) {
				const unsigned w = 480u * f, h = 272u * f;
				if (w < request.min_render_width || w > request.max_render_width || h < request.min_render_height || h > request.max_render_height)
					continue;
				const unsigned distance = w > request.render_width ? w - request.render_width : request.render_width - w;
				if (distance <= best) {
					best = distance;
					factor = f;
				}
			}
		}
		request_ = request;
	} else {
		memset(&request_, 0, sizeof(request_));
	}
	if (factor != factor_) {
		factor_ = factor;
		Reset();
	}
	return factor_;
}

static float Halton(uint32_t index, uint32_t base) {
	float r = 0.0f, f = 1.0f;
	for (index++; index > 0; index /= base) {
		f /= base;
		r += f * (index % base);
	}
	return r;
}

// Halton (2, 3), over the phase the ratio of the sizes wants: at least 8 frames.
void TemporalUpscaler::JitterOf(uint32_t index, float *x, float *y) const {
	uint32_t phase = 8;
	if (factor_ != 0 && request_.output_width != 0) {
		const float ratio = (float)request_.output_width / (480.0f * factor_);
		phase = (uint32_t)ceilf(8.0f * ratio * ratio);
		phase = phase < 8 ? 8 : phase > 64 ? 64 : phase;
	}
	index %= phase;
	*x = Halton(index, 2) - 0.5f;
	*y = Halton(index, 3) - 0.5f;
}

TemporalUpscaler::Target *TemporalUpscaler::FindTarget(uint32_t address, bool create) {
	Target *oldest = &targets_[0];
	for (Target &t : targets_) {
		if (t.used && t.address == address) {
			t.lastUse = ++useCounter_;
			return &t;
		}
		if (!t.used || (oldest->used && t.lastUse < oldest->lastUse))
			oldest = &t;
	}
	if (!create)
		return nullptr;
	oldest->used = true;
	oldest->address = address;
	oldest->drawn = false;
	oldest->overflow = false;
	oldest->depthInverted = false;
	oldest->nearLess = oldest->nearGreater = 0;
	oldest->lastUse = ++useCounter_;
	oldest->recs.clear();
	oldest->positions.clear();
	oldest->indices.clear();
	oldest->kept.clear();
	oldest->keptPositions.clear();
	return oldest;
}

bool TemporalUpscaler::BeginDraw(uint32_t fbAddress, bool displayed, int scale) {
	float jitter[2]{};
	target_ = nullptr;
	if (factor_ != 0 && displayed && scale == factor_) {
		Target *t = FindTarget(fbAddress, true);
		if (!t->drawn) {
			// The first draw of its next frame.
			t->drawn = true;
			t->jitterIndex = jitterCounter_++;
		}
		JitterOf(t->jitterIndex, &jitter[0], &jitter[1]);
		jitter[0] /= (float)scale;
		jitter[1] /= (float)scale;
		target_ = t;
	}
	if (jitter[0] == jitter_[0] && jitter[1] == jitter_[1])
		return false;
	jitter_[0] = jitter[0];
	jitter_[1] = jitter[1];
	return true;
}

void TemporalUpscaler::Record(const MotionDrawDesc &desc) {
	Target *t = target_;
	if (!t || t->overflow || desc.vertexCount == 0)
		return;
	if (t->positions.size() + (size_t)desc.vertexCount * 4 > MAX_TARGET_FLOATS) {
		t->overflow = true;
		return;
	}
	Rec rec;
	rec.desc = desc;
	rec.desc.positions = nullptr;
	rec.desc.indices = nullptr;
	rec.firstVertex = (uint32_t)(t->positions.size() / 4);
	rec.firstIndex = (uint32_t)t->indices.size();
	t->positions.resize(t->positions.size() + (size_t)desc.vertexCount * 4);
	float *dest = &t->positions[(size_t)rec.firstVertex * 4];
	const uint8_t *src = (const uint8_t *)desc.positions;
	for (uint32_t i = 0; i < desc.vertexCount; i++, dest += 4, src += desc.stride) {
		memcpy(dest, src, desc.hasW ? 16 : 12);
		if (!desc.hasW)
			dest[3] = 1.0f;
	}
	if (desc.indices && desc.indexCount)
		t->indices.insert(t->indices.end(), desc.indices, desc.indices + desc.indexCount);
	else
		rec.desc.indexCount = 0;
	if (desc.depth == MOTION_DEPTH_LEQUAL)
		t->nearLess++;
	else if (desc.depth == MOTION_DEPTH_GEQUAL)
		t->nearGreater++;
	t->recs.push_back(rec);
}

// out = N * toScreen, where N takes the PSP's screen to clip space:
// x' = (x + offsetX) * scaleX - 1, z' = z / 65536 + bias, as the colour pass has it.
static void ToClip(float out[16], const float toScreen[16], const MotionDrawDesc &d, float jitterX, float jitterY, float bias) {
	const float tx = (d.offsetX + jitterX) * d.scaleX - 1.0f;
	const float ty = (d.offsetY + jitterY) * d.scaleY - 1.0f;
	for (int c = 0; c < 4; c++) {
		const float *s = &toScreen[c * 4];
		out[c * 4 + 0] = d.scaleX * s[0] + tx * s[3];
		out[c * 4 + 1] = d.scaleY * s[1] + ty * s[3];
		out[c * 4 + 2] = s[2] * (1.0f / 65536.0f) + bias * s[3];
		out[c * 4 + 3] = s[3];
	}
}

static uint32_t SlotIndex(uint64_t signature, uint32_t mask) {
	return (uint32_t)((signature ^ (signature >> 29)) * 0x9E3779B97F4A7C15ULL >> 32) & mask;
}

bool TemporalUpscaler::Resolve(uint32_t fbAddress, int scale, int srcX, int srcY, int width, int height, MotionFrame *out) {
	if (factor_ == 0 || scale != factor_)
		return false;
	Target *t = FindTarget(fbAddress, false);
	if (!t) {
		// Not drawn into under the upscaler yet: its next frame is.
		return false;
	}
	if (target_ == t) {
		// The draw begun last belongs to the frame shown here.
		target_ = nullptr;
		jitter_[0] = jitter_[1] = 0.0f;
	}
	bool reset = resetPending_;
	if (t->overflow) {
		t->recs.clear();
		t->positions.clear();
		t->indices.clear();
		t->kept.clear();
		t->keptPositions.clear();
		t->overflow = false;
		reset = true;
	}

	draws_.clear();
	memset(out, 0, sizeof(*out));
	float jitterX, jitterY;
	JitterOf(t->jitterIndex, &jitterX, &jitterY);
	out->jitterX = jitterX;
	out->jitterY = jitterY;
	out->srcX = srcX;
	out->srcY = srcY;
	out->width = width;
	out->height = height;
	out->frameTimeMs = (float)elapsedMs_;
	out->reset = reset;
	elapsedMs_ = 0.0;
	resetPending_ = false;

	if (t->nearLess != t->nearGreater)
		t->depthInverted = t->nearGreater > t->nearLess;
	t->nearLess = t->nearGreater = 0;
	out->depthInverted = t->depthInverted;

	if (!t->drawn) {
		// The frame shown before, shown again: nothing moved.
		out->draws = draws_.data();
		out->scaleX = out->scaleY = 1.0f;
		return true;
	}
	t->drawn = false;

	// The kept draws by signature, in the order sent.
	const uint32_t keptCount = (uint32_t)t->kept.size();
	uint32_t tableSize = 64;
	while (tableSize < keptCount * 2)
		tableSize *= 2;
	if (t->table.size() < tableSize)
		t->table.assign(tableSize, Slot{});
	const uint32_t mask = (uint32_t)t->table.size() - 1;
	if (++t->generation == 0) {
		t->table.assign(t->table.size(), Slot{});
		t->generation = 1;
	}
	Slot *table = t->table.data();
	if (reset) {
		t->kept.clear();
	}
	for (int32_t i = (int32_t)t->kept.size() - 1; i >= 0; i--) {
		Kept &k = t->kept[i];
		uint32_t s = SlotIndex(k.signature, mask);
		while (table[s].generation == t->generation && table[s].signature != k.signature)
			s = (s + 1) & mask;
		k.next = table[s].generation == t->generation ? table[s].next : -1;
		table[s].generation = t->generation;
		table[s].signature = k.signature;
		table[s].next = i;
	}

	const size_t numVertices = t->positions.size() / 4;
	prevPositions_.resize(t->positions.size());
	if (!t->positions.empty())
		memcpy(prevPositions_.data(), t->positions.data(), t->positions.size() * sizeof(float));
	draws_.reserve(t->recs.size());
	const float jitterPspX = jitterX / (float)scale, jitterPspY = jitterY / (float)scale;
	float viewportW = 0.0f, viewportH = 0.0f;
	for (const Rec &rec : t->recs) {
		const MotionDrawDesc &d = rec.desc;
		if (viewportW == 0.0f) {
			viewportW = d.viewport[2];
			viewportH = d.viewport[3];
		}
		// The stored vectors have one unit: a draw under another viewport has none.
		if (d.viewport[2] != viewportW || d.viewport[3] != viewportH)
			continue;
		const Kept *kept = nullptr;
		uint32_t s = SlotIndex(d.signature, mask);
		while (table[s].generation == t->generation && table[s].signature != d.signature)
			s = (s + 1) & mask;
		if (table[s].generation == t->generation && table[s].next >= 0) {
			kept = &t->kept[table[s].next];
			table[s].next = kept->next;
			if (kept->vertexCount != d.vertexCount)
				kept = nullptr;
		}
		draws_.emplace_back();
		MotionDraw &draw = draws_.back();
		const float bias = d.depth == MOTION_DEPTH_LEQUAL ? -DEPTH_SLACK : d.depth == MOTION_DEPTH_GEQUAL ? DEPTH_SLACK : 0.0f;
		ToClip(draw.cur, d.toScreen, d, jitterPspX, jitterPspY, bias);
		ToClip(draw.prev, kept ? kept->toScreen : d.toScreen, d, jitterPspX, jitterPspY, 0.0f);
		if (kept) {
			memcpy(&prevPositions_[(size_t)rec.firstVertex * 4], &t->keptPositions[(size_t)kept->firstVertex * 4],
				(size_t)d.vertexCount * 4 * sizeof(float));
		}
		draw.firstVertex = rec.firstVertex;
		draw.vertexCount = d.vertexCount;
		draw.firstIndex = rec.firstIndex;
		draw.indexCount = d.indexCount;
		draw.viewport[0] = d.viewport[0] - (float)srcX;
		draw.viewport[1] = d.viewport[1] - (float)srcY;
		draw.viewport[2] = d.viewport[2];
		draw.viewport[3] = d.viewport[3];
		// The scissor, in the frame's images.
		int x0 = d.scissor[0] - srcX, y0 = d.scissor[1] - srcY;
		int x1 = x0 + d.scissor[2], y1 = y0 + d.scissor[3];
		x0 = x0 < 0 ? 0 : x0;
		y0 = y0 < 0 ? 0 : y0;
		x1 = x1 > width ? width : x1;
		y1 = y1 > height ? height : y1;
		if (x1 <= x0 || y1 <= y0) {
			draws_.pop_back();
			continue;
		}
		draw.scissor[0] = x0;
		draw.scissor[1] = y0;
		draw.scissor[2] = x1 - x0;
		draw.scissor[3] = y1 - y0;
		draw.topology = d.topology;
		draw.cull = d.cull;
		draw.depth = d.depth;
		draw.clamp = d.clamp;
	}

	// This frame's draws are the next one's kept ones.
	t->kept.resize(t->recs.size());
	for (size_t i = 0; i < t->recs.size(); i++) {
		const Rec &rec = t->recs[i];
		Kept &k = t->kept[i];
		k.signature = rec.desc.signature;
		memcpy(k.toScreen, rec.desc.toScreen, sizeof(k.toScreen));
		k.firstVertex = rec.firstVertex;
		k.vertexCount = rec.desc.vertexCount;
		k.next = -1;
	}
	t->keptPositions.swap(t->positions);
	t->positions.clear();
	t->recs.clear();

	out->draws = draws_.data();
	out->numDraws = (uint32_t)draws_.size();
	out->positions = t->keptPositions.data();
	out->prevPositions = prevPositions_.data();
	out->numVertices = (uint32_t)numVertices;
	out->indices = t->indices.data();
	out->numIndices = (uint32_t)t->indices.size();
	out->scaleX = viewportW > 0.0f ? 0.5f * viewportW : 1.0f;
	out->scaleY = viewportH > 0.0f ? 0.5f * viewportH : 1.0f;
	// (the indices are read before the target's next draw is recorded)
	t->indices.clear();
	return true;
}

void TemporalUpscaler::Submit(const retro_hw_upscaler_image &motion, const retro_hw_upscaler_image &depth, const MotionFrame &frame) {
	const retro_hw_render_upscaler_interface *iface = iface_;
	if (!iface)
		return;
	memset(&inputs_, 0, sizeof(inputs_));
	inputs_.flags = (frame.reset ? RETRO_HW_UPSCALER_RESET : 0) | (frame.depthInverted ? RETRO_HW_UPSCALER_DEPTH_INVERTED : 0);
	inputs_.motion_vectors = motion;
	inputs_.depth = depth;
	inputs_.jitter_x = frame.jitterX;
	inputs_.jitter_y = frame.jitterY;
	inputs_.mv_scale_x = frame.scaleX;
	inputs_.mv_scale_y = frame.scaleY;
	inputs_.pre_exposure = 1.0f;
	inputs_.exposure_scale = 1.0f;
	inputs_.frame_time_ms = frame.frameTimeMs;
	iface->set_inputs(iface->handle, &inputs_);
}
