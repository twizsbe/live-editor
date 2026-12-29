#include "music.hpp"
#include <algorithm>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
}

namespace tl {

Music::Music(const Media &media, uint32_t rate, bool loop) : footage_(media.footage), rate_(rate), loop_(loop)
{
	if (footage_) {
		length_ = footage_->length;
		ok_ = true;
		return;
	}
	if (avformat_open_input(&format_, media.path.c_str(), nullptr, nullptr) < 0)
		return;
	if (avformat_find_stream_info(format_, nullptr) < 0)
		return;
	const AVCodec *codec = nullptr;
	stream_ = av_find_best_stream(format_, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
	if (stream_ < 0 || !codec)
		return;
	codec_ = avcodec_alloc_context3(codec);
	avcodec_parameters_to_context(codec_, format_->streams[stream_]->codecpar);
	codec_->pkt_timebase = format_->streams[stream_]->time_base;
	if (avcodec_open2(codec_, codec, nullptr) < 0)
		return;
	AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
	if (swr_alloc_set_opts2(&swr_, &stereo, AV_SAMPLE_FMT_FLTP, (int)rate_, &codec_->ch_layout,
				codec_->sample_fmt, codec_->sample_rate, 0, nullptr) < 0 ||
	    swr_init(swr_) < 0)
		return;
	if (format_->duration > 0)
		length_ = format_->duration * (1000000000 / AV_TIME_BASE);
	packet_ = av_packet_alloc();
	frame_ = av_frame_alloc();
	ok_ = true;
}

Music::~Music()
{
	av_packet_free(&packet_);
	av_frame_free(&frame_);
	swr_free(&swr_);
	avcodec_free_context(&codec_);
	avformat_close_input(&format_);
}

void Music::skipTo(int64_t ns)
{
	if (!ok_ || ns <= 0)
		return;
	if (footage_) {
		readPos_ = std::min<size_t>(footage_->sound[0].size(), size_t(ns * rate_ / 1000000000));
		return;
	}
	const AVStream *s = format_->streams[stream_];
	const int64_t first = s->start_time != AV_NOPTS_VALUE ? s->start_time : 0;
	skipTo_ = ns;
	av_seek_frame(format_, stream_, first + av_rescale_q(ns, {1, 1000000000}, s->time_base), AVSEEK_FLAG_BACKWARD);
}

bool Music::decodeMore()
{
	for (;;) {
		const int got = avcodec_receive_frame(codec_, frame_);
		if (got == 0) {
			const int cap = swr_get_out_samples(swr_, frame_->nb_samples);
			const size_t have = ready_[0].size();
			for (auto &r : ready_)
				r.resize(have + cap);
			uint8_t *out[2] = {(uint8_t *)(ready_[0].data() + have), (uint8_t *)(ready_[1].data() + have)};
			int n = swr_convert(swr_, out, cap, (const uint8_t **)frame_->extended_data,
						  frame_->nb_samples);
			if (skipTo_ > 0 && n > 0) {
				const AVStream *s = format_->streams[stream_];
				const int64_t first = s->start_time != AV_NOPTS_VALUE ? s->start_time : 0;
				const int64_t pts = frame_->best_effort_timestamp;
				const int64_t at = pts == AV_NOPTS_VALUE ? skipTo_
									 : av_rescale_q(pts - first, s->time_base, {1, 1000000000});
				const int early = (int)std::clamp<int64_t>(av_rescale(skipTo_ - at, rate_, 1000000000), 0, n);
				for (auto &r : ready_)
					r.erase(r.begin() + (long)have, r.begin() + (long)have + early);
				n -= early;
				if (n > 0)
					skipTo_ = 0;
			}
			for (auto &r : ready_)
				r.resize(have + std::max(n, 0));
			av_frame_unref(frame_);
			gotAudio_ = gotAudio_ || n > 0;
			if (n > 0)
				return true;
			continue;
		}
		if (got == AVERROR_EOF) {
			// End of the song: back to the start. A file with no
			// playable audio would loop for ever, so give up on it.
			if (!loop_ || !gotAudio_ || av_seek_frame(format_, stream_, 0, AVSEEK_FLAG_BACKWARD) < 0)
				return false;
			gotAudio_ = false;
			avcodec_flush_buffers(codec_);
		}
		int r;
		while ((r = av_read_frame(format_, packet_)) >= 0 && packet_->stream_index != stream_)
			av_packet_unref(packet_);
		if (r >= 0) {
			avcodec_send_packet(codec_, packet_);
			av_packet_unref(packet_);
		} else {
			avcodec_send_packet(codec_, nullptr); // drain
		}
	}
}

void Music::mixInto(float *const *out, size_t frames, float from, float to)
{
	const auto &sound = footage_ ? footage_->sound : ready_;
	while (!footage_ && ok_ && ready_[0].size() - readPos_ < frames)
		ok_ = decodeMore();
	const size_t n = std::min(frames, sound[0].size() - readPos_);
	for (int ch = 0; ch < 2; ch++)
		for (size_t i = 0; i < n; i++)
			out[ch][i] += sound[ch][readPos_ + i] * (from + (to - from) * float(i) / float(frames));
	readPos_ += n;
	if (!footage_ && readPos_ > rate_) {
		for (auto &r : ready_)
			r.erase(r.begin(), r.begin() + (long)readPos_);
		readPos_ = 0;
	}
}

} // namespace tl
