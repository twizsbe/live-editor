#include "engine.hpp"
#include <cmath>
#include <utility>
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
// The timeline shows this many delays back from now.
constexpr int HISTORY = 3;
// OBS draws its output channels in order, each on top of the last. Channel 0
// is the scene picked in OBS and 1 to 6 are its global audio devices; the last
// one covers everything.
constexpr uint32_t TOP_CHANNEL = MAX_CHANNELS - 1;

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

int64_t Engine::untilOnAir() const
{
	return startedAt_ + settings_.delay - liveEdge();
}

int64_t Engine::lockedUntil() const
{
	return playhead() + EDIT_MARGIN;
}

int64_t Engine::rewindLimit() const
{
	return std::max(playhead() - REWIND + 2 * SEC, startedAt_);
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
	ts.onAudioTick = [this](int id) { audioTick(id); };
	for (size_t i = 0; i < scenes.size(); i++) {
		tracks.push_back(std::make_unique<Track>((int)i, scenes[i], ts));
		if (!tracks.back()->start(error)) {
			tracks.clear();
			audio_output_disconnect(obs_get_audio(), 0, ignoreAudio, this);
			return false;
		}
	}
	std::vector<obs_source_t *> shown;
	for (auto &t : tracks)
		shown.push_back(t->scene());
	auto previews = std::make_unique<Previews>(shown, settings.delay);
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		tracks_ = std::move(tracks);
		live_ = std::make_unique<LiveSound>(TOP_CHANNEL);
		previews_ = std::move(previews);
	}
	quit_ = false;
	startedAt_ = liveEdge();
	running_ = true;
	obs_source_t *program = obs_source_create_private("timeline_program", "Timeline", nullptr);
	{
		std::lock_guard<std::mutex> l(programMutex_);
		program_ = program;
	}
	obs_set_output_source(TOP_CHANNEL, program);
	signal_handler_connect(obs_get_signal_handler(), "channel_change", onChannelChange, this);
	// The scene that is up in OBS right now counts as clicked.
	obs_source_t *current = obs_get_output_source(0);
	watch(current, true);
	if (current && obs_source_get_type(current) == OBS_SOURCE_TYPE_TRANSITION) {
		obs_source_t *scene = obs_transition_get_active_source(current);
		addCutTo(scene);
		obs_source_release(scene);
	}
	obs_source_release(current);
	takeMissedScene();
	saver_.start(tracks_.front()->encoderId(), settings.bitrateKbps);
	Review::Host host;
	host.mix = [this](int64_t t, float *const *out, size_t frames, int only) { mixScenes(t, out, frames, only); };
	host.volume = [this](Lane l) { return volume_[(int)l].load(); };
	host.packets = [this](int track, int64_t after, int64_t t) {
		std::lock_guard<std::mutex> l(tracksMutex_);
		Track *k = find(track);
		return k ? k->packets(after, t) : std::vector<Packet>();
	};
	host.decoder = [this](int track) {
		std::lock_guard<std::mutex> l(tracksMutex_);
		Track *k = find(track);
		return k ? k->newDecoder() : nullptr;
	};
	host.clips = &clips_;
	review_ = std::make_unique<Review>(std::move(host));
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
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		heard_ = nullptr;
	}
	review_.reset();
	saver_.stop();
	signal_handler_disconnect(obs_get_signal_handler(), "channel_change", onChannelChange, this);
	obs_source_t *current = obs_get_output_source(0);
	watch(current, false);
	obs_source_release(current);
	quit_ = true;
	if (mixer_.joinable())
		mixer_.join();
	audio_output_disconnect(obs_get_audio(), 0, ignoreAudio, this);
	obs_set_output_source(TOP_CHANNEL, nullptr);
	dropProgram();
	std::vector<std::unique_ptr<Track>> tracks;
	std::unique_ptr<Previews> previews;
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		tracks.swap(tracks_);
		previews.swap(previews_);
	}
	previews.reset(); // uses the tracks' scenes
	auto report = [this](const std::string &name, const PcmRing &ring) {
		for (auto &s : ring.seams())
			blog(LOG_INFO, "[timeline] sound of %s: %s of %.1f ms at %.3f s", name.c_str(),
			     s.samples > 0 ? "a gap" : "an overlap", std::abs(s.samples) / 48., double(s.ts - startedAt_) / SEC);
	};
	for (auto &t : tracks)
		report("'" + t->name() + "'", t->audio());
	report("everything global", live_->everywhere());
	tracks.clear(); // waits for the audio thread, so live_ is free after this
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		live_.reset();
	}
	clips_.clear();
	obs_enter_graphics();
	for (auto &v : videos_)
		gs_texture_destroy(v.texture);
	videos_.clear();
	closing_.clear();
	videoOnAir_ = -1;
	obs_leave_graphics();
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

