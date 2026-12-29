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

float ClipInfo::gain(int64_t t) const
{
	// Trimmed shorter than its fades: both shrink.
	const double fit = std::min(1.0, double(end - start) / std::max(1.0, double(fadeIn + fadeOut)));
	double g = 1;
	if (fadeIn > 0)
		g = std::min(g, double(t - start) / (double(fadeIn) * fit));
	if (fadeOut > 0)
		g = std::min(g, double(end - t) / (double(fadeOut) * fit));
	return (float)std::clamp(g, 0.0, 1.0);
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
	for (auto &c : clips_) {
		c.info.joined = false;
		for (auto &o : clips_)
			if (&o != &c && o.info.lane == c.info.lane && o.info.path == c.info.path && o.info.footage == c.info.footage &&
			    o.info.start == c.info.end && o.info.origin() == c.info.origin() && !o.info.fadeIn && !c.info.fadeOut)
				c.info.joined = true;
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
	clips_.push_back({{id, lane, media.path, start, start + full, full, 1.0f, false, false, seen, heard, false, media.footage}, start + full, 1.0f, true, std::move(sound)});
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
	c->wantedEnd = std::max(c->info.start + SHORTEST, std::min(end, c->info.origin() + c->info.full));
	settle();
	return true;
}

bool ClipRow::trimStart(int id, int64_t start, int64_t lockedUntil)
{
	Lock l(mutex_);
	Clip *c = find(id);
	if (!c || c->info.started || c->info.start <= lockedUntil)
		return false;
	start = std::min(std::max({start, c->info.origin(), lockedUntil + 1}), c->info.end - SHORTEST);
	if (start <= lockedUntil)
		return false;
	c->info.offset += start - c->info.start;
	c->info.start = start;
	c->ready = false;
	settle();
	return true;
}

int ClipRow::split(int id, int64_t at, uint32_t rate, int64_t lockedUntil)
{
	Media media("");
	{
		Lock l(mutex_);
		if (Clip *c = find(id))
			media = c->info.media();
		else
			return -1;
	}
	auto sound = std::make_unique<Music>(media, rate, false); // opens the file, so not under the lock
	Lock l(mutex_);
	Clip *c = find(id);
	if (c) { // on a whole sample, so none is lost or heard twice
		const int64_t samples = std::max<int64_t>(0, at - c->info.origin()) * rate / 1000000000;
		at = c->info.origin() + (samples * 1000000000 + rate - 1) / rate;
	}
	if (!c || c->info.done || at <= lockedUntil || at < c->info.start + SHORTEST || at > c->info.end - SHORTEST)
		return -1;
	c->info.piece = true;
	ClipInfo second = c->info;
	second.id = nextId_++;
	second.offset += at - second.start;
	second.start = at;
	second.started = false;
	second.fadeIn = 0;
	const int64_t wantedEnd = c->wantedEnd;
	c->info.fadeOut = 0;
	c->wantedEnd = at;
	clips_.push_back({second, wantedEnd, 1.0f, false, std::move(sound)});
	settle();
	return second.id;
}

void ClipRow::setFades(int id, int64_t in, int64_t out)
{
	Lock l(mutex_);
	Clip *c = find(id);
	if (!c)
		return;
	const int64_t length = c->info.end - c->info.start;
	if (!c->info.started)
		c->info.fadeIn = std::clamp<int64_t>(in, 0, length);
	c->info.fadeOut = std::clamp<int64_t>(out, 0, length - std::min(length, c->info.fadeIn));
	settle();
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
		// Finding the place in the file can take a moment, so a little early.
		if (!c.ready && !c.info.done && c.info.start < blockEnd + 200000000) {
			c.sound->skipTo(c.info.offset);
			c.ready = true;
		}
		if (c.info.done || c.info.start >= blockEnd)
			continue;
		size_t skip = 0;
		const bool covered = c.info.lane == Lane::Footage && replaced(Lane::Video, t);
		const float loud = covered ? 0.0f : c.info.volume * volume[(int)c.info.lane], v = loud * c.info.gain(blockEnd);
		if (!c.info.started) {
			if (c.info.start > t)
				skip = (size_t)((c.info.start - t) * rate / 1000000000);
			c.info.started = true; // from here on it just runs
			c.playedVolume = loud * c.info.gain(std::max(t, c.info.start));
		}
		float *at[2] = {out[0] + skip, out[1] + skip};
		// Its last block fades out, so a song cut short doesn't click.
		const bool last = c.info.end <= blockEnd;
		// Where the same file goes on, not even that: it stops to the sample.
		size_t n = frames;
		if (last && c.info.joined)
			n = std::min(frames, (size_t)(std::max<int64_t>(0, c.info.end - t) * rate / 1000000000));
		c.sound->mixInto(at, n - std::min(n, skip), c.playedVolume, last && !c.info.joined ? 0.0f : v);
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
