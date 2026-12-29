// Runs the timeline inside real, headless OBS and measures what comes out.
//
// Two test scenes draw a number that says exactly when each picture was made,
// and beep on every whole second. Reading the numbers and beeps back from the
// finished output shows the true delay of picture and sound, dropped or
// repeated pictures, which scene is on air, and whether the music ever skips.
//
// Usage: obs-test <obs install prefix> [rounds] [delay in seconds]
//        obs-test <obs install prefix> -1 <obs-timeline.so>   only check that it loads
#define _USE_MATH_DEFINES
#include "engine.hpp"
#include <cmath>
#include <complex>
#include <cstdio>
#include <util/bmem.h>
#include <util/platform.h>
#ifdef _WIN32
constexpr const char *GRAPHICS = "libobs-d3d11", *EXT = ".dll";
#else
#include <X11/Xlib.h>
#include <obs-nix-platform.h>
constexpr const char *GRAPHICS = "libobs-opengl", *EXT = ".so";
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-timeline-test", "en-US")
bool obs_module_load(void) { return true; }

using namespace tl;

constexpr int W = 640, H = 360, FPS = 30, RATE = 48000, BITS = 20;
constexpr int64_t FRAME = SEC / FPS;
// Home, phone, a scene that is not recorded, a mic set up in OBS's global audio,
// a mic that is in both scenes, and desktop audio, which hears the review.
enum { HOME, PHONE, SECRET, GLOBAL_MIC, SHARED_MIC, DESKTOP, VOICES };
constexpr double TONE[VOICES] = {1000, 2000, 7000, 3000, 4000, 8000};
constexpr double LOUD[VOICES] = {0.25, 0.25, 0.25, 0.1, 0.1, 0.1};
constexpr double MUSIC = 5000, CLIP = 6000;
static int64_t t0;
static int failures = 0;

#define CHECK(x, ...) \
	do { \
		const bool passed = (x); \
		printf(passed ? "  ok    " : "  FAIL  "); \
		printf(__VA_ARGS__); \
		printf("\n"); \
		failures += !passed; \
	} while (0)

// --- test camera ------------------------------------------------------------

struct Cam {
	obs_source_t *self;
	int which;
	std::atomic<bool> quit{false};
	std::thread sound;
};

static void drawRect(uint32_t color, int x, int y, int w, int h)
{
	gs_effect_t *e = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_effect_set_color(gs_effect_get_param_by_name(e, "color"), color);
	gs_matrix_push();
	gs_matrix_translate3f((float)x, (float)y, 0);
	while (gs_effect_loop(e, "Solid"))
		gs_draw_sprite(nullptr, 0, w, h);
	gs_matrix_pop();
}

static void registerCam()
{
	static obs_source_info i = {};
	i.id = "test_cam";
	i.type = OBS_SOURCE_TYPE_INPUT;
	i.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW;
	i.get_name = [](void *) { return "Test camera"; };
	i.create = [](obs_data_t *s, obs_source_t *self) -> void * {
		auto *c = new Cam;
		c->self = self;
		c->which = (int)obs_data_get_int(s, "which");
		c->sound = std::thread([c] {
			int64_t n = 0;
			std::vector<float> buf(480);
			while (!c->quit) {
				const int64_t ts = t0 + n * SEC / RATE;
				// A little ahead: when a source runs dry for a tick, OBS
				// itself plays it a tick (21 ms) late from then on.
				if (ts > (int64_t)os_gettime_ns() + 80 * MS) {
					os_sleep_ms(2);
					continue;
				}
				for (int k = 0; k < 480; k++, n++)
					buf[k] = n % RATE < RATE / 10 ? (float)LOUD[c->which] * (float)sin(2 * M_PI * TONE[c->which] * (n % RATE) / RATE) : 0.f;
				obs_source_audio a = {};
				a.data[0] = a.data[1] = (const uint8_t *)buf.data();
				a.frames = 480;
				a.speakers = SPEAKERS_STEREO;
				a.format = AUDIO_FORMAT_FLOAT_PLANAR;
				a.samples_per_sec = RATE;
				a.timestamp = (uint64_t)ts;
				obs_source_output_audio(c->self, &a);
			}
		});
		return c;
	};
	i.destroy = [](void *d) {
		auto *c = static_cast<Cam *>(d);
		c->quit = true;
		c->sound.join();
		delete c;
	};
	i.get_width = [](void *) -> uint32_t { return W; };
	i.get_height = [](void *) -> uint32_t { return H; };
	i.video_render = [](void *d, gs_effect_t *) {
		auto *c = static_cast<Cam *>(d);
		const int64_t n = ((int64_t)obs_get_video_frame_time() - t0 + FRAME / 2) / FRAME;
		drawRect(c->which ? 0xFF0000FF : 0xFFFF0000, 0, 0, W, H); // red or blue
		for (int b = 0; b < BITS; b++)
			drawRect((n >> b) & 1 ? 0xFFFFFFFF : 0xFF000000, b * 32, 0, 32, 64);
	};
	obs_register_source(&i);
	static obs_source_info m = i;
	m.id = "test_mic";
	m.output_flags = OBS_SOURCE_AUDIO;
	m.video_render = nullptr;
	m.get_width = m.get_height = nullptr;
	obs_register_source(&m);
	static obs_source_info d = m;
	d.id = "test_output_capture";
	obs_register_source(&d);
}

static obs_source_t *mic(const char *name, int which, const char *type = "test_mic")
{
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "which", which);
	obs_source_t *m = obs_source_create(type, name, s, nullptr);
	obs_data_release(s);
	return m;
}

static obs_scene_t *camScene(const char *name, int which, obs_source_t *sharedMic = nullptr)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "which", which);
	obs_source_t *cam = obs_source_create("test_cam", (std::string(name) + " cam").c_str(), s, nullptr);
	obs_scene_t *scene = obs_scene_create(name);
	obs_scene_add(scene, cam);
	if (sharedMic)
		obs_scene_add(scene, sharedMic);
	obs_source_release(cam);
	obs_data_release(s);
	return scene;
}

// --- recording the output ---------------------------------------------------

struct Shot {
	int64_t ts, number;
	double blue; // 0 = scene A (red), 1 = scene B (blue), -1 = nothing on screen
};
static uint32_t lagged = 0; // pictures OBS itself was too slow to draw
static std::vector<Shot> shots;
static std::vector<float> sound;
static int64_t soundStart = 0;
static int64_t reviewFrom = 0, reviewTo = 0; // when the review was playing
static std::mutex soundMutex;

