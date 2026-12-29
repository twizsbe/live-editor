#include "edl.hpp"
#include <algorithm>
#include <iterator>

namespace tl {

using Lock = std::lock_guard<std::mutex>;

void Edl::reset(int defaultTrack)
{
	Lock l(mutex_);
	cuts_.clear();
	default_ = base_ = defaultTrack;
}

void Edl::setDefaultTrack(int track)
{
	Lock l(mutex_);
	default_ = track;
	if (cuts_.empty())
		base_ = track;
}

int Edl::defaultTrack() const
{
	Lock l(mutex_);
	return default_;
}

int Edl::trackAt(int64_t t) const
{
	auto it = cuts_.upper_bound(t);
	return it == cuts_.begin() ? base_ : std::prev(it)->second.track;
}

// A new cut close behind one that is already on its way out would shorten that
// one's transition half way through.
bool Edl::disturbsLocked(int64_t t, int64_t lockedUntil) const
{
	auto it = cuts_.lower_bound(t);
	if (it == cuts_.begin())
		return false;
	--it;
	const int64_t d = it->second.duration;
	return it->first - d / 2 <= lockedUntil && t - it->first < d;
}

bool Edl::addCut(int64_t t, Cut cut, int64_t lockedUntil)
{
	Lock l(mutex_);
	if (t - cut.duration / 2 <= lockedUntil || disturbsLocked(t, lockedUntil))
		return false;
	cuts_[t] = std::move(cut);
	return true;
}

bool Edl::moveCut(int64_t from, int64_t to, int64_t lockedUntil)
{
	Lock l(mutex_);
	auto it = cuts_.find(from);
	if (it == cuts_.end())
		return false;
	const int64_t half = it->second.duration / 2;
	if (from - half <= lockedUntil || to - half <= lockedUntil)
		return false;
	if (from == to)
		return true;
	// A cut may not jump over its neighbours.
	if (it != cuts_.begin() && to <= std::prev(it)->first)
		return false;
	auto next = std::next(it);
	if (next != cuts_.end() && to >= next->first)
		return false;
	if (disturbsLocked(std::min(from, to), lockedUntil))
		return false;
	Cut c = it->second;
	cuts_.erase(it);
	cuts_[to] = std::move(c);
	return true;
}

bool Edl::removeCut(int64_t t, int64_t lockedUntil)
{
	Lock l(mutex_);
	auto it = cuts_.find(t);
	if (it == cuts_.end() || t - it->second.duration / 2 <= lockedUntil)
		return false;
	cuts_.erase(it);
	return true;
}

bool Edl::setRange(int64_t start, int64_t end, Cut cut, int64_t lockedUntil)
{
	Lock l(mutex_);
	if (end <= start || start - cut.duration / 2 <= lockedUntil || disturbsLocked(start, lockedUntil))
		return false;
	Cut after = cut;
	after.track = trackAt(end);
	const bool cutAtEnd = cuts_.count(end) > 0;
	cuts_.erase(cuts_.lower_bound(start), cuts_.lower_bound(end));
	if (!cutAtEnd && after.track != cut.track)
		cuts_[end] = after;
	cuts_[start] = std::move(cut);
	return true;
}

void Edl::removeTrack(int track)
{
	Lock l(mutex_);
	for (auto &c : cuts_)
		if (c.second.track == track)
			c.second.track = default_;
	if (base_ == track)
		base_ = default_;
}

// A transition may not reach past the middle of the blocks on either side, so
// two transitions never overlap.
int64_t Edl::clampedDuration(std::map<int64_t, Cut>::const_iterator it) const
{
	int64_t d = it->second.duration;
	if (it->second.transition.empty())
		return 0;
	if (it != cuts_.begin())
		d = std::min(d, it->first - std::prev(it)->first);
	auto next = std::next(it);
	if (next != cuts_.end())
		d = std::min(d, next->first - it->first);
	return std::max<int64_t>(d, 0);
}

Mix Edl::at(int64_t t) const
{
	Lock l(mutex_);
	Mix m;
	auto next = cuts_.upper_bound(t);
	auto active = cuts_.end();
	if (next != cuts_.end() && t >= next->first - clampedDuration(next) / 2 && clampedDuration(next) > 0)
		active = next; // the coming cut has already started fading in
	else if (next != cuts_.begin())
		active = std::prev(next);
	if (active == cuts_.end()) {
		m.from = m.to = base_;
		return m;
	}
	const int64_t d = clampedDuration(active);
	m.to = active->second.track;
	m.from = active == cuts_.begin() ? base_ : std::prev(active)->second.track;
	m.cutTime = active->first;
	m.duration = d;
	m.transition = active->second.transition;
	if (d > 0)
		m.mix = std::clamp(double(t - (active->first - d / 2)) / double(d), 0.0, 1.0);
	return m;
}

std::vector<Block> Edl::blocks(int64_t start, int64_t end) const
{
	Lock l(mutex_);
	std::vector<Block> out;
	int64_t s = start;
	int track = trackAt(start);
	bool fade = false;
	for (auto it = cuts_.upper_bound(start); it != cuts_.end() && it->first < end; ++it) {
		out.push_back({s, it->first, track, fade});
		s = it->first;
		track = it->second.track;
		fade = clampedDuration(it) > 0;
	}
	out.push_back({s, end, track, fade});
	return out;
}

void Edl::prune(int64_t t)
{
	Lock l(mutex_);
	// Keep the last cut before t: a fade out of it may still be running.
	while (cuts_.size() > 1 && std::next(cuts_.begin())->first + SEC * 10 < t) {
		base_ = cuts_.begin()->second.track;
		cuts_.erase(cuts_.begin());
	}
}

size_t Edl::size() const
{
	Lock l(mutex_);
	return cuts_.size();
}

} // namespace tl
