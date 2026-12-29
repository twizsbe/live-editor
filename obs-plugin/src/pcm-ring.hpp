// Timestamped audio history for one track. Pure logic, no OBS.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <vector>

namespace tl {

class PcmRing {
public:
	explicit PcmRing(uint32_t rate = 48000, size_t channels = 2) : rate_(rate), channels_(channels) {}

	// `planes[ch]` holds `frames` samples that start at time `ts`.
	void push(int64_t ts, const float *const *planes, size_t frames)
	{
		std::lock_guard<std::mutex> l(mutex_);
		Chunk c;
		c.pos = toSample(ts);
		// Timestamps are rounded to whole ns; close a one-sample seam.
		if (!chunks_.empty()) {
			const int64_t expected = chunks_.back().pos + (int64_t)chunks_.back().frames;
			if (std::abs(c.pos - expected) <= 2)
				c.pos = expected;
			else if (c.pos < expected)
				return; // went backwards: keep what we have
		}
		c.frames = frames;
		c.data.resize(frames * channels_);
		for (size_t ch = 0; ch < channels_; ch++)
			if (planes[ch])
				std::copy_n(planes[ch], frames, c.data.data() + ch * frames);
		chunks_.push_back(std::move(c));
	}

	// Adds gain-ramped audio for [ts, ts+frames) to `out`. Gaps are silent.
	// gain(i) gives the gain of the i-th sample.
	template<class Gain> void mixInto(int64_t ts, float *const *out, size_t frames, Gain gain) const
	{
		std::lock_guard<std::mutex> l(mutex_);
		const int64_t a = toSample(ts), b = a + (int64_t)frames;
		auto it = std::partition_point(chunks_.begin(), chunks_.end(), [&](const Chunk &c) {
			return c.pos + (int64_t)c.frames <= a;
		});
		for (; it != chunks_.end() && it->pos < b; ++it) {
			const int64_t s = std::max(a, it->pos), e = std::min(b, it->pos + (int64_t)it->frames);
			for (size_t ch = 0; ch < channels_; ch++) {
				const float *src = it->data.data() + ch * it->frames - it->pos;
				for (int64_t i = s; i < e; i++)
					out[ch][i - a] += src[i] * gain(size_t(i - a));
			}
		}
	}

	void dropBefore(int64_t ts)
	{
		std::lock_guard<std::mutex> l(mutex_);
		const int64_t a = toSample(ts);
		while (!chunks_.empty() && chunks_.front().pos + (int64_t)chunks_.front().frames <= a)
			chunks_.pop_front();
	}

	size_t bytes() const
	{
		std::lock_guard<std::mutex> l(mutex_);
		size_t n = 0;
		for (auto &c : chunks_)
			n += c.data.size() * sizeof(float);
		return n;
	}

private:
	struct Chunk {
		int64_t pos = 0;
		size_t frames = 0;
		std::vector<float> data;
	};
	// Split into seconds first so the multiplication cannot overflow.
	int64_t toSample(int64_t ts) const
	{
		const int64_t s = ts / 1000000000, r = ts % 1000000000;
		return s * rate_ + (r * rate_ + 500000000) / 1000000000;
	}

	mutable std::mutex mutex_;
	std::deque<Chunk> chunks_;
	uint32_t rate_;
	size_t channels_;
};

} // namespace tl
