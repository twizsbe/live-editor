// Pictures from a video file on disk, or from a camera's footage in memory.
#pragma once
#include "footage.hpp"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AVFormatContext;
struct AVCodecContext;
struct AVPacket;
struct AVFrame;
struct SwsContext;

namespace tl {

struct FilePicture {
	int64_t ts = 0; // from the start of the file
	int width = 0, height = 0;
	std::vector<uint8_t> bgrx;
};

// Reads forwards; jumping elsewhere starts again from the nearest keyframe.
class VideoReader {
public:
	// Pictures are made to fit in width x height.
	VideoReader(const Media &media, int width, int height);
	~VideoReader();
	VideoReader(const VideoReader &) = delete;
	VideoReader &operator=(const VideoReader &) = delete;
	bool ok() const { return ok_; }
	int64_t length() const { return length_; }
	// The next picture; false at the end.
	bool next(FilePicture &out);
	// The picture shown at `t`.
	bool at(int64_t t, FilePicture &out);

private:
	bool decode(); // fills frame_
	bool openFootage();
	bool sendFootage();
	void convert(FilePicture &out);
	void seek(int64_t t);

	const FootagePtr footage_;
	size_t nextPacket_ = 0;
	AVFormatContext *format_ = nullptr;
	AVCodecContext *codec_ = nullptr;
	SwsContext *sws_ = nullptr;
	AVPacket *packet_ = nullptr;
	AVFrame *frame_ = nullptr, *shown_ = nullptr; // `shown_`: last one at() passed
	int stream_ = -1, turn_ = 0; // quarter turns clockwise, as phones record them
	int maxWidth_, maxHeight_;
	int64_t length_ = 0, ts_ = 0, shownTs_ = INT64_MIN;
	bool waiting_ = false; // frame_ comes after what at() last asked for
	bool ok_ = false;
};

// True if the file has moving pictures (cover art doesn't count).
bool hasVideo(const std::string &path);

// Plays a file for the stream, decoding ahead on its own thread.
class VideoPlayer {
public:
	// `start`: where in it the first picture is needed.
	explicit VideoPlayer(Media media, int64_t start = 0);
	~VideoPlayer();
	VideoPlayer(const VideoPlayer &) = delete;
	VideoPlayer &operator=(const VideoPlayer &) = delete;
	// Moves to `t`; true if `out` got a new picture.
	bool advance(int64_t t, FilePicture &out);
	void quit(); // returns at once; finished() turns true soon after
	bool finished() const { return finished_; }

private:
	void run(const Media &media, int64_t start);
	std::mutex mutex_;
	std::condition_variable wake_;
	std::deque<FilePicture> ready_;
	std::vector<std::vector<uint8_t>> spare_;
	int64_t now_ = 0;
	bool quit_ = false;
	std::atomic<bool> finished_{false};
	std::thread thread_;
};

} // namespace tl
