#include "clip-saver.hpp"
#include "edl.hpp"
#include <cstring>
#include <util/platform.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace tl {

constexpr int64_t KEEP = 33 * SEC;

struct ClipOutput {
	obs_output_t *output;
	ClipSaver *saver;
};

void registerClipOutput()
{
	static obs_output_info i = {};
	i.id = "timeline_clip_output";
	i.flags = OBS_OUTPUT_AV | OBS_OUTPUT_ENCODED;
	i.encoded_video_codecs = "h264";
	i.encoded_audio_codecs = "aac";
	i.get_name = [](void *) { return "Timeline clips"; };
	i.create = [](obs_data_t *, obs_output_t *o) -> void * { return new ClipOutput{o, nullptr}; };
	i.destroy = [](void *d) { delete static_cast<ClipOutput *>(d); };
	i.start = [](void *d) {
		auto *o = static_cast<ClipOutput *>(d)->output;
		return obs_output_can_begin_data_capture(o, 0) && obs_output_initialize_encoders(o, 0) &&
		       obs_output_begin_data_capture(o, 0);
	};
	i.stop = [](void *d, uint64_t) { obs_output_end_data_capture(static_cast<ClipOutput *>(d)->output); };
	i.encoded_packet = [](void *d, encoder_packet *p) {
		auto *o = static_cast<ClipOutput *>(d);
		if (p && o->saver)
			o->saver->onPacket(p);
	};
	obs_register_output(&i);
}

bool ClipSaver::start(const std::string &videoEncoder, int bitrateKbps)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "rate_control", "CBR");
	obs_data_set_int(s, "bitrate", bitrateKbps);
	obs_data_set_int(s, "keyint_sec", 1);
	obs_data_set_int(s, "bf", 0);
	obs_data_set_string(s, "preset", videoEncoder == "obs_x264" ? "superfast" : "p4");
	video_ = obs_video_encoder_create(videoEncoder.c_str(), "timeline clips", s, nullptr);
	obs_data_release(s);
	s = obs_data_create();
	obs_data_set_int(s, "bitrate", 192);
	audio_ = obs_audio_encoder_create("ffmpeg_aac", "timeline clips sound", s, 0, nullptr);
	obs_data_release(s);
	output_ = obs_output_create("timeline_clip_output", "timeline clips", nullptr, nullptr);
	if (video_ && audio_ && output_) {
		obs_encoder_set_video(video_, obs_get_video());
		obs_encoder_set_audio(audio_, obs_get_audio());
		static_cast<ClipOutput *>(obs_obj_get_data(output_))->saver = this;
		obs_output_set_video_encoder(output_, video_);
		obs_output_set_audio_encoder(output_, audio_, 0);
		if (obs_output_start(output_))
			return true;
	}
	blog(LOG_WARNING, "[timeline] clips can't be saved: %s",
	     output_ && obs_output_get_last_error(output_) ? obs_output_get_last_error(output_) : "no encoder");
	stop();
	return false;
}

void ClipSaver::stop()
{
	if (output_) {
		obs_output_force_stop(output_);
		for (int i = 0; i < 500 && obs_output_active(output_); i++)
			os_sleep_ms(2);
	}
	obs_output_release(output_);
	obs_encoder_release(video_);
	obs_encoder_release(audio_);
	output_ = nullptr;
	video_ = audio_ = nullptr;
	std::lock_guard<std::mutex> l(mutex_);
	packets_.clear();
	bytes_ = 0;
}

void ClipSaver::onPacket(const encoder_packet *p)
{
	auto ns = [&](int64_t t) { return av_rescale(t, SEC * p->timebase_num, p->timebase_den); };
	Packet k{std::make_shared<std::vector<uint8_t>>(p->data, p->data + p->size), ns(p->pts), ns(p->dts),
		 p->type == OBS_ENCODER_VIDEO, p->keyframe};
	std::lock_guard<std::mutex> l(mutex_);
	bytes_ += k.data->size();
	packets_.push_back(std::move(k));
	while (packets_.front().dts < packets_.back().dts - KEEP) {
		bytes_ -= packets_.front().data->size();
		packets_.pop_front();
	}
}

size_t ClipSaver::bytes() const
{
	std::lock_guard<std::mutex> l(mutex_);
	return bytes_;
}