void Engine::setClickTransition(const std::string &id, int64_t duration)
{
	std::lock_guard<std::mutex> l(clickMutex_);
	clickTransition_ = id;
	clickDuration_ = duration;
}

std::string Engine::takeMissedScene()
{
	std::lock_guard<std::mutex> l(clickMutex_);
	return std::exchange(missedScene_, "");
}

// Picking a scene in OBS starts OBS's own transition on channel 0, hidden
// behind the timeline. The same choice goes on the timeline as a cut at "now".
void Engine::watch(obs_source_t *transition, bool on)
{
	if (!transition || obs_source_get_type(transition) != OBS_SOURCE_TYPE_TRANSITION)
		return;
	(on ? signal_handler_connect : signal_handler_disconnect)(obs_source_get_signal_handler(transition),
								  "transition_start", onTransitionStart, this);
}

// OBS swaps the transition on channel 0 when another one is chosen.
void Engine::onChannelChange(void *engine, calldata_t *cd)
{
	if (calldata_int(cd, "channel") != 0)
		return;
	auto *e = static_cast<Engine *>(engine);
	e->watch(static_cast<obs_source_t *>(calldata_ptr(cd, "prev_source")), false);
	e->watch(static_cast<obs_source_t *>(calldata_ptr(cd, "source")), true);
}

void Engine::onTransitionStart(void *engine, calldata_t *cd)
{
	auto *transition = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
	obs_source_t *scene = obs_transition_get_source(transition, OBS_TRANSITION_SOURCE_B);
	static_cast<Engine *>(engine)->addCutTo(scene);
	obs_source_release(scene);
}

void Engine::addCutTo(obs_source_t *scene)
{
	if (!scene)
		return;
	// By name: Studio Mode puts a copy of the scene on air.
	const std::string name = obs_source_get_name(scene);
	int track = -1;
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		for (auto &t : tracks_)
			if (name == obs_source_get_name(t->scene()))
				track = t->id();
	}
	std::string transition;
	int64_t duration;
	{
		std::lock_guard<std::mutex> l(clickMutex_);
		missedScene_ = track < 0 ? name : "";
		transition = clickTransition_;
		duration = clickDuration_;
	}
	const int64_t now = liveEdge();
	if (track >= 0 && edl_.at(now).to != track)
		cutAt(now, track, transition, duration);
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

// Runs once per track; the last one comes after OBS has rendered them all.
void Engine::audioTick(int track)
{
	std::vector<LiveSound::Scene> scenes;
	LiveSound *live;
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		if (!running_ || tracks_.empty() || track != tracks_.back()->id())
			return;
		for (auto &t : tracks_)
			scenes.push_back({t->scene(), &t->audio()});
		live = live_.get();
	}
	std::function<bool(obs_source_t *)> leaveOut;
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		if (Review *r = heard_)
			leaveOut = [r, s = speakers_](obs_source_t *source) {
				return r->audibleAt((int64_t)obs_source_get_audio_timestamp(source)) && s.capturedBy(source);
			};
	}
	live->collect(scenes, playhead() - REWIND, leaveOut);
}

