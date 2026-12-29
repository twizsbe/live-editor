#include "engine.hpp"
#include <cmath>
#include <util/platform.h>
#include <util/threading.h>

namespace tl {

// Sound is handed to OBS this far ahead of time.
constexpr int64_t AUDIO_LEAD = 150 * MS;
// Edits must land at least this far ahead of the playhead.
constexpr int64_t EDIT_MARGIN = 500 * MS;
// A hard cut still blends the sound this long, so it doesn't click.
constexpr int64_t DECLICK = 10 * MS;
constexpr size_t MIX_FRAMES = 480;

Engine &Engine::get()
{
	static Engine e;
	return e;
}

int64_t Engine::liveEdge() const
{
	return (int64_t)os_gettime_ns();
}

int64_t Engine::playhead() const
{
	return liveEdge() - settings_.delay;
}

int64_t Engine::lockedUntil() const
{
	return playhead() + EDIT_MARGIN;
}

Track *Engine::find(int id) const
{
	for (auto &t : tracks_)
		if (t->id() == id)
			return t.get();
	return nullptr;
}

std::vector<TrackInfo> Engine::tracks() const
{
	std::lock_guard<std::mutex> l(tracksMutex_);
	std::vector<TrackInfo> out;
	for (auto &t : tracks_)
		out.push_back({t->id(), t->name(), t->bufferedBytes()});
	return out;
}

static void ignoreAudio(void *, size_t, audio_data *) {}

bool Engine::start(const std::vector<obs_source_t *> &scenes, EngineSettings settings, std::string &error)
{
	if (running_) {
		error = "The timeline is already running";
		return false;
	}
	if (scenes.empty()) {
		error = "Pick at least one scene";
		return false;
	}
	obs_video_info ovi;
	if (!obs_get_video_info(&ovi)) {
		error = "OBS video is not running";
		return false;
	}
	// A whole number of frames, so every picture lands exactly on a tick.
	const int64_t num = ovi.fps_num, den = ovi.fps_den;
	const int64_t frames = std::max<int64_t>(1, (settings.delay / MS * num + 500 * den) / (1000 * den));
	settings.delay = frames * SEC / num * den;
	settings.frame = SEC * den / num;
	settings_ = settings;
	edl_.reset(0);

	// OBS skips mixing sound nobody listens to. Listen, so scenes have sound
	// in the recording before the stream has even started.
	audio_output_connect(obs_get_audio(), 0, nullptr, ignoreAudio, this);

	std::vector<std::unique_ptr<Track>> tracks;
	TrackSettings ts;
	ts.encoder = settings.encoder;
	ts.bitrateKbps = settings.bitrateKbps;
	ts.delay = settings.delay;
	for (size_t i = 0; i < scenes.size(); i++) {
		tracks.push_back(std::make_unique<Track>((int)i, scenes[i], ts));
		if (!tracks.back()->start(error)) {
			tracks.clear();
			audio_output_disconnect(obs_get_audio(), 0, ignoreAudio, this);
			return false;
		}
	}
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		tracks_ = std::move(tracks);
	}
	quit_ = false;
	running_ = true;
	mixer_ = std::thread([this] {
		os_set_thread_name("timeline mixer");
		mixLoop();
	});
	blog(LOG_INFO, "[timeline] started: %zu scenes, %.2f s delay", scenes.size(), settings_.delay / 1e9);
	return true;
}

void Engine::stop()
{
	if (!running_)
		return;
	running_ = false;
	quit_ = true;
	if (mixer_.joinable())
		mixer_.join();
	audio_output_disconnect(obs_get_audio(), 0, ignoreAudio, this);
	dropTransition();
	std::vector<std::unique_ptr<Track>> tracks;
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		tracks.swap(tracks_);
	}
	tracks.clear();
	blog(LOG_INFO, "[timeline] stopped");
}

bool Engine::cutAt(int64_t t, int track, const std::string &transition, int64_t duration)
{
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		if (!find(track))
			return false;
	}
	Cut c;
	c.track = track;
	c.transition = transition == "cut_transition" ? "" : transition;
	c.duration = c.transition.empty() ? 0 : duration;
	return edl_.addCut(t, c, lockedUntil());
}

