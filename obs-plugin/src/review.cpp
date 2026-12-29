#include "review.hpp"
#include "edl.hpp"
#include <cstring>
#include <util/platform.h>
#include <util/threading.h>
#ifdef _WIN32
#include <mmdeviceapi.h>
#endif

extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

namespace tl {

constexpr int64_t LEAD = 150 * MS; // sound is handed over this far ahead
constexpr size_t FRAMES = 480;
constexpr int WIDTH = 960;
constexpr int64_t AHEAD = 100 * MS; // pictures are ready this early while playing

// ---------------------------------------------------------------------------

#ifdef _WIN32
static std::string defaultOutput()
{
	std::string id;
	const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	IMMDeviceEnumerator *all = nullptr;
	IMMDevice *device = nullptr;
	LPWSTR wide = nullptr;
	if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all))) &&
	    SUCCEEDED(all->GetDefaultAudioEndpoint(eRender, eConsole, &device)) && SUCCEEDED(device->GetId(&wide))) {
		char utf8[512] = "";
		os_wcs_to_utf8(wide, 0, utf8, sizeof utf8);
		id = utf8;
	}
	CoTaskMemFree(wide);
	if (device)
		device->Release();
	if (all)
		all->Release();
	if (SUCCEEDED(com))
		CoUninitialize();
	return id;
}
#else
static std::string defaultOutput()
{
	return "default";
}
#endif

Speakers Speakers::find()
{
	Speakers s;
	const char *name = nullptr, *id = nullptr;
	obs_get_audio_monitoring_device(&name, &id);
	s.systemDefault = defaultOutput();
	s.monitoring = id && *id && strcmp(id, "default") != 0 ? id : s.systemDefault;
	return s;
}

// "Desktop Audio" records whatever a device plays, the review included.
bool Speakers::capturedBy(obs_source_t *source) const
{
	const char *type = obs_source_get_unversioned_id(source);
	if (!type || !strstr(type, "output_capture") || strstr(type, "process"))
		return false;
	obs_data_t *d = obs_source_get_settings(source);
	std::string id = obs_data_get_string(d, "device_id");
	obs_data_release(d);
	if (id.empty() || id == "default")
		id = systemDefault;
	return id == monitoring || id == monitoring + ".monitor"; // PulseAudio's name for it
}

void registerReviewType()
{
	static obs_source_info i = {};
	i.id = "timeline_review";
	i.type = OBS_SOURCE_TYPE_INPUT;
	i.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_CAP_DISABLED;
	i.get_name = [](void *) { return "Timeline review"; };
	i.create = [](obs_data_t *, obs_source_t *s) -> void * { return s; };
	i.destroy = [](void *) {};
	obs_register_source(&i);
}

// ---------------------------------------------------------------------------

Review::Review(Host host) : host_(std::move(host))
{
	// Never put on an output channel or in a scene, so it can't be streamed.
	speaker_ = obs_source_create_private("timeline_review", "Timeline review", nullptr);
	obs_source_set_monitoring_enabled(speaker_, true);
	obs_source_inc_active(speaker_);
	pictureThread_ = std::thread([this] {
		os_set_thread_name("timeline review");
		pictureLoop();
	});
}

Review::~Review()
{
	pause();
	{
		std::lock_guard<std::mutex> l(mutex_);
		quit_ = true;
	}
	wake_.notify_all();
	pictureThread_.join();
	obs_source_dec_active(speaker_);
	obs_source_release(speaker_);
}

void Review::play(int64_t from)
{
	pause();
	offset_ = from - (int64_t)os_gettime_ns() - LEAD;
	// Sound is recorded a little late, so don't forget a review just stopped.
	const int64_t now = (int64_t)os_gettime_ns();
	if (now > silentAt_ + 3 * SEC)
		loudFrom_ = now;
	playing_ = true;
	soundThread_ = std::thread([this, from] {
		os_set_thread_name("timeline review sound");
		soundLoop(from);
	});
}

void Review::pause()
{
	if (playing_)
		silentAt_ = (int64_t)os_gettime_ns() + 700 * MS; // the speakers' own buffer
	playing_ = false;
	if (soundThread_.joinable())
		soundThread_.join();
}

int64_t Review::position() const
{
	return (int64_t)os_gettime_ns() + offset_;
}

bool Review::audibleAt(int64_t time) const
{
	return time > loudFrom_ - 100 * MS && (playing_ || time < silentAt_);
}