std::string Engine::playReview(int64_t from)
{
	if (!running_ || !review_)
		return "";
	const Speakers speakers = Speakers::find();
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		speakers_ = speakers;
		heard_ = review_.get();
	}
	review_->play(std::clamp(from, rewindLimit(), std::max(rewindLimit(), liveEdge() - 300 * MS)));

	struct Search {
		const Speakers &speakers;
		std::string name;
	} search{speakers, ""};
	auto look = [](obs_source_t *, obs_source_t *s, void *param) {
		auto *f = static_cast<Search *>(param);
		if (f->name.empty() && f->speakers.capturedBy(s))
			f->name = obs_source_get_name(s);
	};
	for (uint32_t i = 1; i < TOP_CHANNEL; i++)
		if (obs_source_t *s = obs_get_output_source(i)) {
			look(nullptr, s, &search);
			obs_source_release(s);
		}
	std::lock_guard<std::mutex> l(tracksMutex_);
	for (auto &t : tracks_)
		obs_source_enum_active_tree(t->scene(), look, &search);
	return search.name;
}

void Engine::pauseReview()
{
	if (review_)
		review_->pause();
}

std::vector<std::string> Engine::soundEverywhere() const
{
	std::lock_guard<std::mutex> l(tracksMutex_);
	return live_ ? live_->everywhereNames() : std::vector<std::string>();
}

int Engine::addClip(const std::string &path, Lane lane, int64_t start)
{
	return running_ ? clips_.add(path, lane, start, audio_output_get_sample_rate(obs_get_audio()), lockedUntil())
			: -1;
}

int Engine::splitClip(int id, int64_t at)
{
	return clips_.split(id, at, audio_output_get_sample_rate(obs_get_audio()), lockedUntil());
}

int Engine::addFootage(int track, int64_t from, int64_t to, int64_t start, bool moved)
{
	auto f = std::make_shared<Footage>();
	std::string name;
	{
		std::lock_guard<std::mutex> l(tracksMutex_);
		Track *k = find(track);
		if (!running_ || !k)
			return -1;
		name = k->name();
		f->packets = k->packets(NONE, from);
		if (f->packets.empty())
			return -1; // not recorded, or gone from memory
		auto rest = k->packets(from, to);
		f->packets.insert(f->packets.end(), rest.begin(), rest.end());
		// What is happening now is still on its way through the encoder.
		to = std::min(to, f->packets.back().ts + settings_.frame);
		if (to - from < 200 * MS)
			return -1;
		f->track = track;
		f->moved = moved;
		f->from = from;
		f->length = to - from;
		f->extra = k->extraData();
		const uint32_t rate = audio_output_get_sample_rate(obs_get_audio());
		for (auto &s : f->sound)
			s.resize(size_t((to - from) / MS * rate / 1000));
		float *out[2] = {f->sound[0].data(), f->sound[1].data()};
		auto full = [](size_t) { return 1.0f; };
		k->audio().mixInto(from, out, f->sound[0].size(), full);
		live_->everywhere().mixInto(from, out, f->sound[0].size(), full);
	}
	return clips_.add(Media(name, f), Lane::Footage, start, audio_output_get_sample_rate(obs_get_audio()), lockedUntil());
}

bool Engine::moveBlock(const Block &block, int64_t by)
{
	const int64_t from = std::max({block.start, playhead(), startedAt_}), to = block.end;
	// Whoever is before or after fills the gap, else any other camera.
	int filler = -1;
	const auto blocks = edl_.blocks(startedAt_, liveEdge());
	for (size_t i = 0; i < blocks.size(); i++)
		if (blocks[i].start <= from && from < blocks[i].end) {
			for (size_t j = i; j-- > 0 && filler < 0;)
				if (blocks[j].track != block.track)
					filler = blocks[j].track;
			for (size_t j = i + 1; j < blocks.size() && filler < 0; j++)
				if (blocks[j].track != block.track)
					filler = blocks[j].track;
		}
	for (auto &t : tracks())
		if (filler < 0 && t.id != block.track)
			filler = t.id;
	if (addFootage(block.track, from, to, from + by, true) < 0)
		return false;
	Cut c;
	c.track = filler;
	if (filler >= 0)
		edl_.setRange(std::max(from, lockedUntil() + 20 * MS), to, c, lockedUntil());
	return true;
}

