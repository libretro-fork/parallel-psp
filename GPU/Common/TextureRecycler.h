#pragma once

// A texture cache drops a texture when its contents or palette change and builds another the
// same size: every frame, for a game that animates a palette or rewrites a texture, with the old
// ones dropped in bursts of hundreds when the cache decimates. This holds the device objects of
// dropped textures for a while, so the next texture that matches one is uploaded into it and no
// image, view or memory is made on the draw path.
//
// An upload runs ahead of the draws of the frame it is recorded in, so an object dropped in the
// current frame, which a draw of this frame may still sample, is not handed out until the next.
// The holder is bounded in count, in bytes and in age. Used from the GE thread only.
template <class Tex, int MaxCount = 512>
class TextureRecycler {
public:
	enum { KEEP_FRAMES = 600, MAX_BYTES = 32 * 1024 * 1024 };

	// Call once per host frame, then DropOlderThan(Frame() - KEEP_FRAMES, ...).
	void NextFrame() { frame_++; }
	int Frame() const { return frame_; }
	int Count() const { return count_; }

	// Takes tex. Those that must make room, and tex itself if it can't be kept, go to destroy.
	template <class Destroy>
	void Put(Tex *tex, int bytes, Destroy destroy) {
		if (bytes > MAX_BYTES) {
			destroy(tex);
			return;
		}
		while (count_ == MaxCount || (count_ > 0 && bytes_ + bytes > MAX_BYTES)) {
			int oldest = 0;
			for (int i = 1; i < count_; i++) {
				if (items_[i].frame < items_[oldest].frame)
					oldest = i;
			}
			Tex *gone = Remove(oldest);
			destroy(gone);
		}
		items_[count_].tex = tex;
		items_[count_].frame = frame_;
		items_[count_].bytes = bytes;
		count_++;
		bytes_ += bytes;
	}

	// The first held object that matches and was not dropped in this frame, or null.
	template <class Match>
	Tex *Take(Match match) {
		asked_++;
		for (int i = 0; i < count_; i++) {
			if (items_[i].frame != frame_ && match(items_[i].tex)) {
				taken_++;
				return Remove(i);
			}
		}
		return nullptr;
	}

	// How many textures asked for a held object so far, and how many got one.
	int Asked() const { return asked_; }
	int Taken() const { return taken_; }

	template <class Destroy>
	void DropOlderThan(int frame, Destroy destroy) {
		for (int i = 0; i < count_; ) {
			if (items_[i].frame < frame) {
				Tex *gone = Remove(i);
				destroy(gone);
			} else {
				i++;
			}
		}
	}

	template <class Destroy>
	void DropAll(Destroy destroy) {
		DropOlderThan(frame_ + 1, destroy);
	}

private:
	Tex *Remove(int i) {
		Tex *tex = items_[i].tex;
		bytes_ -= items_[i].bytes;
		items_[i] = items_[--count_];
		return tex;
	}

	struct Item {
		Tex *tex;
		int frame;  // host frame it was dropped in
		int bytes;
	};
	Item items_[MaxCount]{};
	int count_ = 0;
	int bytes_ = 0;
	int frame_ = 0;
	int asked_ = 0;
	int taken_ = 0;
};