void Review::soundLoop(int64_t from)
{
	const uint32_t rate = audio_output_get_sample_rate(obs_get_audio());
	int64_t anchor = from - offset_; // when `from` is heard
	int64_t done = 0;
	auto give = [&](float *const *out, int64_t ts) {
		obs_source_audio a = {};
		a.data[0] = (const uint8_t *)out[0];
		a.data[1] = (const uint8_t *)out[1];
		a.frames = FRAMES;
		a.speakers = SPEAKERS_STEREO;
		a.format = AUDIO_FORMAT_FLOAT_PLANAR;
		a.samples_per_sec = rate;
		a.timestamp = (uint64_t)ts;
		obs_source_output_audio(speaker_, &a);
	};
	std::vector<float> buf(FRAMES * 2);
	float *out[2] = {buf.data(), buf.data() + FRAMES};
	const int64_t block = (int64_t)FRAMES * SEC / rate;
	// Silence first, so the speakers never run dry between two blocks.
	for (int64_t ts = anchor - LEAD; ts + block <= anchor; ts += block)
		give(out, ts);
	while (playing_) {
		const int64_t at = done / rate * SEC + done % rate * SEC / rate;
		const int64_t now = (int64_t)os_gettime_ns();
		if (anchor + at > now + LEAD) {
			os_sleep_ms(3);
			continue;
		}
		if (anchor + at < now - SEC) // the PC slept: leave out what was missed
			done += (now - anchor - at) / block * (int64_t)FRAMES;
		std::fill(buf.begin(), buf.end(), 0.0f);
		const int only = only_;
		host_.mix(from + at, out, FRAMES, only);
		if (only < 0)
			mixClips(from + at, out, FRAMES, rate);
		give(out, anchor + at);
		done += FRAMES;
	}
	clipSounds_.clear();
}

// Songs and effects as they will play at t. They run on their own copies of
// the files, so what viewers hear is never touched.
void Review::mixClips(int64_t t, float *const *out, size_t frames, uint32_t rate)
{
	const int64_t end = t + (int64_t)frames * SEC / rate;
	std::map<int, Playing> still;
	for (auto &c : host_.clips->list()) {
		if (c.start >= end || c.end <= t)
			continue;
		auto it = clipSounds_.find(c.id);
		Playing p;
		if (it != clipSounds_.end() && it->second.origin == c.origin() && std::llabs(it->second.next - t) < 5 * MS) {
			p = std::move(it->second);
		} else {
			p.sound = std::make_unique<Music>(c.media(), rate, false);
			p.origin = c.origin();
			p.sound->skipTo(std::max(t, c.start) - c.origin());
		}
		const size_t skip = c.start > t ? (size_t)((c.start - t) * rate / SEC) : 0;
		float *at[2] = {out[0] + skip, out[1] + skip};
		const float share = c.lane == Lane::Footage ? host_.clips->footageShare(t) : 1.0f;
		const float v = share * c.volume * host_.volume(c.lane);
		const size_t n = c.end <= end && c.joined ? std::min(frames, (size_t)((c.end - t) * rate / SEC)) : frames;
		p.sound->mixInto(at, n - std::min(n, skip), v * c.gain(std::max(t, c.start)),
				 c.end <= end && !c.joined ? 0.0f : v * c.gain(end));
		p.next = end;
		still[c.id] = std::move(p);
	}
	clipSounds_ = std::move(still);
}

// ---------------------------------------------------------------------------
// Pictures

void Review::look(int track, int64_t t)
{
	lookAtFile(track, t, "", 0);
}

void Review::lookAtFile(int track, int64_t t, const Media &media, int64_t start)
{
	{
		std::lock_guard<std::mutex> l(mutex_);
		if (track == wantTrack_ && t == wantTime_ && start == wantStart_)
			return;
		if (track == wantTrack_ && start != wantStart_)
			seen_.clear(); // the video was moved
		wantTrack_ = track;
		wantTime_ = t;
		wantStart_ = start;
		wantFile_ = media;
		wanted_ = true;
	}
	wake_.notify_all();
}

SmallPicturePtr Review::seen(int track, int64_t t) const
{
	std::lock_guard<std::mutex> l(mutex_);
	SmallPicturePtr best;
	for (auto &s : seen_)
		if (s.track == track && s.picture->ts <= t + MS && s.picture->ts > t - 150 * MS && (!best || s.picture->ts >= best->ts))
			best = s.picture;
	return best;
}

void Review::put(int track, SmallPicturePtr p)
{
	if (!p)
		return;
	seen_.push_back({track, std::move(p)});
	if (seen_.size() > 12)
		seen_.pop_front();
}

SmallPicturePtr Review::fromFile(const Media &media, int64_t start, int64_t t)
{
	if (!file_ || fileOpen_.path != media.path || fileOpen_.footage != media.footage) {
		file_ = std::make_unique<VideoReader>(media, WIDTH, WIDTH * 9 / 16);
		fileOpen_ = media;
	}
	FilePicture p;
	if (!file_->at(t - start, p))
		return nullptr;
	auto pic = std::make_shared<SmallPicture>();
	pic->ts = t;
	pic->width = p.width;
	pic->height = p.height;
	pic->bgrx = std::move(p.bgrx);
	return pic;
}

void Review::comingUp(int track, int64_t cut)
{
	std::lock_guard<std::mutex> l(mutex_);
	nextTrack_ = track;
	nextCut_ = cut;
}