static bool addStream(AVFormatContext *f, obs_encoder_t *e, bool video)
{
	AVStream *s = avformat_new_stream(f, nullptr);
	AVCodecParameters *c = s->codecpar;
	if (video) {
		c->codec_type = AVMEDIA_TYPE_VIDEO;
		c->codec_id = AV_CODEC_ID_H264;
		c->width = (int)obs_encoder_get_width(e);
		c->height = (int)obs_encoder_get_height(e);
		c->format = AV_PIX_FMT_YUV420P;
		obs_video_info ovi;
		if (obs_get_video_info(&ovi)) {
			s->avg_frame_rate = {(int)ovi.fps_num, (int)ovi.fps_den};
			c->color_range = ovi.range == VIDEO_RANGE_FULL ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
			const bool sd = ovi.colorspace == VIDEO_CS_601;
			c->color_space = sd ? AVCOL_SPC_SMPTE170M : AVCOL_SPC_BT709;
			c->color_primaries = sd ? AVCOL_PRI_SMPTE170M : AVCOL_PRI_BT709;
			c->color_trc = sd ? AVCOL_TRC_SMPTE170M : AVCOL_TRC_BT709;
		}
		s->time_base = {1, 90000};
	} else {
		c->codec_type = AVMEDIA_TYPE_AUDIO;
		c->codec_id = AV_CODEC_ID_AAC;
		c->sample_rate = (int)obs_encoder_get_sample_rate(e);
		c->frame_size = 1024;
		av_channel_layout_default(&c->ch_layout, (int)audio_output_get_channels(obs_get_audio()));
		s->time_base = {1, c->sample_rate};
	}
	uint8_t *extra;
	size_t size;
	if (!obs_encoder_get_extra_data(e, &extra, &size) || !size)
		return false;
	c->extradata = (uint8_t *)av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
	memcpy(c->extradata, extra, size);
	c->extradata_size = (int)size;
	return true;
}

int64_t ClipSaver::save(const std::string &path, int64_t length) const
{
	std::vector<Packet> take;
	int64_t first = 0, last = 0;
	{
		std::lock_guard<std::mutex> l(mutex_);
		if (!output_ || packets_.empty())
			return 0;
		last = packets_.back().dts;
		size_t from = packets_.size();
		for (size_t i = 0; i < packets_.size(); i++)
			if (packets_[i].video && packets_[i].key && (from == packets_.size() || packets_[i].pts <= last - length))
				from = i;
		if (from == packets_.size())
			return 0;
		first = packets_[from].dts;
		// Sound for the first picture can sit just before it.
		for (auto &p : packets_)
			if (p.dts >= first)
				take.push_back(p);
	}
	AVFormatContext *f = nullptr;
	if (avformat_alloc_output_context2(&f, nullptr, "mp4", path.c_str()) < 0)
		return 0;
	bool ok = addStream(f, video_, true) && addStream(f, audio_, false) &&
		  avio_open(&f->pb, path.c_str(), AVIO_FLAG_WRITE) >= 0;
	const bool opened = ok;
	ok = ok && avformat_write_header(f, nullptr) >= 0;
	const bool begun = ok;
	AVPacket *a = av_packet_alloc();
	for (auto &p : take) {
		if (!ok)
			break;
		if (av_new_packet(a, (int)p.data->size()) < 0)
			break;
		memcpy(a->data, p.data->data(), p.data->size());
		AVStream *s = f->streams[p.video ? 0 : 1];
		a->stream_index = s->index;
		a->pts = av_rescale_q(p.pts - first, {1, (int)SEC}, s->time_base);
		a->dts = av_rescale_q(p.dts - first, {1, (int)SEC}, s->time_base);
		if (p.key || !p.video)
			a->flags |= AV_PKT_FLAG_KEY;
		ok = av_interleaved_write_frame(f, a) >= 0;
		av_packet_unref(a);
	}
	av_packet_free(&a);
	ok = begun && av_write_trailer(f) >= 0 && ok;
	if (opened)
		avio_closep(&f->pb);
	avformat_free_context(f);
	if (!ok) {
		blog(LOG_WARNING, "[timeline] could not write the clip %s", path.c_str());
		if (opened)
			os_unlink(path.c_str());
		return 0;
	}
	return last - first;
}

} // namespace tl