static void onVideo(void *, video_data *f)
{
	auto px = [&](int x, int y) { return f->data[0] + y * f->linesize[0] + x * 4; };
	Shot s{(int64_t)f->timestamp, 0, -1};
	for (int b = 0; b < BITS; b++)
		if (px(b * 32 + 16, 32)[1] > 128)
			s.number |= 1ll << b;
	const uint8_t *c = px(W / 2, H / 2);
	if (c[0] + c[2] > 100) {
		// Fades blend light, not pixel values, so undo the gamma.
		const double b = pow(c[0] / 255., 2.2), r = pow(c[2] / 255., 2.2);
		s.blue = b / (b + r);
	}
	shots.push_back(s);
}

static void onAudio(void *, size_t, audio_data *a)
{
	std::lock_guard<std::mutex> l(soundMutex);
	if (sound.empty())
		soundStart = (int64_t)a->timestamp;
	const float *p = (const float *)a->data[0];
	sound.insert(sound.end(), p, p + a->frames);
}

static std::complex<double> tone(size_t at, double hz, size_t n = 480)
{
	std::complex<double> sum = 0;
	for (size_t i = 0; i < n; i++)
		sum += (double)sound[at + i] * std::polar(1.0, -2 * M_PI * hz * (double)((at + i) % RATE) / RATE);
	return sum * 2.0 / (double)n;
}

static void writeTone(const char *path, double hz, uint32_t seconds)
{
	const uint32_t frames = RATE * seconds, bytes = frames * 4;
	FILE *f = fopen(path, "wb");
	auto u32 = [&](uint32_t v) { fwrite(&v, 4, 1, f); };
	auto u16 = [&](uint16_t v) { fwrite(&v, 2, 1, f); };
	fwrite("RIFF", 4, 1, f), u32(36 + bytes), fwrite("WAVEfmt ", 8, 1, f), u32(16), u16(1), u16(2), u32(RATE),
		u32(RATE * 4), u16(4), u16(16), fwrite("data", 4, 1, f), u32(bytes);
	for (uint32_t i = 0; i < frames; i++) {
		const int16_t v = (int16_t)lrint(8000 * sin(2 * M_PI * hz * i / RATE));
		u16((uint16_t)v), u16((uint16_t)v);
	}
	fclose(f);
}

// --- the tests --------------------------------------------------------------

// The two audio tracks by themselves: a 3 s song and a 1 s effect.
static void checkClips(const char *song, const char *effect)
{
	ClipRow row;
	const int first = row.add(song, Lane::Music, SEC, RATE, 0), second = row.add(song, Lane::Music, 3 * SEC, RATE, 0);
	const int fx = row.add(effect, Lane::Effects, 2 * SEC, RATE, 0), fx2 = row.add(effect, Lane::Effects, 2500 * MS, RATE, 0);
	auto get = [&](int id) {
		for (auto &c : row.list())
			if (c.id == id)
				return c;
		return ClipInfo{};
	};
	CHECK(first >= 0 && second >= 0 && get(first).end == 3 * SEC && get(second).end == 6 * SEC && row.musicEnd() == 6 * SEC,
	      "a song stops where the next one starts");
	CHECK(get(fx).end == 3 * SEC && get(fx2).end == 3500 * MS, "sound effects overlap freely");
	CHECK(row.move(second, Lane::Music, 5 * SEC, 0) && get(first).end == 4 * SEC && row.move(second, Lane::Music, 3 * SEC, 0),
	      "moving the next song away gives the first its end back");
	CHECK(row.trim(second, 5 * SEC, 0) && get(second).end == 5 * SEC && !row.trim(second, 2 * SEC, 4 * SEC),
	      "a song can be trimmed, but not into the past");
	row.setVolume(fx2, 0.5f);

	std::lock_guard<std::mutex> l(soundMutex);
	sound.assign(7 * RATE, 0);
	std::vector<float> other(sound.size());
	bool songs = true;
	for (size_t i = 0; i < sound.size(); i += 480) {
		float *out[2] = {&sound[i], &other[i]};
		const int64_t t = (int64_t)i * SEC / RATE;
		songs = songs && row.mixInto(t, out, 480, RATE, {1, 1, 0.5f, 1}) == (t >= SEC && t < 5 * SEC);
	}
	const double full = 8000 / 32768.;
	auto at = [&](double s, double hz) { return std::abs(tone((size_t)(s * RATE), hz)) / full; };
	auto is = [&](double s, double hz, double want) { return std::fabs(at(s, hz) - want) < 0.02; };
	CHECK(songs && is(0.9, MUSIC, 0) && is(1.5, MUSIC, 1) && is(2.95, MUSIC, 1) && is(3.1, MUSIC, 1) && is(4.9, MUSIC, 1) &&
		      is(5.1, MUSIC, 0),
	      "one song at a time, each at its moment");
	CHECK(is(1.9, CLIP, 0) && is(2.2, CLIP, 0.5) && is(2.7, CLIP, 0.75) && is(3.2, CLIP, 0.25) && is(3.6, CLIP, 0),
	      "effects add up, with the track's and their own volume");
	{
		Music late(song, RATE, false);
		late.skipTo(1234 * MS);
		std::vector<float> l2(480), r2(480);
		float *out[2] = {l2.data(), r2.data()};
		late.mixInto(out, 480, 1, 1);
		double off = 0;
		for (int i = 0; i < 480; i++)
			off = std::max(off, std::fabs(l2[i] - 8000 / 32768. * sin(2 * M_PI * MUSIC * (i + 1234 * RATE / 1000) / RATE)));
		CHECK(off < 0.001, "a song can be reviewed from any point, to the sample (off by %.4f)", off);
	}
	{
		// One song split twice with its middle moved away, against the same song by hand.
		ClipRow cut;
		const int a = cut.add(song, Lane::Music, SEC, RATE, 0);
		const int64_t s1 = 1700 * MS + 12345, s2 = 2300 * MS + 6789;
		const int b = cut.split(a, s1, RATE, 0), c = cut.split(b, s2, RATE, 0);
		CHECK(b >= 0 && c >= 0 && cut.list().size() == 3 && cut.split(a, SEC + 20 * MS, RATE, 0) < 0 &&
			      cut.split(c, 3 * SEC, RATE, 5 * SEC) < 0,
		      "a song splits, but not at its very edge or once it has gone out");
		auto play = [&](ClipRow &r) {
			std::vector<float> l(size_t(5 * RATE)), right(l.size());
			for (size_t i = 0; i < l.size(); i += 480) {
				float *out[2] = {&l[i], &right[i]};
				r.mixInto((int64_t)i * SEC / RATE, out, 480, RATE, {1, 1, 1, 1});
			}
			return l;
		};
		auto song_ = [&](int64_t t, int64_t origin) { return 8000 / 32768. * sin(2 * M_PI * MUSIC * double(t - origin) / 1e9); };
		const auto whole = play(cut);
		double off = 0;
		for (size_t i = size_t(1.05 * RATE); i < size_t(2.9 * RATE); i++)
			off = std::max(off, std::fabs(whole[i] - song_((int64_t)i * SEC / RATE, SEC)));
		CHECK(off < 0.02, "the parts play on as if it was never split (off by %.4f)", off);

		ClipRow edit;
		const int d = edit.add(song, Lane::Music, SEC, RATE, 0);
		CHECK(edit.trimStart(d, 1500 * MS, 0) && edit.trim(d, 2500 * MS, 0) && edit.list()[0].start == 1500 * MS &&
			      edit.list()[0].end == 2500 * MS && !edit.trimStart(d, 1600 * MS, 2 * SEC),
		      "a song is trimmed at both ends");
		edit.trimStart(d, 0, 0);
		CHECK(edit.list()[0].start == SEC && edit.trimStart(d, 1500 * MS, 0), "and gets its beginning back, no more");
		edit.setFades(d, 400 * MS, 200 * MS);
		const auto faded = play(edit);
		off = 0;
		for (size_t i = size_t(1.4 * RATE); i < size_t(2.6 * RATE); i++) {
			const int64_t t = (int64_t)i * SEC / RATE;
			const double g = std::clamp(std::min(double(t - 1500 * MS) / (400 * MS), double(2500 * MS - t) / (200 * MS)), 0.0, 1.0);
			off = std::max(off, std::fabs(faded[i] - g * song_(t, SEC)));
		}
		CHECK(off < 0.01, "it starts at the right place, fades in and out evenly (off by %.4f)", off);
	}
	row.prune(4 * SEC);
	CHECK(row.list().size() == 1, "sounds long gone are forgotten");
	sound.clear();
}