bool Engine::putBack(int clip)
{
	for (auto &c : clips_.list()) {
		if (c.id != clip || !c.footage || !c.footage->moved)
			continue;
		Cut back;
		back.track = c.footage->track;
		// All of it, or if it was split just this piece.
		int64_t from = c.footage->from, to = from + c.footage->length;
		for (auto &o : clips_.list())
			if (o.id != c.id && o.footage == c.footage) {
				from = c.footage->from + c.offset;
				to = from + c.end - c.start;
			}
		if (c.started || !edl_.setRange(from, to, back, lockedUntil()))
			return false;
		clips_.remove(clip);
		return true;
	}
	return false;
}

SmallPicturePtr Engine::livePicture(int track) const
{
	std::lock_guard<std::mutex> l(tracksMutex_);
	return previews_ ? previews_->live((size_t)track) : nullptr;
}

SmallPicturePtr Engine::pictureAt(int track, int64_t t) const
{
	std::lock_guard<std::mutex> l(tracksMutex_);
	return previews_ ? previews_->at((size_t)track, t) : nullptr;
}

size_t Engine::previewBytes() const
{
	std::lock_guard<std::mutex> l(tracksMutex_);
	return previews_ ? previews_->bytes() : 0;
}

// The recorded sound at moment t, as edited; with `only`, just that track.
void Engine::mixScenes(int64_t t, float *const *out, size_t frames, int only)
{
	const uint32_t rate = audio_output_get_sample_rate(obs_get_audio());
	const int64_t span = (int64_t)frames * SEC / rate;
	const float live0 = only >= 0 ? 1 : clips_.liveShare(t), live1 = only >= 0 ? 1 : clips_.liveShare(t + span);
	if (live0 <= 0 && live1 <= 0)
		return;
	std::vector<float> sum(frames * 2);
	float *const to[2] = {sum.data(), sum.data() + frames};
	// Sound can reach a little further back than the first picture.
	if (t >= startedAt_) {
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
		if (only >= 0) {
			if (Track *k = find(only))
				k->audio().mixInto(t, out, frames, [](size_t) { return 1.0f; });
			return;
		}
		const Mix a = share(t), b = share(t + len);
		for (auto &k : tracks_) {
			auto gain = [&](const Mix &m) {
				return (m.to == k->id() ? m.mix : 0.0) + (m.from == k->id() ? 1.0 - m.mix : 0.0);
			};
			const float g0 = (float)gain(a), g1 = (float)gain(b);
			if (g0 <= 0 && g1 <= 0)
				continue;
			k->audio().mixInto(t, to, frames,
					   [&](size_t i) { return g0 + (g1 - g0) * float(i) / float(frames); });
		}
		live_->everywhere().mixInto(t, to, frames, [](size_t) { return 1.0f; });
	}
	for (int ch = 0; ch < 2; ch++)
		for (size_t i = 0; i < frames; i++)
			out[ch][i] += to[ch][i] * (live0 + (live1 - live0) * float(i) / float(frames));
}

