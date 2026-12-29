#include "video-file.hpp"
#include <algorithm>
#include <cmath>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libswscale/swscale.h>
}

namespace tl {

constexpr int64_t SECOND = 1000000000;
constexpr size_t AHEAD = 8; // pictures decoded in advance

static int findVideo(AVFormatContext *f, const AVCodec **codec)
{
	const int s = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, codec, 0);
	return s >= 0 && (f->streams[s]->disposition & AV_DISPOSITION_ATTACHED_PIC) ? -1 : s;
}

bool hasVideo(const std::string &path)
{
	AVFormatContext *f = nullptr;
	if (avformat_open_input(&f, path.c_str(), nullptr, nullptr) < 0)
		return false;
	const AVCodec *codec = nullptr;
	const bool yes = avformat_find_stream_info(f, nullptr) >= 0 && findVideo(f, &codec) >= 0 && codec;
	avformat_close_input(&f);
	return yes;
}

bool VideoReader::openFootage()
{
	const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
	if (!codec || footage_->packets.empty())
		return false;
	codec_ = avcodec_alloc_context3(codec);
	const auto &extra = footage_->extra;
	codec_->extradata = (uint8_t *)av_mallocz(extra.size() + AV_INPUT_BUFFER_PADDING_SIZE);
	std::copy(extra.begin(), extra.end(), codec_->extradata);
	codec_->extradata_size = (int)extra.size();
	codec_->thread_count = 4;
	length_ = footage_->length;
	return avcodec_open2(codec_, codec, nullptr) >= 0;
}

VideoReader::VideoReader(const Media &media, int width, int height)
	: footage_(media.footage), maxWidth_(width), maxHeight_(height)
{
	if (footage_) {
		packet_ = av_packet_alloc();
		frame_ = av_frame_alloc();
		shown_ = av_frame_alloc();
		ok_ = openFootage();
		return;
	}
	if (avformat_open_input(&format_, media.path.c_str(), nullptr, nullptr) < 0 ||
	    avformat_find_stream_info(format_, nullptr) < 0)
		return;
	const AVCodec *codec = nullptr;
	stream_ = findVideo(format_, &codec);
	if (stream_ < 0 || !codec)
		return;
	const AVStream *s = format_->streams[stream_];
	codec_ = avcodec_alloc_context3(codec);
	avcodec_parameters_to_context(codec_, s->codecpar);
	codec_->pkt_timebase = s->time_base;
	codec_->thread_count = 4;
	if (avcodec_open2(codec_, codec, nullptr) < 0)
		return;
	for (int i = 0; i < s->codecpar->nb_coded_side_data; i++) {
		const AVPacketSideData &d = s->codecpar->coded_side_data[i];
		if (d.type == AV_PKT_DATA_DISPLAYMATRIX && d.size >= 36) {
			const double left = av_display_rotation_get((const int32_t *)d.data);
			if (!std::isnan(left))
				turn_ = ((int)std::lround(-left / 90) % 4 + 4) % 4;
		}
	}
	if (format_->duration > 0)
		length_ = format_->duration * (SECOND / AV_TIME_BASE);
	packet_ = av_packet_alloc();
	frame_ = av_frame_alloc();
	shown_ = av_frame_alloc();
	ok_ = true;
}

VideoReader::~VideoReader()
{
	sws_freeContext(sws_);
	av_packet_free(&packet_);
	av_frame_free(&frame_);
	av_frame_free(&shown_);
	avcodec_free_context(&codec_);
	avformat_close_input(&format_);
}

static int64_t startOf(const AVStream *s)
{
	return s->start_time != AV_NOPTS_VALUE ? s->start_time : 0;
}

void VideoReader::seek(int64_t t)
{
	if (footage_) {
		const auto &all = footage_->packets;
		nextPacket_ = 0;
		for (size_t i = 0; i < all.size() && all[i].ts - footage_->from <= t; i++)
			if (all[i].key)
				nextPacket_ = i;
		avcodec_flush_buffers(codec_);
		shownTs_ = INT64_MIN;
		waiting_ = false;
		return;
	}
	const AVStream *s = format_->streams[stream_];
	av_seek_frame(format_, stream_, startOf(s) + av_rescale_q(t, {1, (int)SECOND}, s->time_base), AVSEEK_FLAG_BACKWARD);
	avcodec_flush_buffers(codec_);
	shownTs_ = INT64_MIN;
	waiting_ = false;
}

// Hands the decoder the next picture; false = there was no memory for it.
bool VideoReader::sendFootage()
{
	if (nextPacket_ >= footage_->packets.size()) {
		avcodec_send_packet(codec_, nullptr);
		return true;
	}
	const Packet &p = footage_->packets[nextPacket_++];
	if (av_new_packet(packet_, (int)p.data->size()) < 0)
		return false;
	std::copy(p.data->begin(), p.data->end(), packet_->data);
	packet_->pts = packet_->dts = p.ts - footage_->from;
	if (p.key)
		packet_->flags |= AV_PKT_FLAG_KEY;
	avcodec_send_packet(codec_, packet_);
	av_packet_unref(packet_);
	return true;
}

bool VideoReader::decode()
{
	for (;;) {
		const int got = avcodec_receive_frame(codec_, frame_);
		if (got == 0 && footage_) {
			ts_ = frame_->pts;
			return true;
		}
		if (got == 0) {
			const AVStream *s = format_->streams[stream_];
			const int64_t pts = frame_->best_effort_timestamp;
			if (pts != AV_NOPTS_VALUE)
				ts_ = av_rescale_q(pts - startOf(s), s->time_base, {1, (int)SECOND});
			return true;
		}
		if (got != AVERROR(EAGAIN))
			return false;
		if (footage_) {
			if (!sendFootage())
				return false;
			continue;
		}
		int r;
		while ((r = av_read_frame(format_, packet_)) >= 0 && packet_->stream_index != stream_)
			av_packet_unref(packet_);
		avcodec_send_packet(codec_, r >= 0 ? packet_ : nullptr);
		av_packet_unref(packet_);
	}
}