// The number drawn in a small picture, as in onVideo.
static int64_t numberIn(const SmallPicture &p)
{
	int64_t n = 0;
	for (int b = 0; b < BITS; b++)
		if ((p.rgb565[size_t(p.height * 32 / H) * p.width + (b * 32 + 16) * p.width / W] >> 5 & 63) > 31)
			n |= 1ll << b;
	return n;
}

static int64_t numberIn(const std::vector<uint8_t> &bgrx, int width, int height);

// The second playhead: what the editor hears and sees, away from the stream.
static std::vector<float> heard;
static int64_t heardStart = 0;

static void checkReview(Engine &e, int64_t phoneBeep, int64_t shown)
{
	reviewFrom = (int64_t)os_gettime_ns();
	CHECK(e.playReview(phoneBeep - 300 * MS) == "Desktop Audio", "it is known that desktop audio would record the review");
	Review *r = e.review();
	auto listen = [](void *, obs_source_t *, const audio_data *a, bool) {
		if (heard.empty())
			heardStart = (int64_t)a->timestamp;
		const float *p = (const float *)a->data[0];
		heard.insert(heard.end(), p, p + a->frames);
	};
	for (int only : {-1, (int)HOME, (int)PHONE}) {
		r->pause();
		r->listenTo(only);
		heard.clear();
		obs_source_add_audio_capture_callback(r->speaker(), listen, nullptr);
		e.playReview(phoneBeep - 300 * MS);
		const int64_t early = r->position() - (phoneBeep - 300 * MS);
		os_sleep_ms(650);
		r->pause();
		obs_source_remove_audio_capture_callback(r->speaker(), listen, nullptr);
		std::lock_guard<std::mutex> l(soundMutex);
		std::vector<float> stream = std::move(sound);
		sound = heard;
		// Silence of 150 ms comes first, then the sound from 300 ms before.
		const size_t at = (size_t)(450 * RATE / 1000 + 1000);
		const bool enough = sound.size() > at + 480;
		auto level = [&](int v) { return enough ? std::abs(tone(at, TONE[v])) / LOUD[v] : -1; };
		const bool phone = only != HOME, home = only == HOME;
		const bool good = std::fabs(level(PHONE) - phone) < 0.05 && std::fabs(level(HOME) - home) < 0.05 &&
				  std::fabs(level(GLOBAL_MIC) - (only < 0)) < 0.05 && level(SECRET) < 0.02 &&
				  std::fabs(level(SHARED_MIC) - 1) < 0.05 && early <= 0 && early > -200 * MS;
		CHECK(good, "review plays %s, at the right moment", only < 0 ? "the edit" : only == HOME ? "only home" : "only the phone");
		if (!good)
			printf("  home %.2f phone %.2f mic %.2f shared %.2f, starts %.0f ms early\n", level(HOME), level(PHONE),
			       level(GLOBAL_MIC), level(SHARED_MIC), -early / 1e6);
		sound = std::move(stream);
	}
	reviewTo = (int64_t)os_gettime_ns();
	int wrong = 0;
	for (int track : {HOME, PHONE})
		for (int64_t t : {shown, shown + 400 * MS, shown - 700 * MS}) {
			r->look(track, t);
			SmallPicturePtr p;
			for (int i = 0; i < 300 && !(p = r->seen(track, t)); i++)
				os_sleep_ms(5);
			for (int i = 0; i < 100 && p && std::llabs(p->ts - t) > FRAME; i++) {
				os_sleep_ms(5);
				p = r->seen(track, t);
			}
			if (!p) {
				wrong++;
				continue;
			}
			const uint8_t *px = &p->bgrx[(size_t(p->height / 2) * p->width + p->width / 2) * 4];
			int64_t n = 0;
			for (int b = 0; b < BITS; b++)
				if (p->bgrx[(size_t(p->height * 32 / H) * p->width + (b * 32 + 16) * p->width / W) * 4 + 1] > 128)
					n |= 1ll << b;
			wrong += (px[0] > px[2]) != (track == PHONE) || std::llabs(p->ts - t) > FRAME ||
				 std::llabs(t0 + n * FRAME - p->ts) > FRAME / 2;
		}
	CHECK(wrong == 0, "review shows the exact picture of either camera (%d wrong)", wrong);

	// The red line going past changes nothing for a minute.
	{
		const int64_t gone = e.playhead() - 1500 * MS;
		SmallPicturePtr p;
		r->look(HOME, gone);
		for (int i = 0; i < 300 && !(p = r->seen(HOME, gone)); i++)
			os_sleep_ms(5);
		e.playReview(gone);
		const int64_t at = r->position();
		r->pause();
		CHECK(p && std::llabs(t0 + numberIn(p->bgrx, p->width, p->height) * FRAME - gone) <= FRAME && std::llabs(at - gone) < 200 * MS,
		      "what has just gone out can still be seen sharp and played");
	}

	// Played as the panel does, across a cut to the other camera.
	const int64_t cut = shown - 500 * MS, from = cut - 1500 * MS, began = (int64_t)os_gettime_ns();
	int asked = 0, late = 0;
	int64_t worst = 0;
	for (int64_t t; (t = from + (int64_t)os_gettime_ns() - began) < cut + SEC; asked++) {
		const int track = t < cut ? HOME : PHONE;
		r->comingUp(t < cut ? PHONE : -1, cut);
		r->look(track, t);
		const auto p = r->seen(track, t);
		const int64_t behind = p ? std::llabs(p->ts - t) : 150 * MS;
		if (asked > 30) {
			late += behind > 80 * MS;
			worst = std::max(worst, behind);
		}
		os_sleep_ms(16);
	}
	CHECK(late <= asked / 20, "playing on past a cut keeps the picture moving (%d of %d late, worst %.0f ms)", late, asked, worst / 1e6);
}