void Review::close(Decoder &d)
{
	avcodec_free_context(&d.codec);
	av_frame_free(&d.last);
	d = Decoder();
}

bool Review::decode(Decoder &d, int track, int64_t t, size_t most)
{
	// Carry on from the last picture if it is close behind; otherwise start
	// again from the keyframe before t.
	if (track != d.track || !d.codec || d.decoded == NONE || t < d.decoded || t > d.decoded + SEC) {
		close(d);
		d.codec = host_.decoder(track);
		d.last = av_frame_alloc();
		d.track = track;
	}
	const auto packets = d.codec ? host_.packets(track, d.decoded, t) : std::vector<Packet>();
	for (size_t i = 0; i < std::min(most, packets.size()); i++) {
		const Packet &p = packets[i];
		if (av_new_packet(packet_, (int)p.data->size()) != 0)
			break;
		memcpy(packet_->data, p.data->data(), p.data->size());
		packet_->pts = packet_->dts = p.ts;
		if (p.key)
			packet_->flags |= AV_PKT_FLAG_KEY;
		avcodec_send_packet(d.codec, packet_);
		av_packet_unref(packet_);
		d.decoded = p.ts;
		while (avcodec_receive_frame(d.codec, frame_) == 0) {
			av_frame_unref(d.last);
			av_frame_move_ref(d.last, frame_);
			d.fresh = true;
		}
	}
	return packets.size() <= most;
}

SmallPicturePtr Review::shown(Decoder &d)
{
	if (!d.fresh)
		return nullptr;
	d.fresh = false;
	AVFrame *last = d.last;
	auto pic = std::make_shared<SmallPicture>();
	pic->ts = last->pts;
	pic->width = std::min(WIDTH, last->width);
	pic->height = std::max(2, pic->width * last->height / last->width & ~1);
	pic->bgrx.resize(size_t(pic->width) * pic->height * 4);
	sws_ = sws_getCachedContext(sws_, last->width, last->height, (AVPixelFormat)last->format, pic->width, pic->height,
				    AV_PIX_FMT_BGR0, SWS_BILINEAR, nullptr, nullptr, nullptr);
	obs_video_info ovi;
	if (obs_get_video_info(&ovi))
		sws_setColorspaceDetails(sws_, sws_getCoefficients(ovi.colorspace == VIDEO_CS_601 ? SWS_CS_ITU601 : SWS_CS_ITU709),
					 ovi.range == VIDEO_RANGE_FULL, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
	uint8_t *dst[4] = {pic->bgrx.data()};
	int stride[4] = {pic->width * 4};
	sws_scale(sws_, last->data, last->linesize, 0, last->height, dst, stride);
	av_frame_unref(last);
	return pic;
}

void Review::pictureLoop()
{
	packet_ = av_packet_alloc();
	frame_ = av_frame_alloc();
	std::unique_lock<std::mutex> l(mutex_);
	while (!quit_) {
		if (!wanted_) {
			wake_.wait(l);
			continue;
		}
		wanted_ = false;
		const int want = wantTrack_, coming = nextTrack_;
		const int64_t t = wantTime_, cut = nextCut_;
		if (!wantFile_.path.empty()) {
			const Media media = wantFile_;
			const int64_t start = wantStart_;
			l.unlock();
			SmallPicturePtr pic = fromFile(media, start, t);
			if (coming >= 0 && coming != want)
				decode(next_, coming, cut, 3);
			l.lock();
			put(want, pic);
			continue;
		}
		l.unlock();
		file_.reset();
		if (want != now_.track && want == next_.track && next_.decoded <= t && next_.decoded > t - SEC)
			std::swap(now_, next_);
		std::vector<SmallPicturePtr> pics;
		const bool playing = playing_;
		if (!playing || now_.track != want || now_.decoded < t || now_.decoded > t + 2 * AHEAD) {
			decode(now_, want, t, SIZE_MAX);
			pics.push_back(shown(now_));
		}
		// Playing: the next few too, so each is there the moment it is due.
		for (int i = 0; playing && i < 5; i++) {
			const int64_t before = now_.decoded;
			if (before == NONE || before >= t + AHEAD || (decode(now_, want, t + AHEAD, 1), now_.decoded == before))
				break;
			pics.push_back(shown(now_));
		}
		const int64_t decoded = now_.decoded;
		// A few pictures at a time, so the ones on screen keep coming.
		if (coming >= 0 && coming != want)
			decode(next_, coming, cut, 3);
		l.lock();
		for (auto &p : pics)
			put(want, std::move(p));
		// Just recorded, still on its way through the encoder: ask again.
		if (!wanted_ && !quit_ && (decoded == NONE || decoded < t - 50 * MS)) {
			wake_.wait_for(l, std::chrono::milliseconds(100));
			wanted_ = true;
		}
	}
	l.unlock();
	close(now_);
	close(next_);
	file_.reset();
	sws_freeContext(sws_);
	av_packet_free(&packet_);
	av_frame_free(&frame_);
}

} // namespace tl