void VideoReader::convert(FilePicture &out)
{
	const AVRational sar = shown_->sample_aspect_ratio.num > 0 ? shown_->sample_aspect_ratio : AVRational{1, 1};
	const double w = (double)shown_->width * sar.num / sar.den, h = shown_->height;
	const bool side = turn_ & 1;
	const double fit = std::min({(side ? maxHeight_ : maxWidth_) / w, (side ? maxWidth_ : maxHeight_) / h, 1.0});
	const int cx = std::max(2, (int)std::lround(w * fit)), cy = std::max(2, (int)std::lround(h * fit));
	sws_ = sws_getCachedContext(sws_, shown_->width, shown_->height, (AVPixelFormat)shown_->format, cx, cy,
				    AV_PIX_FMT_BGR0, SWS_BILINEAR, nullptr, nullptr, nullptr);
	if (!sws_)
		return;
	const bool hd = shown_->colorspace == AVCOL_SPC_BT709 ||
			(shown_->colorspace == AVCOL_SPC_UNSPECIFIED && shown_->height >= 720);
	sws_setColorspaceDetails(sws_, sws_getCoefficients(hd ? SWS_CS_ITU709 : SWS_CS_ITU601),
				 shown_->color_range == AVCOL_RANGE_JPEG, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16,
				 1 << 16);
	std::vector<uint8_t> straight;
	std::vector<uint8_t> &to = turn_ ? straight : out.bgrx;
	to.resize(size_t(cx) * cy * 4);
	uint8_t *dst[4] = {to.data()};
	int stride[4] = {cx * 4};
	sws_scale(sws_, shown_->data, shown_->linesize, 0, shown_->height, dst, stride);
	out.width = side ? cy : cx;
	out.height = side ? cx : cy;
	if (!turn_)
		return;
	out.bgrx.resize(to.size());
	const auto *in = (const uint32_t *)straight.data();
	auto *px = (uint32_t *)out.bgrx.data();
	for (int y = 0; y < out.height; y++)
		for (int x = 0; x < out.width; x++)
			*px++ = turn_ == 1   ? in[size_t(cy - 1 - x) * cx + y]
				: turn_ == 2 ? in[size_t(cy - 1 - y) * cx + cx - 1 - x]
					     : in[size_t(x) * cx + cx - 1 - y];
}

bool VideoReader::next(FilePicture &out)
{
	if (!ok_ || (!waiting_ && !decode()))
		return false;
	waiting_ = false; // at() can have decoded one more than it showed
	av_frame_unref(shown_);
	av_frame_move_ref(shown_, frame_);
	out.ts = shownTs_ = ts_;
	convert(out);
	return true;
}

bool VideoReader::at(int64_t t, FilePicture &out)
{
	if (!ok_)
		return false;
	if (shownTs_ == INT64_MIN || t < shownTs_ || t > shownTs_ + 2 * SECOND)
		seek(std::max<int64_t>(t, 0));
	while (waiting_ ? ts_ <= t || shownTs_ == INT64_MIN : true) {
		if (waiting_) {
			av_frame_unref(shown_);
			av_frame_move_ref(shown_, frame_);
			shownTs_ = ts_;
			waiting_ = false;
			continue;
		}
		if (!decode())
			break;
		waiting_ = true;
	}
	if (shownTs_ == INT64_MIN)
		return false;
	out.ts = shownTs_;
	convert(out);
	return true;
}

// ---------------------------------------------------------------------------

VideoPlayer::VideoPlayer(Media media, int64_t start)
	: thread_([this, media = std::move(media), start] { run(media, start); })
{
}

VideoPlayer::~VideoPlayer()
{
	quit();
	thread_.join();
}

void VideoPlayer::quit()
{
	{
		std::lock_guard<std::mutex> l(mutex_);
		quit_ = true;
	}
	wake_.notify_all();
}

void VideoPlayer::run(const Media &media, int64_t start)
{
	{
		VideoReader file(media, 1920, 1080);
		bool first = true;
		FilePicture p;
		std::unique_lock<std::mutex> l(mutex_);
		while (!quit_) {
			// Too late to be shown: decode past it without queueing.
			while (ready_.size() > 1 && ready_[1].ts <= now_) {
				spare_.push_back(std::move(ready_.front().bgrx));
				ready_.pop_front();
			}
			if (ready_.size() >= AHEAD) {
				wake_.wait(l);
				continue;
			}
			if (!spare_.empty()) {
				p.bgrx = std::move(spare_.back());
				spare_.pop_back();
			}
			l.unlock();
			const bool got = first ? file.at(start, p) : file.next(p);
			first = false;
			l.lock();
			if (!got)
				break; // the last picture stays up
			ready_.push_back(std::move(p));
		}
	}
	finished_ = true;
}

bool VideoPlayer::advance(int64_t t, FilePicture &out)
{
	bool fresh = false;
	{
		std::lock_guard<std::mutex> l(mutex_);
		now_ = t;
		while (!ready_.empty() && ready_.front().ts <= t) {
			if (!out.bgrx.empty() && spare_.size() < 4)
				spare_.push_back(std::move(out.bgrx));
			out = std::move(ready_.front());
			ready_.pop_front();
			fresh = true;
		}
	}
	wake_.notify_all();
	return fresh;
}

} // namespace tl
