#include "clips.hpp"
#include "video-file.hpp"
#include <algorithm>

namespace tl {

using Lock = std::lock_guard<std::mutex>;
constexpr int64_t SHORTEST = 100000000; // 0.1 s

ClipRow::Clip *ClipRow::find(int id)
{
	for (auto &c : clips_)
		if (c.info.id == id)
			return &c;
	return nullptr;
}

void ClipRow::settle()
{
	for (auto &c : clips_) {
		if (c.info.done)
			continue;
		c.info.end = c.wantedEnd;
		if (c.info.lane == Lane::Effects)
			continue;
		for (auto &o : clips_) {
			const bool later = o.info.start > c.info.start ||
					   (o.info.start == c.info.start && o.info.id > c.info.id);
			if (o.info.lane == c.info.lane && later)
				c.info.end = std::min(c.info.end, o.info.start);
		}
	}
}

int ClipRow::add(const Media &media, Lane lane, int64_t start, uint32_t rate, int64_t lockedUntil)
{
	auto sound = std::make_unique<Music>(media, rate, false);
	const bool heard = sound->ok(), seen = media.footage || hasVideo(media.path);
	if (!(lane == Lane::Video || lane == Lane::Footage ? seen : heard) || start <= lockedUntil)
		return -1;
	int64_t full = sound->length();
	if (!heard)
		full = VideoReader(media, 16, 16).length();
	if (full <= 0) // not stated: plays to its end, whenever that is
		full = int64_t(3600) * 1000000000;
	Lock l(mutex_);
	const int id = nextId_++;
	clips_.push_back({{id, lane, media.path, start, start + full, full, 1.0f, false, false, seen, heard, false, media.footage}, start + full, 1.0f, std::move(sound)});
	settle();
	return id;
}

bool ClipRow::move(int id, Lane lane, int64_t start, int64_t lockedUntil)
{
	Lock l(mutex_);
	Clip *c = find(id);
	if (!c || c->info.started || c->info.start <= lockedUntil || start <= lockedUntil)
		return false;
	c->wantedEnd += start - c->info.start;
	c->info.start = start;
	if (!c->info.footage && (lane == Lane::Video ? c->info.hasPicture : c->info.hasSound))
		c->info.lane = lane;
	settle();
	return true;
}

bool ClipRow::trim(int id, int64_t end, int64_t lockedUntil)
{
	Lock l(mutex_);
	Clip *c = find(id);
	if (!c || c->info.done || c->info.end <= lockedUntil || end <= lockedUntil)
		return false;
	c->wantedEnd = std::clamp(end, c->info.start + SHORTEST, c->info.start + c->info.full);
	settle();
	return true;
}

void ClipRow::setVolume(int id, float volume)
{
	Lock l(mutex_);
	if (Clip *c = find(id))
		c->info.volume = volume;
}

void ClipRow::setKeepLive(int id, bool keep)
{
	Lock l(mutex_);
	if (Clip *c = find(id))
		c->info.keepLive = keep;
}

bool ClipRow::replaced(Lane by, int64_t t) const
{
	for (auto &c : clips_)
		if (c.info.lane == by && c.info.hasSound && !c.info.keepLive && c.info.start <= t && t < c.info.end)
			return true;
	return false;
}

float ClipRow::liveShare(int64_t t) const
{
	Lock l(mutex_);
	return replaced(Lane::Video, t) || replaced(Lane::Footage, t) ? 0.0f : 1.0f;
}

float ClipRow::footageShare(int64_t t) const
{
	Lock l(mutex_);
	return replaced(Lane::Video, t) ? 0.0f : 1.0f;
}

const ClipRow::Clip *ClipRow::covering(int64_t t) const
{
	const Clip *found = nullptr;
	for (auto &c : clips_)
		if ((c.info.lane == Lane::Video || (c.info.lane == Lane::Footage && !found)) && c.info.start <= t && t < c.info.end)
			found = &c;
	return found;
}

bool ClipRow::videoAt(int64_t t, ClipInfo &out) const
{
	Lock l(mutex_);
	const Clip *c = covering(t);
	if (c)
		out = c->info;
	return c;
}

bool ClipRow::videoAfter(int64_t t, int64_t until, ClipInfo &out, int64_t &from) const
{
	Lock l(mutex_);
	const Clip *now = covering(t), *best = nullptr;
	for (auto &c : clips_)
		for (int64_t at : {c.info.start, c.info.end}) {
			if (at <= t || at > until || (best && at >= from))
				continue;
			const Clip *then = covering(at);
			if (then && then != now) {
				best = then;
				from = at;
			}
		}
	if (best)
		out = best->info;
	return best;
}

bool ClipRow::remove(int id)
{
	Lock l(mutex_);
	auto it = std::find_if(clips_.begin(), clips_.end(), [&](const Clip &c) { return c.info.id == id; });
	if (it == clips_.end())
		return false;
	clips_.erase(it);
	settle();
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

int64_t ClipRow::musicEnd() const
{
	Lock l(mutex_);
	int64_t end = INT64_MIN;
	for (auto &c : clips_)
		if (c.info.lane == Lane::Music)
			end = std::max(end, c.info.end);
	return end;
}

bool ClipRow::mixInto(int64_t t, float *const *out, size_t frames, uint32_t rate, const float (&volume)[4])
{
	Lock l(mutex_);
	const int64_t blockEnd = t + (int64_t)frames * 1000000000 / rate;
	bool song = false;
	for (auto &c : clips_) {
		if (c.info.done || c.info.start >= blockEnd)
			continue;
		size_t skip = 0;
		const bool covered = c.info.lane == Lane::Footage && replaced(Lane::Video, t);
		const float v = covered ? 0.0f : c.info.volume * volume[(int)c.info.lane];
		if (!c.info.started) {
			if (c.info.start > t)
				skip = (size_t)((c.info.start - t) * rate / 1000000000);
			c.info.started = true; // from here on it just runs
			c.playedVolume = v;
		}
		float *at[2] = {out[0] + skip, out[1] + skip};
		// Its last block fades out, so a song cut short doesn't click.
		const bool last = c.info.end <= blockEnd;
		c.sound->mixInto(at, frames - skip, c.playedVolume, last ? 0.0f : v);
		c.playedVolume = v;
		song = song || c.info.lane == Lane::Music;
		if (last || (c.sound->finished() && c.info.lane != Lane::Video && c.info.lane != Lane::Footage)) {
			c.info.done = true;
			c.info.end = std::min(c.info.end, blockEnd);
			c.sound.reset();
		}
	}
	return song;
}

void ClipRow::prune(int64_t t)
{
	Lock l(mutex_);
	clips_.erase(std::remove_if(clips_.begin(), clips_.end(),
				    [&](const Clip &c) { return c.info.done && c.info.end < t; }),
		     clips_.end());
}

} // namespace tl