void Engine::mixBlock(int64_t ts, float *const *out, size_t frames)
{
	const uint32_t rate = audio_output_get_sample_rate(obs_get_audio());
	const int64_t t = ts - settings_.delay;
	mixScenes(t, out, frames, -1);
	const bool song = clips_.mixInto(t, out, frames, rate, {volume_[0], volume_[1], volume_[2], volume_[3]});
	clips_.prune(t - (HISTORY - 1) * settings_.delay);
	std::lock_guard<std::mutex> l(musicMutex_);
	if (music_) {
		// The looping song makes way for songs on the music track.
		const float to = song ? 0.0f : volume_[(int)Lane::Music].load();
		music_->mixInto(out, frames, loopVolume_, to);
		loopVolume_ = to;
	}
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
		m = std::make_unique<Music>(path, audio_output_get_sample_rate(obs_get_audio()), true);
		if (!m->ok())
			return false;
	}
	std::lock_guard<std::mutex> l(musicMutex_);
	music_ = std::move(m);
	return true;
}

// ---------------------------------------------------------------------------
// Picture

void Engine::dropProgram()
{
	obs_source_t *program;
	{
		std::lock_guard<std::mutex> l(programMutex_);
		if (transition_) {
			obs_source_remove_active_child(program_, transition_);
			obs_transition_clear(transition_);
			obs_source_release(transition_);
		}
		transition_ = nullptr;
		transitionId_.clear();
			shownTrack_ = -1;
		fading_ = false;
		program = std::exchange(program_, nullptr);
	}
	obs_source_release(program);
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
	tickVideo(t);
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
			obs_transition_start(transition_, OBS_TRANSITION_MODE_MANUAL, 0, to->delayed());
		fading_ = !first && left >= 20 * MS;
		shownTrack_ = m.to;
	}
	// The timeline drives the fade itself. Left to OBS, it would run on the
	// wall clock and drift from the pictures whenever the PC is busy.
	if (fading_ && m.mix >= 1.0) {
		obs_transition_set(transition_, to->delayed());
		fading_ = false;
	}
	setFade(m);
	edl_.prune(t - (HISTORY - 1) * settings_.delay); // the rest is still on screen
}

// Opens the coming video a few seconds early, so it starts on time.
void Engine::tickVideo(int64_t t)
{
	closing_.erase(std::remove_if(closing_.begin(), closing_.end(), [](auto &p) { return p->finished(); }), closing_.end());
	videoOnAir_ = -1;
	ClipInfo now, coming;
	int64_t next = 0;
	const bool playing = clips_.videoAt(t, now), soon = clips_.videoAfter(t, t + 3 * SEC, coming, next);
	auto wanted = [&](const Video &v) {
		return (playing && v.id == now.id && v.start == now.origin() && v.from <= t) ||
		       (soon && v.id == coming.id && v.start == coming.origin() && v.from == next);
	};
	for (auto it = videos_.begin(); it != videos_.end();) {
		if (wanted(*it)) {
			++it;
			continue;
		}
		it->player->quit();
		closing_.push_back(std::move(it->player));
		gs_texture_t *old = it->texture;
		it = videos_.erase(it);
		obs_enter_graphics();
		gs_texture_destroy(old);
		obs_leave_graphics();
	}
	auto open = [&](const ClipInfo &c, int64_t from) {
		for (auto &v : videos_)
			if (v.id == c.id && v.start == c.origin() && (v.from == from || from <= t))
				return;
		videos_.push_back({c.id, c.origin(), from, std::make_unique<VideoPlayer>(c.media(), from - c.origin()), {}, nullptr});
	};
	if (playing)
		open(now, t);
	if (soon)
		open(coming, next);
	if (playing)
		videoOnAir_ = now.id;
	for (auto &v : videos_) {
		if (v.id != videoOnAir_ || v.from > t || !v.player->advance(t - v.start, v.picture))
			continue;
		const FilePicture &p = v.picture;
		obs_enter_graphics();
		if (v.texture && ((int)gs_texture_get_width(v.texture) != p.width || (int)gs_texture_get_height(v.texture) != p.height)) {
			gs_texture_destroy(v.texture);
			v.texture = nullptr;
		}
		if (!v.texture)
			v.texture = gs_texture_create(p.width, p.height, GS_BGRX, 1, nullptr, GS_DYNAMIC);
		gs_texture_set_image(v.texture, p.bgrx.data(), p.width * 4, false);
		obs_leave_graphics();
	}
}

