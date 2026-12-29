// Keeps the last half minute of what viewers get, ready to be saved as a file.
#pragma once
#include <deque>
#include <memory>
#include <mutex>
#include <obs-module.h>
#include <string>
#include <vector>

namespace tl {

class ClipSaver {
public:
	// `videoEncoder`: OBS's id of the H.264 encoder to use.
	bool start(const std::string &videoEncoder, int bitrateKbps);
	void stop();
	// Writes what went out in the last `length` ns to `path` (.mp4). It starts
	// on the keyframe before, so it can be up to a second longer. Returns how
	// long it is, 0 if that failed.
	int64_t save(const std::string &path, int64_t length) const;
	size_t bytes() const;
	void onPacket(const encoder_packet *p); // from OBS
	~ClipSaver() { stop(); }

private:
	struct Packet {
		std::shared_ptr<std::vector<uint8_t>> data;
		int64_t pts, dts; // ns
		bool video, key;
	};
	mutable std::mutex mutex_;
	std::deque<Packet> packets_;
	size_t bytes_ = 0;
	obs_encoder_t *video_ = nullptr, *audio_ = nullptr;
	obs_output_t *output_ = nullptr;
};

void registerClipOutput();

} // namespace tl
