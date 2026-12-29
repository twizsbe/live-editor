// The second playhead: lets the editor see and hear any recorded moment while
// viewers keep watching something else. Its sound goes to OBS's monitoring
// device only and is never part of the stream.
#pragma once
#include "clips.hpp"
#include "previews.hpp"
#include "track.hpp"
#include "video-file.hpp"
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <thread>

struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace tl {

// The devices the review is heard on, to tell which recordings would pick it up.
struct Speakers {
	std::string monitoring, systemDefault;
	bool capturedBy(obs_source_t *source) const;
	static Speakers find();
};

class Review {
public:
	struct Host {
		// Adds the sound at moment t: the edit, or with `only` one track.
		std::function<void(int64_t t, float *const *out, size_t frames, int only)> mix;
		std::function<float(Lane)> volume;
		std::function<std::vector<Packet>(int track, int64_t after, int64_t t)> packets;
		std::function<AVCodecContext *(int track)> decoder;
		ClipRow *clips;
	};
	explicit Review(Host host);
	~Review();
	Review(const Review &) = delete;
	Review &operator=(const Review &) = delete;

	void play(int64_t from);
	void pause();
	bool playing() const { return playing_; }
	int64_t position() const; // the moment heard right now
	void listenTo(int track) { only_ = track; } // -1 = the edit
	void setVolume(float v) { obs_source_set_volume(speaker_, v); }
	// Sound may have come out of the speakers at that time (system clock).
	bool audibleAt(int64_t time) const;

	// Ask for the full-size picture of a track at t; it arrives a little later.
	void look(int track, int64_t t);
	// The same for a video on the timeline; `track` is any number for it.
	void lookAtFile(int track, int64_t t, const Media &media, int64_t start);
	SmallPicturePtr seen(int track, int64_t t) const;
	// The next cut, so the camera it goes to is ready in time. -1 = none.
	void comingUp(int track, int64_t cut);

	obs_source_t *speaker() const { return speaker_; } // for the tests

private:
	struct Playing {
		std::unique_ptr<Music> sound;
		int64_t origin, next;
	};
	void soundLoop(int64_t from);
	void mixClips(int64_t t, float *const *out, size_t frames, uint32_t rate);
	void pictureLoop();
	struct Decoder {
		int track = -1;
		int64_t decoded = INT64_MIN; // up to here
		AVCodecContext *codec = nullptr;
		AVFrame *last = nullptr;
		bool fresh = false; // `last` hasn't been shown
	};
	// Decodes up to t, at most `most` pictures. True once it got there.
	bool decode(Decoder &d, int track, int64_t t, size_t most);
	static void close(Decoder &d);
	SmallPicturePtr shown(Decoder &d); // the picture just decoded, if it is new
	SmallPicturePtr fromFile(const Media &media, int64_t start, int64_t t);

	Host host_;
	obs_source_t *speaker_;
	std::thread soundThread_, pictureThread_;
	std::atomic<bool> playing_{false}, quit_{false};
	std::atomic<int> only_{-1};
	std::atomic<int64_t> offset_{0}, loudFrom_{0}, silentAt_{0};
	std::map<int, Playing> clipSounds_; // sound thread only

	mutable std::mutex mutex_;
	std::condition_variable wake_;
	int wantTrack_ = -1;
	int64_t wantTime_ = 0, wantStart_ = 0;
	int nextTrack_ = -1;
	int64_t nextCut_ = 0;
	Media wantFile_{""}; // empty = a camera
	bool wanted_ = false;
	struct Seen {
		int track;
		SmallPicturePtr picture;
	};
	std::deque<Seen> seen_; // the latest, some a little ahead of time
	void put(int track, SmallPicturePtr p); // mutex_ held

	std::unique_ptr<VideoReader> file_; // picture thread only
	Media fileOpen_{""};
	Decoder now_, next_; // picture thread only, as are these
	AVPacket *packet_ = nullptr;
	AVFrame *frame_ = nullptr;
	SwsContext *sws_ = nullptr;
};

void registerReviewType();

} // namespace tl