static void fillBlack(uint32_t cx, uint32_t cy)
{
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_effect_set_color(gs_effect_get_param_by_name(solid, "color"), 0xFF000000);
	while (gs_effect_loop(solid, "Solid"))
		gs_draw_sprite(nullptr, 0, cx, cy);
}

void Engine::renderVideo(uint32_t cx, uint32_t cy)
{
	for (auto &v : videos_) {
		if (v.id != videoOnAir_ || !v.texture)
			continue;
		fillBlack(cx, cy);
		const float w = (float)gs_texture_get_width(v.texture), h = (float)gs_texture_get_height(v.texture);
		const float scale = std::min((float)cx / w, (float)cy / h);
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_OPAQUE);
		gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), v.texture);
		gs_matrix_push();
		gs_matrix_translate3f(((float)cx - w * scale) / 2, ((float)cy - h * scale) / 2, 0);
		gs_matrix_scale3f(scale, scale, 1);
		while (gs_effect_loop(effect, "Draw"))
			gs_draw_sprite(v.texture, 0, 0, 0);
		gs_matrix_pop();
		gs_enable_framebuffer_srgb(previous);
	}
}

// programMutex_ held. 0 would tell OBS to call the transition off.
void Engine::setFade(const Mix &m)
{
	if (!fading_)
		return;
	// `m` was looked up half a picture early; a finished fade has no more to do.
	const double early = m.mix < 1.0 && m.duration > 0 ? 0.5 * (double)settings_.frame / (double)m.duration : 0.0;
	obs_transition_set_manual_time(transition_, (float)std::clamp(m.mix - early, 0.001, 1.0));
}

void Engine::renderProgram()
{
	// Black behind it all: OBS's live scene is drawn underneath.
	obs_video_info ovi;
	const bool sized = obs_get_video_info(&ovi);
	if (sized)
		fillBlack(ovi.base_width, ovi.base_height);
	obs_source_t *t;
	{
		std::lock_guard<std::mutex> l(programMutex_);
		t = obs_source_get_ref(transition_);
	}
	if (t)
		obs_source_video_render(t);
	obs_source_release(t);
	if (sized && running_)
		renderVideo(ovi.base_width, ovi.base_height);

	// OBS may tick the transition before tickProgram() runs, so have the
	// next picture's value ready for it.
	const int64_t next = (int64_t)obs_get_video_frame_time() - settings_.delay + settings_.frame * 3 / 2;
	std::lock_guard<std::mutex> p(programMutex_);
	std::lock_guard<std::mutex> l(tracksMutex_);
	if (running_ && fading_)
		setFade(resolve(next));
}

void Engine::enumProgram(obs_source_enum_proc_t cb, void *param)
{
	obs_source_t *t, *p;
	{
		std::lock_guard<std::mutex> l(programMutex_);
		t = obs_source_get_ref(transition_);
		p = program_;
	}
	if (t && p)
		cb(p, t, param);
	obs_source_release(t);
}

// ---------------------------------------------------------------------------
// The "Timeline" source: what goes out. The engine puts it on top itself, so
// it is hidden from OBS's list of sources to add.

void registerProgramType()
{
	registerReviewType();
	registerClipOutput();
	static obs_source_info i = {};
	i.id = "timeline_program";
	i.type = OBS_SOURCE_TYPE_INPUT;
	i.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB |
			 OBS_SOURCE_DO_NOT_DUPLICATE | OBS_SOURCE_CAP_DISABLED;
	i.get_name = [](void *) { return obs_module_text("Timeline"); };
	i.create = [](obs_data_t *, obs_source_t *s) -> void * { return s; };
	i.destroy = [](void *) {};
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