static void checkPreviews(Engine &e, int64_t past)
{
	int wrong = 0;
	for (int track : {0, 1})
		for (bool live : {true, false}) {
			const auto p = live ? e.livePicture(track) : e.pictureAt(track, past);
			const int64_t want = live ? (int64_t)os_gettime_ns() : past;
			if (!p) {
				wrong++;
				continue;
			}
			const uint16_t c = p->rgb565[size_t(p->height / 2) * p->width + p->width / 2];
			const bool blue = (c & 31) > (c >> 11);
			const int64_t age = std::llabs(want - p->ts);
			if (blue != (track == 1) || std::llabs(t0 + numberIn(*p) * FRAME - p->ts) > FRAME ||
			    age > (live ? 250 * MS : 200 * MS)) {
				wrong++;
				printf("  preview of %d, live %d: blue %d, %.0f ms off, number off by %.0f ms\n", track, live, blue,
				       age / 1e6, (t0 + numberIn(*p) * FRAME - p->ts) / 1e6);
			}
		}
	CHECK(wrong == 0, "previews show each scene now, and at a moment in the past (%d wrong)", wrong);
	CHECK(!e.pictureAt(0, e.startedAt() - 2 * SEC), "no preview from before the start");
}

static void checkRun(int64_t started, int64_t delay, int64_t c1, int64_t c2, int64_t c3, int64_t c4, int64_t c5,
		     int64_t c6, int64_t clip)
{
	const int64_t half = 250 * MS;
	// A cut lands on the nearest picture. OBS's pictures can shift a few ms
	// against our count when it starts up slowly.
	const int64_t nearest = FRAME / 2;
	size_t early = 0, judged = 0, wrongDelay = 0, jumps = 0, wrongScene = 0, fadeFrames = 0;
	double lastFade = 1.1, midFade = -1;
	bool fadeRises = false;
	const Shot *prev = nullptr;
	for (auto &s : shots) {
		if (s.ts < started + 2 * FRAME)
			continue; // still the live scene: the timeline is not up yet
		if (s.ts < started + delay - FRAME) {
			early += s.blue >= 0;
			continue;
		}
		if (s.ts < started + delay + SEC)
			continue; // the first second fills up from the first keyframe
		judged++;
		const int64_t content = s.ts - delay;
		wrongDelay += std::llabs(t0 + s.number * FRAME - content) > FRAME / 2 + MS;
		if (prev)
			jumps += s.number - prev->number != (s.ts - prev->ts + FRAME / 2) / FRAME;
		prev = &s;
		if (content > c2 - half && content < c2 + half) {
			fadeFrames++;
			fadeRises = fadeRises || s.blue > lastFade + 0.01;
			lastFade = s.blue;
			if (std::llabs(content - c2) <= FRAME / 2)
				midFade = s.blue;
			continue;
		}
		if (std::llabs(content - (c2 - half)) < 2 * FRAME || std::llabs(content - (c2 + half)) < 2 * FRAME)
			continue;
		// Clicks happen between two pictures; either may be the first.
		if (std::llabs(content - c5) <= FRAME || std::llabs(content - c6) <= FRAME)
			continue;
		const bool b = (content >= c1 - nearest && content < c2) || (content >= c3 - nearest && content < c4 - nearest) ||
			       (content >= c5 && content < c6);
		if (b ? s.blue < 0.9 : s.blue > 0.1 || s.blue < 0) {
			wrongScene++;
			auto from = [&](int64_t c) { return (double)(content - c) / MS; };
			printf("  wrong: %.0f%% phone; ms from the cuts: %.1f %.1f %.1f %.1f, clicks: %.1f %.1f\n", s.blue * 100,
			       from(c1), from(c2), from(c3), from(c4), from(c5), from(c6));
		}
	}
	CHECK(early == 0, "nothing shows before the delay has passed (%zu early pictures)", early);
	CHECK(judged > 250, "%zu pictures checked", judged);
	// On a slow PC, OBS repeats a picture it had no time to draw. Each one can
	// show twice: when it is recorded, and when it is played back.
	printf("  OBS itself skipped %u pictures\n", lagged);
	CHECK(wrongDelay <= 2 * lagged, "every picture is exactly %.2f s late (%zu wrong)", delay / 1e9, wrongDelay);
	CHECK(jumps <= 4 * lagged, "no other picture dropped or repeated (%zu)", jumps);
	CHECK(wrongScene == 0, "every cut lands on its exact picture (%zu wrong)", wrongScene);
	// OBS fades in gamma space, so only the middle has a simple value.
	CHECK(fadeFrames >= 13 && !fadeRises && std::fabs(midFade - 0.5) < 0.05 && lastFade < 0.05,
	      "the fade is smooth over %zu pictures and half way at the cut (%.2f)", fadeFrames, midFade);

	std::lock_guard<std::mutex> l(soundMutex);
	auto sampleAt = [&](int64_t ts) { return (int64_t)llrint((double)(ts - soundStart) * RATE / 1e9); };
	// Voices: the beep of the scene on air, at the right moment.
	double leak = 0, worstOnset = 0;
	int beeps = 0, wrongBeep = 0, wrongMic = 0, wrongDesktop = 0, silenced = 0;
	for (int64_t i = sampleAt(started + 100 * MS); i + 480 < std::min<int64_t>(sampleAt(started + delay - 100 * MS), (int64_t)sound.size()); i += 480)
		for (double hz : TONE)
			leak = std::max(leak, std::abs(tone(i, hz)));
	for (int64_t sec = (started - t0) / SEC + 2;; sec++) {
		const int64_t content = t0 + sec * SEC, at = sampleAt(content + delay);
		if (at + RATE / 5 > (int64_t)sound.size())
			break;
		if (std::llabs(content - c2) < 2 * half || std::llabs(content - c3) < SEC / 5 || std::llabs(content - c4) < SEC / 5 ||
		    std::llabs(content - c1) < SEC / 5)
			continue;
		// Mics are heard on every beep, whichever scene is on. Live sound
		// beeps at the same moments, so a leak would make them louder.
		auto level = [&](int voice) { return std::abs(tone(at + 1000, TONE[voice])) / LOUD[voice]; };
		for (int v : {GLOBAL_MIC, SHARED_MIC})
			wrongMic += std::fabs(level(v) - 1) > 0.05;
		if (content < reviewFrom - SEC / 4 || content > reviewTo + SEC) {
			wrongDesktop += std::fabs(level(DESKTOP) - 1) > 0.05;
		} else if (content > reviewFrom && content < reviewTo) {
			wrongDesktop += level(DESKTOP) > 0.02;
			silenced++;
		}
		if (std::llabs(content - c5) < SEC / 5 || std::llabs(content - c6) < SEC / 5)
			continue;
		const bool b = (content >= c1 && content < c2) || (content >= c3 && content < c4) || (content >= c5 && content < c6);
		beeps++;
		const bool off = std::fabs(level(b) - 1) > 0.05 || level(!b) > 0.05 || level(SECRET) > 0.02;
		wrongBeep += off;
		if (off)
			printf("  beep at %.3f s: home %.3f phone %.3f mic %.3f shared %.3f\n", (content - started) / 1e9, level(HOME),
			       level(PHONE), level(GLOBAL_MIC), level(SHARED_MIC));
		// Onset: slide a 1 ms window until the beep appears.
		int64_t on = at - 2400;
		while (on < at + 2400 && std::abs(tone(on, TONE[b], 48)) < 0.12)
			on++;
		worstOnset = std::max(worstOnset, std::fabs((double)(on + 24 - at)) / 48.0);
	}
	CHECK(leak < 0.005, "no sound leaks out ahead of the delay (peak %.4f)", leak);
	CHECK(beeps >= 5 && wrongBeep == 0, "sound follows the cuts (%d beeps, %d wrong)", beeps, wrongBeep);
	CHECK(wrongMic == 0, "a global mic and a mic shared by two scenes are delayed too, once (%d wrong)", wrongMic);
	CHECK(silenced > 0 && wrongDesktop == 0, "desktop audio is left out only while the review plays (%d beeps, %d wrong)", silenced, wrongDesktop);
	CHECK(worstOnset < 5, "sound is within 5 ms of the exact delay (worst %.1f ms)", worstOnset);

	int clipWrong = 0;
	for (int64_t i = 0; i + 480 < (int64_t)sound.size(); i += 480) {
		const int64_t in = i - sampleAt(clip + delay); // samples into the sound
		if (std::llabs(in) < 960 || std::llabs(in - RATE) < 960)
			continue;
		const double v = std::abs(tone(i, CLIP));
		clipWrong += in > 0 && in < RATE ? std::fabs(v - 0.122) > 0.01 : v > 0.005;
	}
	CHECK(clipWrong == 0, "a dropped sound plays once, at its moment, straight through a cut (%d wrong)", clipWrong);

	// Music: one steady tone. A skip or repeat of a single sample would turn
	// its phase by 37 degrees.
	double worstPhase = 0, lo = 9, hi = 0;
	const size_t from = (size_t)std::max<int64_t>(sampleAt(started + SEC), 0);
	const auto ref = tone(from, MUSIC);
	for (size_t i = from; i + 480 < sound.size() - RATE / 5; i += 480) {
		const auto m = tone(i, MUSIC);
		worstPhase = std::max(worstPhase, std::fabs(std::arg(m / ref)) * 180 / M_PI);
		lo = std::min(lo, std::abs(m));
		hi = std::max(hi, std::abs(m));
	}
	CHECK(worstPhase < 5, "music never skips a sample across cuts and loops (phase moved %.2f deg)", worstPhase);
	// Beeps that start part way into a window smear a little into this tone.
	CHECK(hi - lo < 0.02, "music volume is steady (%.3f to %.3f)", lo, hi);
}