// The edit list, minus tracks that have no recording for that moment.
Mix Engine::resolve(int64_t t) const
{
	Mix m = edl_.at(t);
	const int def = edl_.defaultTrack();
	auto usable = [&](int id) {
		Track *k = find(id);
		return k && k->covers(t) ? id : def;
	};
	m.from = usable(m.from);
	m.to = usable(m.to);
	return m;
}

// ---------------------------------------------------------------------------
// Sound

void Engine::mixBlock(int64_t ts, float *const *out, size_t frames)
{
	const uint32_t rate = audio_output_get_sample_rate(obs_get_audio());
	const int64_t t = ts - settings_.delay;
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		const int64_t len = (int64_t)frames * SEC / rate;
		auto share = [&](int64_t at) {
			Mix m = resolve(at);
			if (m.duration == 0 && m.cutTime != INT64_MIN)
				m.mix = std::min(1.0, double(at - m.cutTime) / double(DECLICK));
			return m;
		};
		// Blocks are 10 ms, so a straight line between the two ends of
		// a block is the fade itself.
		const Mix a = share(t), b = share(t + len);
		for (auto &k : tracks_) {
			auto gain = [&](const Mix &m) {
				return (m.to == k->id() ? m.mix : 0.0) + (m.from == k->id() ? 1.0 - m.mix : 0.0);
			};
			const float g0 = (float)gain(a), g1 = (float)gain(b);
			if (g0 <= 0 && g1 <= 0)
				continue;
			k->audio().mixInto(t, out, frames,
					   [&](size_t i) { return g0 + (g1 - g0) * float(i) / float(frames); });
		}
	}
	std::lock_guard<std::mutex> l(musicMutex_);
	if (music_)
		music_->mixInto(out, frames, musicVolume_);
}

void Engine::mixLoop()
{
	const uint32_t rate = audio_output_get_sample_rate(obs_get_audio());
	int64_t anchor = (int64_t)os_gettime_ns();
	int64_t done = 0;
	std::vector<float> buf(MIX_FRAMES * 2);
	while (!quit_) {
		int64_t ts = anchor + done / rate * SEC + done % rate * SEC / rate;
		const int64_t now = (int64_t)os_gettime_ns();
		if (ts > now + AUDIO_LEAD) {
			os_sleep_ms(3);
			continue;
		}
		if (ts < now - SEC) { // the PC slept: carry on from now
			anchor = now;
			done = 0;
			ts = now;
		}
		std::fill(buf.begin(), buf.end(), 0.0f);
		float *out[2] = {buf.data(), buf.data() + MIX_FRAMES};
		mixBlock(ts, out, MIX_FRAMES);
		done += MIX_FRAMES;

		obs_source_audio a = {};
		a.data[0] = (const uint8_t *)out[0];
		a.data[1] = (const uint8_t *)out[1];
		a.frames = MIX_FRAMES;
		a.speakers = SPEAKERS_STEREO;
		a.format = AUDIO_FORMAT_FLOAT_PLANAR;
		a.samples_per_sec = rate;
		a.timestamp = (uint64_t)ts;
		std::lock_guard<std::mutex> l(programMutex_);
		if (program_)
			obs_source_output_audio(program_, &a);
	}
}

bool Engine::setMusic(const std::string &path)
{
	std::unique_ptr<Music> m;
	if (!path.empty()) {
		m = std::make_unique<Music>(path, audio_output_get_sample_rate(obs_get_audio()));
		if (!m->ok())
			return false;
	}
	std::lock_guard<std::mutex> l(musicMutex_);
	music_ = std::move(m);
	return true;
}

// ---------------------------------------------------------------------------
// Picture

void Engine::attachProgram(obs_source_t *program)
{
	std::lock_guard<std::mutex> l(programMutex_);
	if (!program_)
		program_ = program;
}

void Engine::detachProgram(obs_source_t *program)
{
	{
		std::lock_guard<std::mutex> l(programMutex_);
		if (program_ != program)
			return;
	}
	dropTransition(true);
	std::lock_guard<std::mutex> l(programMutex_);
	program_ = nullptr;
}

// A source that is being destroyed must not be touched as a parent any more.
void Engine::dropTransition(bool programGoing)
{
	std::lock_guard<std::mutex> l(programMutex_);
	if (transition_) {
		if (program_ && !programGoing)
			obs_source_remove_active_child(program_, transition_);
		obs_transition_clear(transition_);
		obs_source_release(transition_);
	}
	transition_ = nullptr;
	transitionId_.clear();
	shownTrack_ = -1;
}

