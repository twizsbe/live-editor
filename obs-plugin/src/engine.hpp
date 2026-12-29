// Ties it together: records the chosen scenes, and plays the edited result
// `delay` later through the "Timeline" source.
#pragma once
#include "edl.hpp"
#include "music.hpp"
#include "track.hpp"
#include <functional>
#include <memory>
#include <vector>

namespace tl {

struct EngineSettings {
	int64_t delay = 180 * SEC;
	std::string encoder;
	int bitrateKbps = 12000;
	int64_t frame = 0; // length of one picture; filled in by start()
};

struct TrackInfo {
	int id;
	std::string name;
	size_t bytes;
};

class Engine {
public:
	static Engine &get();

	// Starts recording `scenes`; the first one is the default. Call from the
	// UI thread, as for stop().
	bool start(const std::vector<obs_source_t *> &scenes, EngineSettings settings, std::string &error);
	void stop();
	bool running() const { return running_; }

	int64_t delay() const { return settings_.delay; }
	int64_t liveEdge() const;    // capture time of what happens now
	int64_t playhead() const;    // capture time of what goes out now
	int64_t lockedUntil() const; // edits must come after this
	std::vector<TrackInfo> tracks() const;

	Edl &edl() { return edl_; }
	// "From this moment on, show this track."
	bool cutAt(int64_t t, int track, const std::string &transition, int64_t duration);

	bool setMusic(const std::string &path); // empty path = no music
	void setMusicVolume(float v) { musicVolume_ = v; }

	// Called by the Timeline source.
	void attachProgram(obs_source_t *program);
	void detachProgram(obs_source_t *program);
	void tickProgram();
	void renderProgram();
	void enumProgram(obs_source_enum_proc_t cb, void *param);

private:
	Mix resolve(int64_t t) const;
	Track *find(int id) const;
	void mixLoop();
	void mixBlock(int64_t ts, float *const *out, size_t frames);
	void replaceTransition(const std::string &id);
	void dropTransition(bool programGoing = false);

	EngineSettings settings_;
	Edl edl_;
	std::atomic<bool> running_{false};

	mutable std::mutex tracksMutex_;
	std::vector<std::unique_ptr<Track>> tracks_;

	std::mutex programMutex_;
	obs_source_t *program_ = nullptr;
	obs_source_t *transition_ = nullptr;
	std::string transitionId_;
	int shownTrack_ = -1;

	std::mutex musicMutex_;
	std::unique_ptr<Music> music_;
	std::atomic<float> musicVolume_{0.5f};

	std::thread mixer_;
	std::atomic<bool> quit_{false};
};

void registerProgramType();

} // namespace tl
