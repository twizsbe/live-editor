// The edit list: which track is on air at each moment.
//
// Pure logic, no OBS. All times are "capture time" in nanoseconds: the moment
// something happened in front of the camera, not the moment it goes out.
#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace tl {

constexpr int64_t MS = 1000000;
constexpr int64_t SEC = 1000 * MS;
constexpr int64_t NONE = INT64_MIN; // no moment

struct Cut {
	int track = 0;                // track on air from this moment on
	std::string transition;       // OBS transition id; empty = hard cut
	int64_t duration = 0;         // transition length, centred on the cut
};

struct Block {
	int64_t start, end;
	int track;
	bool fade;
};

// What is on air at one instant. When mix < 1, `from` is still fading out.
struct Mix {
	int from = 0, to = 0;
	double mix = 1.0;             // share of `to`, 0..1
	int64_t cutTime = INT64_MIN;  // identifies the cut that led here
	std::string transition;
	int64_t duration = 0;         // after clamping to the neighbouring blocks
};

class Edl {
public:
	void reset(int defaultTrack);
	void setDefaultTrack(int track);
	int defaultTrack() const;

	// Edits at or before `lockedUntil` are refused: that part is already
	// on its way out.
	bool addCut(int64_t t, Cut cut, int64_t lockedUntil);
	bool moveCut(int64_t from, int64_t to, int64_t lockedUntil);
	bool removeCut(int64_t t, int64_t lockedUntil);
	// Put `track` on air for [start, end); what followed `end` is unchanged.
	bool setRange(int64_t start, int64_t end, Cut cut, int64_t lockedUntil);
	void removeTrack(int track);

	Mix at(int64_t t) const;
	std::vector<Block> blocks(int64_t start, int64_t end) const;
	// Forget cuts that can no longer matter for times >= t.
	void prune(int64_t t);
	size_t size() const;

private:
	int trackAt(int64_t t) const;
	bool disturbsLocked(int64_t t, int64_t lockedUntil) const;
	int64_t clampedDuration(std::map<int64_t, Cut>::const_iterator it) const;

	mutable std::mutex mutex_;
	std::map<int64_t, Cut> cuts_;
	int default_ = 0;
	int base_ = 0; // on air before the first remaining cut
};

} // namespace tl
