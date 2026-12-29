// Ties it together: records the chosen scenes, and plays the edited result
// `delay` later over everything else OBS shows, so nothing live gets out.
#pragma once
#include "clips.hpp"
#include "edl.hpp"
#include "live-sound.hpp"
#include "music.hpp"
#include "previews.hpp"
#include "review.hpp"
#include "track.hpp"
#include "clip-saver.hpp"
#include "video-file.hpp"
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
	int64_t untilOnAir() const;  // time until the first recorded picture goes out
	int64_t lockedUntil() const; // edits must come after this
	int64_t rewindLimit() const; // the oldest moment that can still be played or used
	std::vector<TrackInfo> tracks() const;

	Edl &edl() { return edl_; }
	// "From this moment on, show this track."
	bool cutAt(int64_t t, int track, const std::string &transition, int64_t duration);
	// How clicking a scene in OBS switches to it on the timeline.
	void setClickTransition(const std::string &id, int64_t duration);
	// Name of a scene that was clicked but isn't recorded; empty if none.
	std::string takeMissedScene();

	bool setMusic(const std::string &path); // loops under everything; empty path = none
	ClipRow &clips() { return clips_; }
	int addClip(const std::string &path, Lane lane, int64_t start); // -1 = refused
	// Takes what `track` recorded in [from, to) and has it go out from
	// `start`. The cameras' own order isn't changed. -1 = refused.
	int splitClip(int id, int64_t at); // the second part's id, or -1
	int addFootage(int track, int64_t from, int64_t to, int64_t start, bool moved = false);
	// Moves a block of the cameras' track by `by`; another camera fills the
	// place it leaves. A part that has gone out stays.
	bool moveBlock(const Block &block, int64_t by);
	// Undoes that; false = its old place is already going out.
	bool putBack(int clip);
	// What a scene shows now, or showed at moment t.
	SmallPicturePtr livePicture(int track) const;
	SmallPicturePtr pictureAt(int track, int64_t t) const;
	size_t previewBytes() const;
	int onAir() const { return edl_.at(playhead()).to; }
	int64_t startedAt() const { return startedAt_; }
	// Sources outside the scenes (mic, desktop) that are delayed as well.
	std::vector<std::string> soundEverywhere() const;
	void setVolume(Lane lane, float v) { volume_[(int)lane] = v; }
	// Saves the last `length` of what viewers got. Returns its real length, 0
	// if that failed.
	int64_t saveClip(const std::string &path, int64_t length) { return saver_.save(path, length); }
	size_t clipBytes() const { return saver_.bytes(); }

	// The second playhead, for the editor's eyes and ears only. While it is
	// audible, recordings of the device it is heard on are left out of the
	// stream; the name of the first one is returned, empty if none.
	std::string playReview(int64_t from);
	void pauseReview();
	Review *review() { return review_.get(); } // UI thread; null = not running

	// Called by the Timeline source.
	void tickProgram();
	void renderProgram();
	void enumProgram(obs_source_enum_proc_t cb, void *param);

private:
	Mix resolve(int64_t t) const;
	Track *find(int id) const;
	void mixLoop();
	void mixScenes(int64_t t, float *const *out, size_t frames, int only);
	void mixBlock(int64_t ts, float *const *out, size_t frames);
	void replaceTransition(const std::string &id);
	void setFade(const Mix &m);
	void dropProgram();
	void audioTick(int track);
	void addCutTo(obs_source_t *scene);
	void watch(obs_source_t *transition, bool on);
	static void onChannelChange(void *engine, calldata_t *cd);
	static void onTransitionStart(void *engine, calldata_t *cd);

	EngineSettings settings_;
	Edl edl_;
	std::atomic<bool> running_{false};
	int64_t startedAt_ = 0;

	mutable std::mutex tracksMutex_;
	std::vector<std::unique_ptr<Track>> tracks_;
	std::unique_ptr<LiveSound> live_;
	std::unique_ptr<Previews> previews_;
	std::unique_ptr<Review> review_;
	std::atomic<Review *> heard_{nullptr}; // for the audio thread
	Speakers speakers_; // guarded by tracksMutex_

	std::mutex programMutex_;
	obs_source_t *program_ = nullptr;
	obs_source_t *transition_ = nullptr;
	std::string transitionId_;
	int shownTrack_ = -1;
	bool fading_ = false;

	std::mutex musicMutex_;
	std::unique_ptr<Music> music_;
	ClipRow clips_;
	std::atomic<float> volume_[4] = {1.0f, 0.5f, 0.5f, 1.0f}; // by Lane
	ClipSaver saver_;

	// The video covering the cameras. Graphics thread only.
	struct Video {
		int id;
		int64_t start, from; // `from`: first moment it is on screen
		std::unique_ptr<VideoPlayer> player;
		FilePicture picture;
		gs_texture_t *texture = nullptr;
	};
	void tickVideo(int64_t t);
	void renderVideo(uint32_t cx, uint32_t cy);
	std::vector<Video> videos_; // ones on air or coming up
	std::vector<std::unique_ptr<VideoPlayer>> closing_;
	int videoOnAir_ = -1;
	float loopVolume_ = 0; // as last played; mixer thread only

	std::mutex clickMutex_;
	std::string clickTransition_, missedScene_;
	int64_t clickDuration_ = 0;

	std::thread mixer_;
	std::atomic<bool> quit_{false};
};

void registerProgramType();

} // namespace tl
