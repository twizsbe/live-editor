// One recorded scene: captures it while it is off air, holds the recording for
// the length of the delay, and plays it back late.
#pragma once
#include "pcm-ring.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <obs-module.h>
#include <string>
#include <thread>

struct AVCodecContext;
struct AVFrame;
struct SwsContext;

namespace tl {

struct TrackSettings {
	std::string encoder; // empty = pick the best one available
	int bitrateKbps = 12000;
	int64_t delay = 0;
	// Called on the audio thread each time OBS has the sound of this scene.
	std::function<void(int id)> onAudioTick;
};

// One compressed picture.
struct Packet {
	std::shared_ptr<const std::vector<uint8_t>> data;
	int64_t ts;
	bool key;
};

class Track {
public:
	Track(int id, obs_source_t *scene, TrackSettings settings);
	~Track();
	Track(const Track &) = delete;
	Track &operator=(const Track &) = delete;

	bool start(std::string &error);
	void stop();

	int id() const { return id_; }
	const std::string &name() const { return name_; }
	const std::string &encoderId() const { return encoderId_; }
	obs_source_t *scene() const { return scene_; }
	// The delayed picture, as an OBS source transitions can use.
	obs_source_t *delayed() const { return delayed_; }
	PcmRing &audio() { return pcm_; }
	// True if this track was recording at capture time t.
	bool covers(int64_t t) const;
	size_t bufferedBytes() const;
	// The packets after `after` up to t; from the keyframe before t if `after`
	// is NONE. For looking at any moment that is still to go out.
	std::vector<Packet> packets(int64_t after, int64_t t) const;
	AVCodecContext *newDecoder() const; // the caller frees it; null = failed

	// Callbacks from OBS.
	void onPacket(const encoder_packet *packet);
	void advance();
	void renderDelayed();

private:
	struct Picture {
		std::vector<uint8_t> bgrx;
		int64_t ts = 0;
		uint32_t width = 0, height = 0;
	};
	void trimPackets(int64_t play);
	void closeDecoder();
	void decodeLoop();
	void receiveFrames();

	friend struct Tap;
	const int id_;
	std::string name_;
	TrackSettings settings_;
	std::string encoderId_;

	obs_source_t *scene_ = nullptr;
	obs_source_t *tap_ = nullptr;
	obs_source_t *delayed_ = nullptr;
	obs_view_t *view_ = nullptr;
	obs_encoder_t *encoder_ = nullptr;
	obs_output_t *output_ = nullptr;
	bool running_ = false;

	mutable std::mutex mutex_; // guards everything down to packetBytes_
	std::condition_variable wake_;
	std::deque<Packet> packets_; // the first `next_` are decoded already
	size_t next_ = 0;
	std::deque<Picture> pictures_;
	Picture due_; // what playback shows right now
	bool dueIsNew_ = false;
	std::vector<std::vector<uint8_t>> spare_;
	size_t packetBytes_ = 0;
	std::atomic<int64_t> firstTs_{INT64_MAX};
	std::atomic<bool> quit_{false};
	std::thread thread_;
	int64_t frameInterval_ = 0;
	int width_ = 0, height_ = 0;

	AVCodecContext *codec_ = nullptr;
	AVFrame *frame_ = nullptr;
	SwsContext *sws_ = nullptr;

	gs_texture_t *texture_ = nullptr; // graphics thread only
	PcmRing pcm_;
};

void registerTrackTypes();

} // namespace tl
