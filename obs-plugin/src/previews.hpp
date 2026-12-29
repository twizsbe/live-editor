// Small pictures of every scene, live and for as far back as the timeline
// goes, so you can see what each camera had at any moment before cutting to it.
#pragma once
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <obs-module.h>
#include <vector>

namespace tl {

struct SmallPicture {
	int64_t ts = 0;
	int width = 0, height = 0;
	std::vector<uint16_t> rgb565;
	std::vector<uint8_t> bgrx; // instead of rgb565, for the full-size picture
};
using SmallPicturePtr = std::shared_ptr<const SmallPicture>;

class Previews {
public:
	// `scenes` must outlive this. Keeps all pictures for `delay`, then one a
	// second for as long as the timeline can still show them.
	Previews(std::vector<obs_source_t *> scenes, int64_t delay);
	~Previews();
	Previews(const Previews &) = delete;
	Previews &operator=(const Previews &) = delete;

	SmallPicturePtr live(size_t scene) const;
	// The picture nearest to moment t; null if nothing was recorded there.
	SmallPicturePtr at(size_t scene, int64_t t) const;
	size_t bytes() const;

private:
	struct Shot {
		obs_source_t *scene;
		gs_texrender_t *render = nullptr;
		gs_stagesurf_t *stage = nullptr;
		int64_t stagedTs = 0; // 0 = nothing waiting to be read back
		SmallPicturePtr live;
		std::deque<SmallPicturePtr> recent, old;
	};
	static void onRendered(void *self);
	void take();
	void readBack(Shot &s);
	void draw(Shot &s, int64_t ts);

	const int64_t delay_;
	int width_ = 0, height_ = 0;
	int64_t lastTaken_ = 0;
	mutable std::mutex mutex_; // guards the pictures
	std::vector<Shot> shots_;
};

} // namespace tl