// The number drawn in a full-size picture, as in onVideo.
static int64_t numberIn(const std::vector<uint8_t> &bgrx, int width, int height)
{
	int64_t n = 0;
	for (int b = 0; b < BITS; b++)
		if (bgrx[(size_t(height * 32 / H) * width + (b * 32 + 16) * width / W) * 4 + 1] > 128)
			n |= 1ll << b;
	return n;
}

// Saves what just went out, then puts that video on the timeline twice.
static void checkVideos(Engine &e, const video_scale_info &conv)
{
	const char *file = "timeline-test-clip.mp4";
	const int64_t pressed = e.playhead(), length = e.saveClip(file, 3 * SEC);
	std::vector<FilePicture> pictures;
	{
		VideoReader r(file, W, H);
		FilePicture p;
		while (r.ok() && r.next(p))
			pictures.push_back(p);
	}
	CHECK(hasVideo(file) && !hasVideo("timeline-test-music.wav") && pictures.size() > 60, "a clip is saved (%.2f s, %zu pictures)",
	      length / 1e9, pictures.size());
	if (pictures.empty())
		return;
	auto number = [&](size_t i) { return numberIn(pictures[i].bgrx, W, H); };
	size_t gaps = 0;
	for (size_t i = 1; i < pictures.size(); i++)
		gaps += number(i) != number(i - 1) + (pictures[i].ts - pictures[i - 1].ts + FRAME / 2) / FRAME;
	const double ends = (pressed - (t0 + number(pictures.size() - 1) * FRAME)) / 1e6;
	const double starts = (pressed - (t0 + number(0) * FRAME)) / 1e6;
	CHECK(gaps <= 2 * obs_get_lagged_frames() && ends > -50 && ends < 700 && starts > 2900 && starts < 4800,
	      "it ends at the red line (%.0f ms before) and starts 3 s earlier (%.0f ms before), %zu gaps", ends, starts, gaps);

	Music clipSound(file, RATE, false);
	std::vector<float> heardIn(size_t(length * RATE / SEC) / 480 * 480), other(heardIn.size());
	for (size_t i = 0; i < heardIn.size(); i += 480) {
		float *out[2] = {&heardIn[i], &other[i]};
		clipSound.mixInto(out, 480, 1, 1);
	}
	// In a clip, as live, a beep starts with every 30th picture.
	int64_t beepAt = NONE;
	for (size_t i = 5; i < pictures.size() && beepAt == NONE; i++)
		if (number(i) % FPS == 0)
			beepAt = pictures[i].ts;
	{
		std::lock_guard<std::mutex> l(soundMutex);
		sound = heardIn;
		size_t on = size_t((beepAt - 100 * MS) * RATE / SEC);
		while (on + 48 < sound.size() && std::abs(tone(on, TONE[GLOBAL_MIC], 48)) < LOUD[GLOBAL_MIC] / 2)
			on++;
		const double off = (on + 24) * 1000. / RATE - beepAt / 1e6;
		CHECK(std::fabs(off) < 40, "picture and sound of a clip belong together (%.1f ms apart)", off);
	}

	// So that its beeps fall between the live ones.
	int64_t at = e.playhead() + 1500 * MS;
	at += (SEC / 2 - (at + beepAt - t0) % SEC + SEC) % SEC;
	at = t0 + (at - t0 + FRAME / 2) / FRAME * FRAME;
	CHECK(e.addClip(file, Lane::Video, at) >= 0 && e.addClip("timeline-test-music.wav", Lane::Video, at + 60 * SEC) < 0,
	      "drop the clip on the timeline; a song isn't a video");
	const int64_t full = e.clips().list().back().full, again = at + full;
	const int second = e.addClip(file, Lane::Video, again);
	e.clips().setKeepLive(second, true);
	CHECK(std::llabs(full - length) < 100 * MS, "it is as long as the file (%.2f s)", full / 1e9);
	Review *r = e.review();
	SmallPicturePtr seen;
	for (int i = 0; i < 200 && !seen; i++) {
		r->lookAtFile(1000, at + SEC, file, at);
		os_sleep_ms(10);
		seen = r->seen(1000, at + SEC);
	}
	CHECK(seen && std::llabs(numberIn(seen->bgrx, seen->width, seen->height) - number(0) - FPS) <= 1,
	      "the big preview shows the video before it goes out");

	shots.clear();
	{
		std::lock_guard<std::mutex> l(soundMutex);
		sound.clear();
	}
	const uint32_t laggedBefore = obs_get_lagged_frames();
	obs_add_raw_video_callback(&conv, onVideo, nullptr);
	audio_output_connect(obs_get_audio(), 0, nullptr, onAudio, nullptr);
	while (e.playhead() < again + full + 1500 * MS)
		os_sleep_ms(20);
	obs_remove_raw_video_callback(onVideo, nullptr);
	audio_output_disconnect(obs_get_audio(), 0, onAudio, nullptr);

	size_t judged = 0, wrong = 0;
	for (auto &s : shots) {
		const int64_t t = s.ts - e.delay();
		if (std::llabs(t - at) < 3 * FRAME || std::llabs(t - again) < 3 * FRAME || std::llabs(t - again - full) < 3 * FRAME)
			continue;
		const bool video = t > at && t < again + full;
		const int64_t in = t - (t < again ? at : again);
		const int64_t want = video ? number(0) + (in + FRAME / 2) / FRAME : (t - t0 + FRAME / 2) / FRAME;
		judged++;
		wrong += std::llabs(s.number - want) > (video ? 1 : 0);
	}
	CHECK(judged > 200 && wrong <= 2 * (obs_get_lagged_frames() - laggedBefore),
	      "a video covers the cameras from its first picture to its last (%zu pictures, %zu wrong)", judged, wrong);

	std::lock_guard<std::mutex> l(soundMutex);
	auto level = [&](int64_t t) {
		const int64_t i = (int64_t)llrint((double)(t + e.delay() - soundStart) * RATE / 1e9) + 1500;
		return i < 0 || i + 480 > (int64_t)sound.size() ? -1. : std::abs(tone((size_t)i, TONE[GLOBAL_MIC])) / LOUD[GLOBAL_MIC];
	};
	int bad = 0, beeps = 0;
	auto expect = [&](int64_t t, double want, const char *what) {
		for (int64_t edge : {at, again, again + full})
			if (std::llabs(t - edge) < 200 * MS)
				return;
		const double v = level(t);
		if (v < 0)
			return;
		beeps++;
		if (std::fabs(v - want) > 0.1) {
			bad++;
			printf("  %s at %.2f s: %.2f instead of %.0f\n", what, (t - at) / 1e9, v, want);
		}
	};
	for (int64_t t = t0 + ((at - t0) / SEC - 1) * SEC; t < again + full + SEC; t += SEC)
		expect(t, t < at || t > again ? 1 : 0, "live beep");
	for (int64_t start : {at, again})
		for (int64_t in = beepAt; in < full - 200 * MS; in += SEC)
			expect(start + in, 1, "beep in the video");
	CHECK(beeps >= 8 && bad == 0, "its sound replaces live sound, or plays with it if asked to (%d beeps, %d wrong)", beeps, bad);
}

