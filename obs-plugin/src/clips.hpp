// The videos, music and sound effects tracks, and camera footage that was moved:
// placed at a moment on the
// timeline, untouched by cuts between scenes.
#pragma once
#include "music.hpp"
#include <memory>
#include <mutex>
#include <vector>

namespace tl {

// One video and one song play at a time: each stops where the next one begins.
// Sound effects may overlap. A video covers the cameras and, unless it is silent
// or set to keep them, takes the place of all live sound.
// Moved footage covers the cameras too, below any video, and has no track of its own.
enum class Lane { Video, Music, Effects, Footage };
constexpr Lane LANES[] = {Lane::Video, Lane::Music, Lane::Effects};

struct ClipInfo {
	int id;
	Lane lane;
	std::string path; // for footage, the camera's name
	int64_t start, end; // capture time, ns; `end` is where it really stops
	int64_t full;       // length of the whole file
	float volume;
	bool started, done;
	bool hasPicture, hasSound;
	bool keepLive; // video: live sound stays on under it
	FootagePtr footage;
	int64_t offset = 0; // how far into the file it starts
	int64_t fadeIn = 0, fadeOut = 0; // of its sound
	bool piece = false;  // of one that was split
	bool joined = false; // the same file simply goes on after it
	int64_t origin() const { return start - offset; } // where the whole file would start
	float gain(int64_t t) const; // what the fades do at t
	Media media() const { return {path, footage}; }
};

class ClipRow {
public:
	// Returns the new clip's id, or -1: nothing in the file can play on
	// this track, or the moment is already going out.
	int add(const Media &media, Lane lane, int64_t start, uint32_t rate, int64_t lockedUntil);
	bool move(int id, Lane lane, int64_t start, int64_t lockedUntil);
	bool trim(int id, int64_t end, int64_t lockedUntil);
	bool trimStart(int id, int64_t start, int64_t lockedUntil);
	// Makes two of it, which play as one until something is changed.
	// Returns the second one's id, or -1.
	int split(int id, int64_t at, uint32_t rate, int64_t lockedUntil);
	void setFades(int id, int64_t in, int64_t out);
	void setVolume(int id, float volume);
	void setKeepLive(int id, bool keep);
	bool remove(int id); // also stops one that is playing
	void clear();
	std::vector<ClipInfo> list() const;
	int64_t musicEnd() const; // when the last song stops; INT64_MIN = no songs

	// Adds what plays at capture time t. True if that includes a song.
	bool mixInto(int64_t t, float *const *out, size_t frames, uint32_t rate, const float (&volume)[4]);
	// 0 while a video takes the place of live sound, else 1.
	float liveShare(int64_t t) const;
	// The same for moved footage, which only a video can replace.
	float footageShare(int64_t t) const;
	// The video or footage covering the cameras at t.
	bool videoAt(int64_t t, ClipInfo &out) const;
	// The next one to do so after t, up to `until`; `from` = when.
	bool videoAfter(int64_t t, int64_t until, ClipInfo &out, int64_t &from) const;
	// Forget clips that ended before t.
	void prune(int64_t t);

private:
	struct Clip {
		ClipInfo info;
		int64_t wantedEnd; // before the next song cuts it short
		float playedVolume;
		bool ready; // `sound` is at the right place
		std::unique_ptr<Music> sound;
	};
	void settle(); // works out every `end`
	Clip *find(int id);
	const Clip *covering(int64_t t) const;
	bool replaced(Lane by, int64_t t) const;

	mutable std::mutex mutex_;
	std::vector<Clip> clips_;
	int nextId_ = 0;
};

} // namespace tl
