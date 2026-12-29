// Plays one sound file, looped or once, as 48 kHz-style float audio. It knows nothing
// about cuts, which is why a cut can never make it skip.
#pragma once
#include "footage.hpp"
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
	Music(const Media &media, uint32_t rate, bool loop);
	~Music();
	Music(const Music &) = delete;
	Music &operator=(const Music &) = delete;
	bool ok() const { return ok_; }
	// Nothing left to play.
	bool finished() const { return footage_ ? readPos_ >= footage_->sound[0].size() : !ok_ && ready_[0].size() == readPos_; }
	int64_t length() const { return length_; } // ns, as the file states it
	// Start this far into the file. Before the first mixInto only.
	void skipTo(int64_t ns);
	// Adds the next `frames` samples to both channels of `out`, going evenly
	// from volume `from` to volume `to`.
	void mixInto(float *const *out, size_t frames, float from, float to);

private:
	bool decodeMore();

	const FootagePtr footage_; // its sound is ready to play
	AVFormatContext *format_ = nullptr;
	AVCodecContext *codec_ = nullptr;
	SwrContext *swr_ = nullptr;
	AVPacket *packet_ = nullptr;
	AVFrame *frame_ = nullptr;
	int stream_ = -1;
	uint32_t rate_;
	bool loop_;
	int64_t length_ = 0;
	bool ok_ = false;
	bool gotAudio_ = false; // since the last rewind
	std::vector<float> ready_[2];
	size_t readPos_ = 0;
	int64_t skipTo_ = 0; // drop decoded sound before this
};

} // namespace tl
