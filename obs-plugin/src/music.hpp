// Plays one music file in a loop, as 48 kHz-style float audio. It knows nothing
// about cuts, which is why a cut can never make it skip.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct AVFormatContext;
struct AVCodecContext;
struct SwrContext;
struct AVPacket;
struct AVFrame;

namespace tl {

class Music {
public:
	Music(std::string path, uint32_t rate);
	~Music();
	Music(const Music &) = delete;
	Music &operator=(const Music &) = delete;
	bool ok() const { return ok_; }
	// Adds the next `frames` samples to both channels of `out`.
	void mixInto(float *const *out, size_t frames, float volume);

private:
	bool decodeMore();

	AVFormatContext *format_ = nullptr;
	AVCodecContext *codec_ = nullptr;
	SwrContext *swr_ = nullptr;
	AVPacket *packet_ = nullptr;
	AVFrame *frame_ = nullptr;
	int stream_ = -1;
	uint32_t rate_;
	bool ok_ = false;
	bool gotAudio_ = false; // since the last rewind
	std::vector<float> ready_[2];
	size_t readPos_ = 0;
};

} // namespace tl
