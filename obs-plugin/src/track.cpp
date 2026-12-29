#include "track.hpp"
#include "edl.hpp"
#include <util/platform.h>
#include <util/threading.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

namespace tl {

// Decode this far ahead of playback, so a slow frame never shows.
constexpr int64_t DECODE_AHEAD = 200 * MS;
constexpr size_t MAX_PICTURES = 16;

// ---------------------------------------------------------------------------
// "Tap": a private source wrapped around the scene. OBS renders it into its
// own video feed, and it copies the scene's sound on the way past.

struct Tap {
	obs_source_t *self = nullptr;
	obs_source_t *scene = nullptr;
	Track *track = nullptr;
};

static bool tapAudio(void *data, uint64_t *tsOut, obs_source_audio_mix *, uint32_t, size_t channels, size_t)
{
	auto *tap = static_cast<Tap *>(data);
	if (!tap->scene || !tap->track || obs_source_audio_pending(tap->scene))
		return false;
	const uint64_t ts = obs_source_get_audio_timestamp(tap->scene);
	if (!ts)
		return false;
	obs_source_audio_mix mix;
	obs_source_get_audio_mix(tap->scene, &mix);
	const float *planes[2] = {mix.output[0].data[0], channels > 1 ? mix.output[0].data[1] : mix.output[0].data[0]};
	tap->track->onAudio((int64_t)ts, planes, AUDIO_OUTPUT_FRAMES);
	*tsOut = ts;
	return true;
}

static obs_source_info makeTapInfo()
{
	obs_source_info i = {};
	i.id = "timeline_tap";
	i.type = OBS_SOURCE_TYPE_INPUT;
	i.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_COMPOSITE | OBS_SOURCE_CAP_DISABLED;
	i.get_name = [](void *) { return "Timeline recorder"; };
	i.create = [](obs_data_t *, obs_source_t *s) -> void * {
		auto *t = new Tap;
		t->self = s;
		return t;
	};
	i.destroy = [](void *d) { delete static_cast<Tap *>(d); };
	i.get_width = [](void *d) { return obs_source_get_width(static_cast<Tap *>(d)->scene); };
	i.get_height = [](void *d) { return obs_source_get_height(static_cast<Tap *>(d)->scene); };
	i.video_render = [](void *d, gs_effect_t *) { obs_source_video_render(static_cast<Tap *>(d)->scene); };
	i.audio_render = tapAudio;
	i.enum_active_sources = [](void *d, obs_source_enum_proc_t cb, void *param) {
		auto *t = static_cast<Tap *>(d);
		if (t->scene)
			cb(t->self, t->scene, param);
	};
	return i;
}

// ---------------------------------------------------------------------------
// "Delayed scene": shows the track as it was `delay` ago.

struct Delayed {
	Track *track = nullptr;
};

static obs_source_info makeDelayedInfo()
{
	obs_source_info i = {};
	i.id = "timeline_delayed";
	i.type = OBS_SOURCE_TYPE_INPUT;
	i.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB | OBS_SOURCE_CAP_DISABLED;
	i.get_name = [](void *) { return "Timeline delayed scene"; };
	i.create = [](obs_data_t *, obs_source_t *) -> void * { return new Delayed; };
	i.destroy = [](void *d) { delete static_cast<Delayed *>(d); };
	i.get_width = [](void *) -> uint32_t {
		obs_video_info ovi;
		return obs_get_video_info(&ovi) ? ovi.base_width : 0;
	};
	i.get_height = [](void *) -> uint32_t {
		obs_video_info ovi;
		return obs_get_video_info(&ovi) ? ovi.base_height : 0;
	};
	// Ticks run for off-air tracks too, so every track stays ready to cut to.
	i.video_tick = [](void *d, float) {
		if (auto *t = static_cast<Delayed *>(d)->track)
			t->advance();
	};
	i.video_render = [](void *d, gs_effect_t *) {
		if (auto *t = static_cast<Delayed *>(d)->track)
			t->renderDelayed();
	};
	return i;
}

// ---------------------------------------------------------------------------
// "Track output": where OBS hands over the compressed video.

struct TrackOutput {
	obs_output_t *output = nullptr;
	Track *track = nullptr;
};

static obs_output_info makeOutputInfo()
{
	obs_output_info i = {};
	i.id = "timeline_track_output";
	i.flags = OBS_OUTPUT_VIDEO | OBS_OUTPUT_ENCODED;
	i.encoded_video_codecs = "h264";
	i.get_name = [](void *) { return "Timeline track"; };
	i.create = [](obs_data_t *, obs_output_t *o) -> void * {
		auto *t = new TrackOutput;
		t->output = o;
		return t;
	};
	i.destroy = [](void *d) { delete static_cast<TrackOutput *>(d); };
	i.start = [](void *d) {
		auto *o = static_cast<TrackOutput *>(d)->output;
		return obs_output_can_begin_data_capture(o, 0) && obs_output_initialize_encoders(o, 0) &&
		       obs_output_begin_data_capture(o, 0);
	};
	i.stop = [](void *d, uint64_t) { obs_output_end_data_capture(static_cast<TrackOutput *>(d)->output); };
	i.encoded_packet = [](void *d, encoder_packet *p) {
		auto *o = static_cast<TrackOutput *>(d);
		if (p && o->track)
			o->track->onPacket(p);
	};
	return i;
}

void registerTrackTypes()
{
	static obs_source_info tap = makeTapInfo();
	static obs_source_info delayed = makeDelayedInfo();
	static obs_output_info output = makeOutputInfo();
	obs_register_source(&tap);
	obs_register_source(&delayed);
	obs_register_output(&output);
}

// ---------------------------------------------------------------------------

static bool encoderExists(const char *id)
{
	const char *e;
	for (size_t i = 0; obs_enum_encoder_types(i, &e); i++)
		if (strcmp(e, id) == 0)
			return true;
	return false;
}

static obs_encoder_t *makeEncoder(const std::string &id, const std::string &name, int kbps)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "rate_control", "CBR");
	obs_data_set_int(s, "bitrate", kbps);
	obs_data_set_int(s, "keyint_sec", 1);
	obs_data_set_int(s, "bf", 0); // no B-frames: frames come back in order
	obs_data_set_bool(s, "lookahead", false);
	if (id == "obs_x264") {
		obs_data_set_string(s, "preset", "superfast");
		obs_data_set_string(s, "x264opts", "bframes=0");
	} else {
		obs_data_set_string(s, "preset", "p4");
		obs_data_set_string(s, "preset2", "p4");
	}
	obs_encoder_t *e = obs_video_encoder_create(id.c_str(), name.c_str(), s, nullptr);
	obs_data_release(s);
	return e;
}

