// The audio row: songs and sounds dropped at a moment on the timeline. Each
// plays once from there, untouched by cuts between scenes.
#pragma once
#include "music.hpp"
#include <memory>
#include <mutex>
#include <vector>

namespace tl {

struct ClipInfo {
	int id;
	std::string path;
	int64_t start, length; // capture time, ns
	bool playing;
};

class ClipRow {
public:
	// All return false when it can't be done: the file has no sound, or the
	// moment is already going out.
	bool add(const std::string &path, int64_t start, uint32_t rate, int64_t lockedUntil);
	bool move(int id, int64_t start, int64_t lockedUntil);
	bool remove(int id); // also stops one that is playing
	void clear();
	std::vector<ClipInfo> list() const;

	// Adds what plays at capture time t.
	void mixInto(int64_t t, float *const *out, size_t frames, uint32_t rate, float volume);

private:
	struct Clip {
		ClipInfo info;
		std::unique_ptr<Music> sound;
	};
	mutable std::mutex mutex_;
	std::vector<Clip> clips_;
	int nextId_ = 0;
};

} // namespace tl
