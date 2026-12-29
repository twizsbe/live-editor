#include "clips.hpp"
#include <algorithm>

namespace tl {

using Lock = std::lock_guard<std::mutex>;

bool ClipRow::add(const std::string &path, int64_t start, uint32_t rate, int64_t lockedUntil)
{
	auto sound = std::make_unique<Music>(path, rate, false);
	if (!sound->ok() || start <= lockedUntil)
		return false;
	const int64_t length = sound->length();
	Lock l(mutex_);
	clips_.push_back({{nextId_++, path, start, length, false}, std::move(sound)});
	return true;
}

bool ClipRow::move(int id, int64_t start, int64_t lockedUntil)
{
	Lock l(mutex_);
	for (auto &c : clips_)
		if (c.info.id == id && !c.info.playing && c.info.start > lockedUntil && start > lockedUntil) {
			c.info.start = start;
			return true;
		}
	return false;
}

bool ClipRow::remove(int id)
{
	Lock l(mutex_);
	auto it = std::find_if(clips_.begin(), clips_.end(), [&](const Clip &c) { return c.info.id == id; });
	if (it == clips_.end())
		return false;
	clips_.erase(it);
	return true;
}

void ClipRow::clear()
{
	Lock l(mutex_);
	clips_.clear();
}

std::vector<ClipInfo> ClipRow::list() const
{
	Lock l(mutex_);
	std::vector<ClipInfo> out;
	for (auto &c : clips_)
		out.push_back(c.info);
	return out;
}

void ClipRow::mixInto(int64_t t, float *const *out, size_t frames, uint32_t rate, float volume)
{
	Lock l(mutex_);
	for (auto &c : clips_) {
		size_t skip = 0;
		if (!c.info.playing) {
			const int64_t wait = c.info.start - t;
			if (wait >= (int64_t)frames * 1000000000 / rate)
				continue;
			if (wait > 0)
				skip = (size_t)(wait * rate / 1000000000);
			c.info.playing = true; // from here on it just runs
		}
		float *at[2] = {out[0] + skip, out[1] + skip};
		c.sound->mixInto(at, frames - skip, volume);
	}
	clips_.erase(std::remove_if(clips_.begin(), clips_.end(), [](const Clip &c) { return c.sound->finished(); }),
		     clips_.end());
}

} // namespace tl
