#include "previews.hpp"
#include "edl.hpp"
#include <algorithm>
#include <cstdlib>
#include <graphics/vec4.h>

namespace tl {

constexpr int WIDTH = 640; // live; half of it for looking back
constexpr int64_t LIVE_EVERY = 66 * MS;  // 15 a second for the live picture
constexpr int64_t KEEP_EVERY = 250 * MS; // 4 a second for looking back

Previews::Previews(std::vector<obs_source_t *> scenes, int64_t delay) : delay_(delay)
{
	obs_video_info ovi;
	if (!obs_get_video_info(&ovi))
		return;
	width_ = WIDTH;
	height_ = std::max(2, (int)((int64_t)WIDTH * ovi.base_height / ovi.base_width) & ~3);
	for (auto *s : scenes) {
		Shot shot;
		shot.scene = s;
		shots_.push_back(shot);
	}
	obs_add_main_rendered_callback(onRendered, this);
}

static SmallPicturePtr halved(const SmallPicture &p)
{
	auto half = std::make_shared<SmallPicture>();
	half->ts = p.ts;
	half->width = p.width / 2;
	half->height = p.height / 2;
	half->rgb565.reserve(size_t(half->width) * half->height);
	for (int y = 0; y < half->height; y++)
		for (int x = 0; x < half->width; x++)
			half->rgb565.push_back(p.rgb565[size_t(y) * 2 * p.width + x * 2]);
	return half;
}

Previews::~Previews()
{
	obs_remove_main_rendered_callback(onRendered, this);
	obs_enter_graphics();
	for (auto &s : shots_) {
		gs_texrender_destroy(s.render);
		gs_stagesurface_destroy(s.stage);
	}
	obs_leave_graphics();
}

void Previews::onRendered(void *self)
{
	static_cast<Previews *>(self)->take();
}

// Graphics thread. A picture drawn now is read back on the next one, when the
// graphics card has finished it, so OBS never has to wait for it.
void Previews::take()
{
	const int64_t now = (int64_t)obs_get_video_frame_time();
	for (auto &s : shots_)
		if (s.stagedTs && s.stagedTs != now)
			readBack(s);
	if (now - lastTaken_ < LIVE_EVERY)
		return;
	lastTaken_ = now;
	for (auto &s : shots_)
		draw(s, now);
}

void Previews::draw(Shot &s, int64_t ts)
{
	const uint32_t cx = obs_source_get_width(s.scene), cy = obs_source_get_height(s.scene);
	if (!cx || !cy)
		return;
	if (!s.render)
		s.render = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	if (!s.stage)
		s.stage = gs_stagesurface_create(width_, height_, GS_BGRA);
	gs_texrender_reset(s.render);
	if (!gs_texrender_begin(s.render, width_, height_))
		return;
	vec4 black;
	vec4_zero(&black);
	gs_clear(GS_CLEAR_COLOR, &black, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_video_render(s.scene);
	gs_blend_state_pop();
	gs_texrender_end(s.render);
	gs_stage_texture(s.stage, gs_texrender_get_texture(s.render));
	s.stagedTs = ts;
}

void Previews::readBack(Shot &s)
{
	uint8_t *data;
	uint32_t stride;
	auto pic = std::make_shared<SmallPicture>();
	pic->ts = s.stagedTs;
	s.stagedTs = 0;
	if (!gs_stagesurface_map(s.stage, &data, &stride))
		return;
	pic->width = width_;
	pic->height = height_;
	pic->rgb565.resize(size_t(width_) * height_);
	for (int y = 0; y < height_; y++) {
		const uint8_t *in = data + size_t(y) * stride;
		uint16_t *out = pic->rgb565.data() + size_t(y) * width_;
		for (int x = 0; x < width_; x++, in += 4)
			out[x] = uint16_t((in[2] >> 3) << 11 | (in[1] >> 2) << 5 | in[0] >> 3);
	}
	gs_stagesurface_unmap(s.stage);

	std::lock_guard<std::mutex> l(mutex_);
	s.live = pic;
	if (s.recent.empty() || pic->ts - s.recent.back()->ts >= KEEP_EVERY)
		s.recent.push_back(halved(*pic));
	while (s.recent.front()->ts < pic->ts - delay_) {
		if (s.old.empty() || s.recent.front()->ts - s.old.back()->ts >= SEC)
			s.old.push_back(s.recent.front());
		s.recent.pop_front();
	}
	while (!s.old.empty() && s.old.front()->ts < pic->ts - delay_ * 5 / 2)
		s.old.pop_front();
}

SmallPicturePtr Previews::live(size_t scene) const
{
	std::lock_guard<std::mutex> l(mutex_);
	return scene < shots_.size() ? shots_[scene].live : nullptr;
}

SmallPicturePtr Previews::at(size_t scene, int64_t t) const
{
	std::lock_guard<std::mutex> l(mutex_);
	if (scene >= shots_.size())
		return nullptr;
	const Shot &s = shots_[scene];
	const auto &past = !s.old.empty() && t <= s.old.back()->ts ? s.old : s.recent;
	auto it = std::lower_bound(past.begin(), past.end(), t,
				   [](const SmallPicturePtr &p, int64_t v) { return p->ts < v; });
	if (it == past.end() || (it != past.begin() && t - (*std::prev(it))->ts < (*it)->ts - t)) {
		if (it == past.begin())
			return nullptr;
		--it;
	}
	return std::llabs((*it)->ts - t) < SEC ? *it : nullptr;
}

size_t Previews::bytes() const
{
	std::lock_guard<std::mutex> l(mutex_);
	size_t n = 0;
	for (auto &s : shots_)
		n += (s.recent.size() + s.old.size()) * size_t(width_) * height_ / 4 * sizeof(uint16_t);
	return n;
}

} // namespace tl