Track::Track(int id, obs_source_t *scene, TrackSettings settings)
	: id_(id),
	  name_(obs_source_get_name(scene)),
	  settings_(std::move(settings)),
	  scene_(obs_source_get_ref(scene)),
	  pcm_(audio_output_get_sample_rate(obs_get_audio()), 2)
{
}

Track::~Track()
{
	stop();
	obs_source_release(scene_);
}

// Recording a scene that shows the timeline would record our own output.
static bool showsTimeline(obs_source_t *scene)
{
	bool found = false;
	obs_source_enum_full_tree(
		scene,
		[](obs_source_t *, obs_source_t *child, void *param) {
			if (strcmp(obs_source_get_unversioned_id(child), "timeline_program") == 0)
				*static_cast<bool *>(param) = true;
		},
		&found);
	return found;
}

bool Track::start(std::string &error)
{
	obs_video_info ovi;
	if (!scene_ || !obs_get_video_info(&ovi)) {
		error = "OBS video is not running";
		return false;
	}
	frameInterval_ = (int64_t)(1000000000ull * ovi.fps_den / ovi.fps_num);

	if (showsTimeline(scene_)) {
		error = "\"" + name_ + "\" shows the timeline itself, so it can't be one of its scenes";
		return false;
	}

	const std::string label = "timeline: " + name_;
	tap_ = obs_source_create_private("timeline_tap", label.c_str(), nullptr);
	auto *tap = static_cast<Tap *>(obs_obj_get_data(tap_));
	if (!obs_source_add_active_child(tap_, scene_)) {
		error = "OBS could not attach to \"" + name_ + "\"";
		obs_source_release(tap_);
		tap_ = nullptr;
		return false;
	}
	tap->scene = scene_;
	tap->track = this;

	delayed_ = obs_source_create_private("timeline_delayed", label.c_str(), nullptr);
	static_cast<Delayed *>(obs_obj_get_data(delayed_))->track = this;

	view_ = obs_view_create();
	obs_view_set_source(view_, 0, tap_);
	obs_source_inc_active(tap_); // keeps cameras, media and sound running off air
	video_t *video = obs_view_add(view_);
	running_ = true;
	if (!video) {
		error = "OBS could not create a video feed for \"" + name_ + "\"";
		stop();
		return false;
	}

	std::vector<std::string> candidates;
	if (!settings_.encoder.empty())
		candidates = {settings_.encoder};
	else
		candidates = {"obs_nvenc_h264_tex", "jim_nvenc", "h264_texture_amf", "obs_qsv11_v2", "obs_x264"};
	for (auto &id : candidates) {
		if (!encoderExists(id.c_str()))
			continue;
		encoder_ = makeEncoder(id, label, settings_.bitrateKbps);
		if (!encoder_)
			continue;
		obs_encoder_set_video(encoder_, video);
		output_ = obs_output_create("timeline_track_output", label.c_str(), nullptr, nullptr);
		static_cast<TrackOutput *>(obs_obj_get_data(output_))->track = this;
		obs_output_set_video_encoder(output_, encoder_);
		if (obs_output_start(output_)) {
			encoderId_ = id;
			break;
		}
		blog(LOG_WARNING, "[timeline] encoder %s did not start for '%s'", id.c_str(), name_.c_str());
		obs_output_release(output_);
		obs_encoder_release(encoder_);
		output_ = nullptr;
		encoder_ = nullptr;
	}
	if (!output_) {
		error = "No video encoder would start for \"" + name_ + "\"";
		stop();
		return false;
	}
	quit_ = false;
	thread_ = std::thread([this] {
		os_set_thread_name("timeline decode");
		decodeLoop();
	});
	blog(LOG_INFO, "[timeline] recording '%s' with %s at %d kbps", name_.c_str(), encoderId_.c_str(),
	     settings_.bitrateKbps);
	return true;
}