// programMutex_ held.
void Engine::replaceTransition(const std::string &id)
{
	if (transition_ && transitionId_ == id)
		return;
	obs_source_t *fresh = obs_source_create_private(id.c_str(), "timeline transition", nullptr);
	if (!fresh)
		return; // unknown transition: keep the one we have
	obs_video_info ovi;
	if (obs_get_video_info(&ovi))
		obs_transition_set_size(fresh, ovi.base_width, ovi.base_height);
	if (transition_) {
		obs_source_t *showing = obs_transition_get_active_source(transition_);
		obs_transition_set(fresh, showing);
		obs_source_release(showing);
	}
	obs_source_add_active_child(program_, fresh);
	if (transition_) {
		obs_source_remove_active_child(program_, transition_);
		obs_transition_clear(transition_);
		obs_source_release(transition_);
	}
	transition_ = fresh;
	transitionId_ = id;
}

void Engine::tickProgram()
{
	if (!running_)
		return;
	// Half a picture early, so a cut lands on the nearest picture.
	const int64_t t = (int64_t)obs_get_video_frame_time() - settings_.delay + settings_.frame / 2;
	std::lock_guard<std::mutex> p(programMutex_);
	std::lock_guard<std::mutex> l(tracksMutex_);
	if (!program_)
		return;
	const Mix m = resolve(t);
	Track *to = find(m.to);
	if (!to || !to->covers(t))
		return; // nothing recorded that far back yet
	if (m.to != shownTrack_) {
		const bool first = shownTrack_ < 0;
		replaceTransition(!first && m.duration > 0 ? m.transition
							   : (transition_ ? transitionId_ : "fade_transition"));
		const int64_t left = m.duration - (int64_t)(m.mix * (double)m.duration);
		if (first || left < 20 * MS)
			obs_transition_set(transition_, to->delayed());
		else
			obs_transition_start(transition_, OBS_TRANSITION_MODE_AUTO, (uint32_t)(left / MS),
					     to->delayed());
		shownTrack_ = m.to;
	}
	edl_.prune(t);
}

void Engine::renderProgram()
{
	obs_source_t *t;
	{
		std::lock_guard<std::mutex> l(programMutex_);
		t = obs_source_get_ref(transition_);
	}
	if (t)
		obs_source_video_render(t);
	obs_source_release(t);
}

void Engine::enumProgram(obs_source_enum_proc_t cb, void *param)
{
	obs_source_t *t, *p;
	{
		std::lock_guard<std::mutex> l(programMutex_);
		t = obs_source_get_ref(transition_);
		p = program_;
	}
	if (t)
		cb(p, t, param);
	obs_source_release(t);
}

// ---------------------------------------------------------------------------
// The "Timeline" source people add to their On Air scene.

void registerProgramType()
{
	static obs_source_info i = {};
	i.id = "timeline_program";
	i.type = OBS_SOURCE_TYPE_INPUT;
	i.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB |
			 OBS_SOURCE_DO_NOT_DUPLICATE;
	i.icon_type = OBS_ICON_TYPE_SLIDESHOW;
	i.get_name = [](void *) { return obs_module_text("Timeline"); };
	i.create = [](obs_data_t *, obs_source_t *s) -> void * {
		Engine::get().attachProgram(s);
		return s;
	};
	i.destroy = [](void *d) { Engine::get().detachProgram(static_cast<obs_source_t *>(d)); };
	i.get_width = [](void *) -> uint32_t {
		obs_video_info ovi;
		return obs_get_video_info(&ovi) ? ovi.base_width : 0;
	};
	i.get_height = [](void *) -> uint32_t {
		obs_video_info ovi;
		return obs_get_video_info(&ovi) ? ovi.base_height : 0;
	};
	i.video_tick = [](void *, float) { Engine::get().tickProgram(); };
	i.video_render = [](void *, gs_effect_t *) { Engine::get().renderProgram(); };
	i.enum_active_sources = [](void *, obs_source_enum_proc_t cb, void *param) {
		Engine::get().enumProgram(cb, param);
	};
	obs_register_source(&i);
}

} // namespace tl