// Moves a second and a half of the phone 2.5 s later, while the edit runs on.
static void checkFootage(Engine &e, const video_scale_info &conv)
{
	const int64_t by = 2500 * MS, c1 = t0 + (e.playhead() + 1200 * MS - t0) / FRAME * FRAME, c2 = c1 + 45 * FRAME;
	auto phone = [&] {
		for (auto &b : e.edl().blocks(c1 - SEC, c2 + SEC))
			if (b.track == PHONE)
				return b;
		return Block{0, 0, -1, false};
	};
	Cut cut;
	cut.track = PHONE;
	CHECK(e.edl().setRange(c1, c2, cut, e.lockedUntil()) && phone().start == c1 && phone().end == c2, "put the phone on for 1.5 s");
	CHECK(e.moveBlock(phone(), by) && phone().track < 0, "drag it away: the other camera fills its place");
	CHECK(e.putBack(e.clips().list().back().id) && phone().start == c1 && phone().end == c2, "put it back where it was");
	{
		// In two pieces: the second one leaves what happened to the first one's place alone.
		CHECK(e.moveBlock(phone(), by), "move it again, to split it");
		const int one = e.clips().list().back().id, two = e.splitClip(one, c1 + by + SEC);
		CHECK(two >= 0 && e.putBack(one) && phone().start == c1 && std::llabs(phone().end - c1 - SEC) < MS, "put back only the first piece");
		Cut home;
		home.track = HOME;
		CHECK(e.edl().setRange(c1, c1 + SEC, home, e.lockedUntil()) && e.putBack(two) && std::llabs(phone().start - c1 - SEC) < MS &&
			      phone().end == c2,
		      "then the second, on its own");
		e.edl().setRange(c1, c2, cut, e.lockedUntil());
	}
	CHECK(e.moveBlock(phone(), by), "and drag it away again");
	CHECK(e.addFootage(PHONE, e.playhead() - 60 * SEC, e.playhead(), e.liveEdge()) < 0, "footage no longer in memory is refused");
	Review *r = e.review();
	const ClipInfo moved = e.clips().list().back();
	SmallPicturePtr seen;
	for (int i = 0; i < 100 && !seen; i++) {
		r->lookAtFile(1001, c1 + by + SEC / 2, moved.media(), moved.origin());
		os_sleep_ms(5);
		seen = r->seen(1001, c1 + by + SEC / 2);
	}
	CHECK(seen && std::llabs(t0 + numberIn(seen->bgrx, seen->width, seen->height) * FRAME - c1 - SEC / 2) <= FRAME,
	      "the big preview shows it in its new place");

	shots.clear();
	{
		std::lock_guard<std::mutex> l(soundMutex);
		sound.clear();
	}
	const uint32_t laggedBefore = obs_get_lagged_frames();
	obs_add_raw_video_callback(&conv, onVideo, nullptr);
	audio_output_connect(obs_get_audio(), 0, nullptr, onAudio, nullptr);
	while (e.playhead() < c2 + by + SEC)
		os_sleep_ms(20);
	obs_remove_raw_video_callback(onVideo, nullptr);
	audio_output_disconnect(obs_get_audio(), 0, onAudio, nullptr);

	size_t judged = 0, wrong = 0;
	for (auto &s : shots) {
		const int64_t t = s.ts - e.delay();
		if (std::llabs(t - c1 - by) < 2 * FRAME || std::llabs(t - c2 - by) < 2 * FRAME)
			continue;
		const bool there = t > c1 + by && t < c2 + by;
		judged++;
		const bool bad = std::llabs(t0 + s.number * FRAME - (there ? t - by : t)) > FRAME || (there ? s.blue < 0.9 : s.blue > 0.1);
		wrong += bad;
		if (bad && wrong < 5)
			printf("  wrong at %.2f s: %.0f%% phone, %.0f ms off\n", (t - c1) / 1e9, s.blue * 100,
			       (t0 + s.number * FRAME - t) / 1e6);
	}
	CHECK(judged > 100 && wrong <= 2 * (obs_get_lagged_frames() - laggedBefore),
	      "moved footage goes out in its new place, to the picture (%zu pictures, %zu wrong)", judged, wrong);

	std::lock_guard<std::mutex> l(soundMutex);
	int beeps = 0, bad = 0;
	for (int64_t half = 2 * ((c1 - t0) / SEC); half * SEC / 2 + t0 < c2 + by + SEC; half++) {
		const int64_t t = t0 + half * SEC / 2, at = (int64_t)llrint((double)(t + e.delay() - soundStart) * RATE / 1e9) + 1000;
		if (at < 0 || at + 480 > (int64_t)sound.size() || std::llabs(t - c1 - by) < 150 * MS || std::llabs(t - c2 - by) < 150 * MS)
			continue;
		const bool there = t > c1 + by && t < c2 + by, whole = half % 2 == 0;
		const double home = whole && !there, away = !whole && there;
		auto level = [&](int v) { return std::abs(tone((size_t)at, TONE[v])) / LOUD[v]; };
		beeps++;
		const bool off = std::fabs(level(HOME) - home) > 0.05 || std::fabs(level(PHONE) - away) > 0.05 ||
				 std::fabs(level(GLOBAL_MIC) - std::max(home, away)) > 0.05;
		bad += off;
		if (off)
			printf("  sound at %.2f s: home %.2f phone %.2f mic %.2f\n", (t - c1) / 1e9, level(HOME), level(PHONE), level(GLOBAL_MIC));
	}
	CHECK(beeps >= 6 && bad == 0, "its own sound comes along and replaces live sound (%d moments, %d wrong)", beeps, bad);
}