void Track::stop()
{
	if (!running_)
		return;
	running_ = false;
	if (output_) {
		obs_output_force_stop(output_);
		for (int i = 0; i < 500 && obs_output_active(output_); i++)
			os_sleep_ms(2);
		obs_output_release(output_);
		output_ = nullptr;
	}
	{
		std::lock_guard<std::mutex> l(mutex_);
		quit_ = true;
	}
	wake_.notify_all();
	if (thread_.joinable())
		thread_.join();
	obs_encoder_release(encoder_);
	encoder_ = nullptr;

	// Detach from the graphics and audio threads before anything is freed.
	obs_view_remove(view_);
	obs_view_set_source(view_, 0, nullptr);
	obs_source_dec_active(tap_);
	obs_view_destroy(view_);
	view_ = nullptr;
	obs_queue_task(OBS_TASK_AUDIO, [](void *) {}, nullptr, true);
	obs_enter_graphics();
	static_cast<Delayed *>(obs_obj_get_data(delayed_))->track = nullptr;
	static_cast<Tap *>(obs_obj_get_data(tap_))->track = nullptr;
	gs_texture_destroy(texture_);
	texture_ = nullptr;
	obs_leave_graphics();
	obs_source_remove_active_child(tap_, scene_);
	obs_source_release(tap_);
	obs_source_release(delayed_);
	tap_ = delayed_ = nullptr;
	closeDecoder();
}

bool Track::covers(int64_t t) const
{
	return t >= firstTs_.load();
}

size_t Track::bufferedBytes() const
{
	size_t n = pcm_.bytes();
	std::lock_guard<std::mutex> l(mutex_);
	return n + packetBytes_;
}

void Track::onAudio(int64_t ts, const float *const *planes, size_t frames)
{
	pcm_.push(ts, planes, frames);
	pcm_.dropBefore((int64_t)os_gettime_ns() - settings_.delay - 2 * SEC);
}

void Track::onPacket(const encoder_packet *p)
{
	Packet pkt;
	pkt.data.assign(p->data, p->data + p->size);
	pkt.key = p->keyframe;
	pkt.ts = p->sys_dts_usec * 1000 + (p->pts - p->dts) * SEC * p->timebase_num / p->timebase_den;
	{
		std::lock_guard<std::mutex> l(mutex_);
		if (packets_.empty() && firstTs_ == INT64_MAX && !pkt.key)
			return; // can't be decoded without a keyframe first
		packetBytes_ += pkt.data.size();
		packets_.push_back(std::move(pkt));
		if (firstTs_ == INT64_MAX)
			firstTs_ = packets_.back().ts;
	}
}

// ---------------------------------------------------------------------------
// Decoding: stays DECODE_AHEAD in front of the playback position.

bool Track::openDecoder()
{
	const AVCodec *c = avcodec_find_decoder(AV_CODEC_ID_H264);
	if (!c)
		return false;
	codec_ = avcodec_alloc_context3(c);
	uint8_t *extra = nullptr;
	size_t size = 0;
	if (obs_encoder_get_extra_data(encoder_, &extra, &size) && size) {
		codec_->extradata = (uint8_t *)av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
		memcpy(codec_->extradata, extra, size);
		codec_->extradata_size = (int)size;
	}
	codec_->thread_count = 2;
	codec_->thread_type = FF_THREAD_SLICE;
	codec_->flags |= AV_CODEC_FLAG_LOW_DELAY;
	frame_ = av_frame_alloc();
	return avcodec_open2(codec_, c, nullptr) == 0;
}

void Track::closeDecoder()
{
	avcodec_free_context(&codec_);
	av_frame_free(&frame_);
	sws_freeContext(sws_);
	sws_ = nullptr;
	std::lock_guard<std::mutex> l(mutex_);
	packets_.clear();
	pictures_.clear();
	due_ = {};
	dueIsNew_ = false;
	spare_.clear();
	packetBytes_ = 0;
	firstTs_ = INT64_MAX;
}

