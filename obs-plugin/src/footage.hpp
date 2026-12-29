// A stretch of what one camera recorded, taken out of memory so it can go out
// at another moment.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tl {

// One compressed picture.
struct Packet {
	std::shared_ptr<const std::vector<uint8_t>> data;
	int64_t ts;
	bool key;
};

// How long what has gone out can still be looked at and used again.
constexpr int64_t REWIND = 60ll * 1000000000;

struct Footage {
	int track;
	bool moved = false;          // taken off the timeline, not a copy
	int64_t from, length;        // capture time, ns
	std::vector<Packet> packets; // from the keyframe before `from`
	std::vector<uint8_t> extra;  // for the decoder
	std::vector<float> sound[2]; // as the edit sounded then
};
using FootagePtr = std::shared_ptr<const Footage>;

// What a clip plays: a file or, if there is any, footage.
struct Media {
	Media(std::string p, FootagePtr f = nullptr) : path(std::move(p)), footage(std::move(f)) {}
	Media(const char *p) : path(p) {}
	std::string path;
	FootagePtr footage;
};

} // namespace tl