static std::string dataDir(const std::string &prefix, const std::string &module)
{
	for (const std::string &dir : {prefix + "/share/obs/obs-modules/core/" + module, prefix + "/core/" + module + "/data"})
		if (os_file_exists(dir.c_str()))
			return dir;
	return "";
}

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0); // Windows has no line buffering
	const std::string prefix = argc > 1 ? argv[1] : "/usr";
	const int rounds = argc > 2 ? atoi(argv[2]) : 2;
	const long leaksBefore = bnum_allocs();
	base_set_log_handler(
		[](int level, const char *fmt, va_list args, void *) {
			char b[2048];
			vsnprintf(b, sizeof b, fmt, args);
			if (level <= LOG_WARNING || strstr(b, "[timeline]"))
				printf("  obs: %s\n", b);
		},
		nullptr);
#ifndef _WIN32
	obs_set_nix_platform(OBS_NIX_PLATFORM_X11_EGL);
	obs_set_nix_platform_display(XOpenDisplay(nullptr));
#endif
	if (!obs_startup("en-US", nullptr, nullptr))
		return 2;
	for (const char *dir : {"/share/obs/libobs/", "/data/libobs/"})
		if (os_file_exists((prefix + dir).c_str()))
			obs_add_data_path((prefix + dir).c_str());
	obs_video_info ovi = {};
	ovi.graphics_module = GRAPHICS;
	ovi.fps_num = FPS;
	ovi.fps_den = 1;
	ovi.base_width = ovi.output_width = W;
	ovi.base_height = ovi.output_height = H;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.gpu_conversion = true;
	ovi.scale_type = OBS_SCALE_BICUBIC;
	obs_audio_info oai = {RATE, SPEAKERS_STEREO};
	if (obs_reset_video(&ovi) != OBS_VIDEO_SUCCESS || !obs_reset_audio(&oai)) {
		printf("OBS could not start video or audio\n");
		return 2;
	}
	for (const char *m : {"obs-transitions", "obs-x264", "obs-ffmpeg"}) {
		obs_module_t *mod = nullptr;
		bool loaded = false;
		for (const std::string &dir : {prefix + "/lib/obs-modules/core/", prefix + "/core/" + m + "/"}) {
			const std::string bin = dir + m + EXT;
			if (!loaded && os_file_exists(bin.c_str()))
				loaded = obs_open_module(&mod, bin.c_str(), dataDir(prefix, m).c_str()) == MODULE_SUCCESS &&
					 obs_init_module(mod);
		}
		if (!loaded) {
			printf("could not load %s\n", m);
			return 2;
		}
	}
	if (rounds < 0) { // just load the built plugin the way OBS does
		obs_module_t *mod = nullptr;
		CHECK(argc > 3 && obs_open_module(&mod, argv[3], "") == MODULE_SUCCESS && obs_init_module(mod), "plugin loads");
		CHECK(obs_source_get_display_name("timeline_program") != nullptr, "the Timeline source is there");
		obs_shutdown();
		printf("bare OBS leaves %ld blocks\n", bnum_allocs() - leaksBefore);
		return failures != 0;
	}
	registerTrackTypes();
	registerProgramType();
	registerCam();
	t0 = (int64_t)obs_get_video_frame_time();

	obs_source_t *shared = mic("Shared mic", SHARED_MIC);
	obs_scene_t *a = camScene("At home", HOME, shared), *b = camScene("IRL phone", PHONE, shared),
		    *secret = camScene("Not recorded", SECRET);
	obs_source_t *global = mic("Mic/Aux", GLOBAL_MIC);
	obs_set_output_source(3, global);
	obs_source_t *desktop = mic("Desktop Audio", DESKTOP, "test_output_capture");
	obs_set_output_source(1, desktop);
	// As the OBS window does: a private transition shows the scenes.
	obs_source_t *live = obs_source_create_private("fade_transition", "Fade", nullptr);
	obs_transition_set(live, obs_scene_get_source(a));
	obs_set_output_source(0, live);
	Engine &e = Engine::get();
	auto click = [&](obs_scene_t *s) {
		obs_transition_start(live, OBS_TRANSITION_MODE_AUTO, 300, obs_scene_get_source(s));
		const int64_t now = (int64_t)os_gettime_ns();
		return e.edl().blocks(now - SEC, now + SEC).back().start; // where the cut went
	};

	const char *song = "timeline-test-music.wav";
	const char *jingle = "timeline-test-sound.wav";
	writeTone(song, MUSIC, 3); // loops seamlessly
	writeTone(jingle, CLIP, 1);
	CHECK(!e.setMusic("/nonexistent.mp3"), "a missing music file is refused");
	checkClips(song, jingle);
	std::string error;
	EngineSettings es;
	es.delay = (argc > 3 ? atoi(argv[3]) : 5) * SEC;
	es.encoder = "obs_x264";
	es.bitrateKbps = 4000;
	video_scale_info conv = {VIDEO_FORMAT_BGRA, W, H, VIDEO_RANGE_FULL, VIDEO_CS_SRGB};

	for (int round = 1; round <= rounds; round++) {
		printf("round %d\n", round);
		shots.clear();
		sound.clear();
		obs_add_raw_video_callback(&conv, onVideo, nullptr);
		audio_output_connect(obs_get_audio(), 0, nullptr, onAudio, nullptr);
		CHECK(e.setMusic(song), "music loads");
		const bool ok = e.start({obs_scene_get_source(a), obs_scene_get_source(b)}, es, error);
		CHECK(ok, "starts%s", ok ? "" : error.c_str());
		if (!ok)
			break;
		const int64_t started = (int64_t)os_gettime_ns();
		const uint32_t laggedBefore = obs_get_lagged_frames();
		auto onFrame = [&](int64_t after) { return t0 + (started + after - t0) / FRAME * FRAME; };
		const int64_t c1 = onFrame(4 * SEC), c2 = onFrame(6300 * MS), c3 = onFrame(9 * SEC), c4 = onFrame(9200 * MS);
		os_sleep_ms(7000);
		// Edits to time that is already recorded but not out yet.
		CHECK(e.cutAt(c1, 1, "", 0), "cut to the phone, 3 s in the past");
		CHECK(e.cutAt(onFrame(6 * SEC), 0, "fade_transition", 500 * MS), "fade back home");
		const int64_t clip = c1 - 300 * MS;
		CHECK(e.addClip(jingle, Lane::Effects, clip - SEC / 2) >= 0 && e.clips().move(e.clips().list()[0].id, Lane::Effects, clip, e.lockedUntil()), "drop a sound, then drag it");
		CHECK(e.addClip(jingle, Lane::Effects, e.playhead()) < 0 && e.addClip("/nonexistent.mp3", Lane::Music, e.liveEdge()) < 0, "a sound too late or missing is refused");
		CHECK(e.edl().moveCut(onFrame(6 * SEC), c2, e.lockedUntil()), "drag that fade 0.3 s later");
		CHECK(!e.cutAt(e.playhead() + 100 * MS, 1, "", 0), "too close to going out is refused");
		CHECK(!e.cutAt(e.liveEdge(), 7, "", 0), "a scene that doesn't exist is refused");
		os_sleep_ms(3000);
		CHECK(e.cutAt(c3, 1, "", 0) && e.cutAt(c4, 0, "", 0), "a block only 0.2 s long");
		const int64_t c5 = click(b);
		CHECK(e.takeMissedScene().empty(), "clicking the phone scene in OBS");
		os_sleep_ms(1100);
		click(secret);
		CHECK(e.takeMissedScene() == "Not recorded", "clicking a scene that isn't recorded says so");
		os_sleep_ms(1100);
		const int64_t c6 = click(a);
		checkPreviews(e, c3);
		// A whole second while the phone is on air.
		checkReview(e, t0 + ((c5 - t0) / SEC + 1) * SEC, c6 - SEC);
		os_sleep_ms((uint32_t)(es.delay / MS) + 2500);
		const auto names = e.soundEverywhere();
		CHECK(names.size() == 2 && names[0] == "Desktop Audio" && names[1] == "Mic/Aux", "the global mic and desktop audio are listed");
		for (auto &t : e.tracks())
			printf("  %s holds %.1f MB for %.0f s\n", t.name.c_str(), t.bytes / 1e6, es.delay / 1e9);
		obs_remove_raw_video_callback(onVideo, nullptr);
		audio_output_disconnect(obs_get_audio(), 0, onAudio, nullptr);
		lagged = obs_get_lagged_frames() - laggedBefore;
		checkRun(started, e.delay(), c1, c2, c3, c4, c5, c6, clip);
		checkVideos(e, conv);
		checkFootage(e, conv);
		e.stop();
		os_sleep_ms(300);
	}

	e.setMusic("");
	obs_set_output_source(0, nullptr);
	obs_set_output_source(3, nullptr);
	obs_set_output_source(1, nullptr);
	obs_transition_clear(live);
	for (auto *s : {live, global, shared, desktop})
		obs_source_release(s);
	for (auto *s : {secret, a, b}) {
		obs_source_remove(obs_scene_get_source(s)); // as OBS does on exit
		obs_scene_release(s);
	}
	obs_shutdown();
	// OBS itself leaves 2 blocks behind when it starts and stops with no plugin.
	CHECK(bnum_allocs() - leaksBefore <= 2, "no memory leaked (%ld blocks, OBS alone leaves 2)", bnum_allocs() - leaksBefore);
	printf(failures ? "\n%d checks FAILED\n" : "\nall OBS tests passed\n", failures);
	return failures != 0;
}
