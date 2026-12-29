// Takes all live sound out of what OBS sends, and records it instead.
//
// OBS mixes some sound straight into the stream, past any scene: the mic and
// desktop audio from Settings > Audio, and any source that is in use in two
// places at once (such as one mic added to two scenes). Left alone, viewers
// would hear those minutes before the picture. So every tick, on OBS's audio
// thread, this copies each source's finished sound (volume, mute and sync
// offset applied) and then blanks it before OBS adds up the stream. Nothing in
// the user's audio setup is changed, so nothing needs undoing after a crash.
#pragma once
#include "pcm-ring.hpp"
#include <functional>
#include <obs-module.h>
#include <string>
#include <vector>

namespace tl {

class LiveSound {
public:
	struct Scene {
		obs_source_t *source;
		PcmRing *sound;
	};
	// `ownChannel` is the OBS output channel the timeline plays on.
	explicit LiveSound(uint32_t ownChannel);
	// Audio thread, after OBS has rendered all sources of all `scenes`.
	// `leaveOut` picks sources to blank but not record.
	void collect(const std::vector<Scene> &scenes, int64_t dropBefore,
		     const std::function<bool(obs_source_t *)> &leaveOut);
	// Mic, desktop and the like: heard whichever scene is shown.
	const PcmRing &everywhere() const { return everywhere_; }
	std::vector<std::string> everywhereNames() const;

private:
	const uint32_t ownChannel_;
	PcmRing everywhere_;
	mutable std::mutex mutex_;
	std::vector<std::string> names_;
};

} // namespace tl