void Track::receiveFrames()
{
	while (avcodec_receive_frame(codec_, frame_) == 0) {
		const int w = frame_->width, h = frame_->height;
		if (!sws_ || w != width_ || h != height_) {
			sws_freeContext(sws_);
			sws_ = sws_getContext(w, h, (AVPixelFormat)frame_->format, w, h, AV_PIX_FMT_BGR0, SWS_BILINEAR,
					      nullptr, nullptr, nullptr);
			obs_video_info ovi;
			obs_get_video_info(&ovi);
			const int *cs = sws_getCoefficients(ovi.colorspace == VIDEO_CS_601 ? SWS_CS_ITU601
											   : SWS_CS_ITU709);
			sws_setColorspaceDetails(sws_, cs, ovi.range == VIDEO_RANGE_FULL,
						 sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
			width_ = w;
			height_ = h;
		}
		Picture pic;
		pic.ts = frame_->pts;
		pic.width = w;
		pic.height = h;
		{
			std::lock_guard<std::mutex> l(mutex_);
			if (!spare_.empty()) {
				pic.bgrx = std::move(spare_.back());
				spare_.pop_back();
			}
		}
		pic.bgrx.resize(size_t(w) * h * 4);
		uint8_t *dst[4] = {pic.bgrx.data()};
		int stride[4] = {w * 4};
		sws_scale(sws_, frame_->data, frame_->linesize, 0, h, dst, stride);
		av_frame_unref(frame_);
		std::lock_guard<std::mutex> l(mutex_);
		pictures_.push_back(std::move(pic));
	}
}

void Track::decodeLoop()
{
	AVPacket *av = av_packet_alloc();
	bool failed = false;
	std::unique_lock<std::mutex> l(mutex_);
	while (!quit_) {
		const int64_t play = (int64_t)os_gettime_ns() - settings_.delay;
		if (failed || packets_.empty() || packets_.front().ts > play + DECODE_AHEAD ||
		    pictures_.size() >= MAX_PICTURES) {
			wake_.wait_for(l, std::chrono::milliseconds(5));
			continue;
		}
		// Hopelessly behind (the PC slept, say): jump to a later keyframe.
		if (packets_.front().ts < play - SEC) {
			size_t jump = 0;
			for (size_t i = 0; i < packets_.size() && packets_[i].ts <= play; i++)
				if (packets_[i].key)
					jump = i;
			for (; jump > 0; jump--) {
				packetBytes_ -= packets_.front().data.size();
				packets_.pop_front();
			}
		}
		Packet p = std::move(packets_.front());
		packets_.pop_front();
		packetBytes_ -= p.data.size();
		l.unlock();
		if (!codec_ && !openDecoder()) {
			blog(LOG_ERROR, "[timeline] no H.264 decoder for '%s'", name_.c_str());
			failed = true;
		} else if (av_new_packet(av, (int)p.data.size()) == 0) {
			memcpy(av->data, p.data.data(), p.data.size());
			av->pts = av->dts = p.ts;
			if (p.key)
				av->flags |= AV_PKT_FLAG_KEY;
			avcodec_send_packet(codec_, av);
			av_packet_unref(av);
			receiveFrames();
		}
		l.lock();
	}
	l.unlock();
	av_packet_free(&av);
}

// Picks the picture that is due. Graphics thread.
void Track::advance()
{
	const int64_t want = (int64_t)obs_get_video_frame_time() - settings_.delay + frameInterval_ / 2;
	std::lock_guard<std::mutex> l(mutex_);
	while (!pictures_.empty() && pictures_.front().ts <= want) {
		if (!due_.bgrx.empty() && spare_.size() < 4)
			spare_.push_back(std::move(due_.bgrx));
		due_ = std::move(pictures_.front());
		pictures_.pop_front();
		dueIsNew_ = true;
	}
}

void Track::renderDelayed()
{
	{
		std::lock_guard<std::mutex> l(mutex_);
		if (dueIsNew_) {
			dueIsNew_ = false;
			const uint32_t w = due_.width, h = due_.height;
			if (texture_ && (gs_texture_get_width(texture_) != w || gs_texture_get_height(texture_) != h)) {
				gs_texture_destroy(texture_);
				texture_ = nullptr;
			}
			if (!texture_)
				texture_ = gs_texture_create(w, h, GS_BGRX, 1, nullptr, GS_DYNAMIC);
			gs_texture_set_image(texture_, due_.bgrx.data(), w * 4, false);
		}
	}
	if (!texture_)
		return;
	obs_video_info ovi;
	if (!obs_get_video_info(&ovi))
		return;
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_OPAQUE);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), texture_);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(texture_, 0, ovi.base_width, ovi.base_height);
	gs_enable_framebuffer_srgb(previous);
}

} // namespace tl
