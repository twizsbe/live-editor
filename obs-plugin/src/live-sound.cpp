#include "live-sound.hpp"
#include <cstring>

namespace tl {

namespace {

using Sources = std::vector<obs_source_t *>; // each one holds a reference

bool has(const Sources &list, obs_source_t *s)
{
	return std::find(list.begin(), list.end(), s) != list.end();
}

void addIfSound(Sources &list, obs_source_t *s)
{
	const uint32_t flags = obs_source_get_output_flags(s);
	if (!(flags & OBS_SOURCE_AUDIO) || (flags & OBS_SOURCE_COMPOSITE) || has(list, s))
		return;
	if (obs_source_t *ref = obs_source_get_ref(s))
		list.push_back(ref);
}

// Every source that makes sound itself, inside `root` or `root` itself.
void findSound(Sources &list, obs_source_t *root)
{
	addIfSound(list, root);
	obs_source_enum_active_tree(
		root,
		[](obs_source_t *, obs_source_t *child, void *param) { addIfSound(*static_cast<Sources *>(param), child); },
		&list);
}

void release(Sources &list)
{
	for (auto *s : list)
		obs_source_release(s);
	list.clear();
}

// Adds up this tick's sound of `sources`, leaving out `except`.
void record(PcmRing &ring, const Sources &sources, const Sources &except, uint32_t rate)
{
	auto ready = [&](obs_source_t *s) {
		return !has(except, s) && !obs_source_audio_pending(s) && obs_source_get_audio_timestamp(s);
	};
	uint64_t start = UINT64_MAX;
	for (auto *s : sources)
		if (ready(s))
			start = std::min(start, obs_source_get_audio_timestamp(s));
	if (start == UINT64_MAX)
		return;
	float sum[2][AUDIO_OUTPUT_FRAMES] = {};
	for (auto *s : sources) {
		if (!ready(s))
			continue;
		// A source that has only just started begins part way in.
		const uint64_t late = obs_source_get_audio_timestamp(s) - start;
		const size_t skip = (size_t)std::min<uint64_t>((late * rate + 500000000) / 1000000000, AUDIO_OUTPUT_FRAMES);
		obs_source_audio_mix mix;
		obs_source_get_audio_mix(s, &mix);
		for (int ch = 0; ch < 2; ch++) {
			const float *in = mix.output[0].data[ch] ? mix.output[0].data[ch] : mix.output[0].data[0];
			for (size_t i = skip; in && i < AUDIO_OUTPUT_FRAMES; i++)
				sum[ch][i] += in[i - skip];
		}
	}
	const float *planes[2] = {sum[0], sum[1]};
	ring.push((int64_t)start, planes, AUDIO_OUTPUT_FRAMES);
}

void blank(obs_source_t *s, size_t channels)
{
	if (!(obs_source_get_output_flags(s) & (OBS_SOURCE_AUDIO | OBS_SOURCE_COMPOSITE)) &&
	    obs_source_get_type(s) != OBS_SOURCE_TYPE_TRANSITION)
		return;
	obs_source_audio_mix mix;
	obs_source_get_audio_mix(s, &mix);
	for (auto &m : mix.output)
		for (size_t ch = 0; ch < channels; ch++)
			if (m.data[ch])
				memset(m.data[ch], 0, AUDIO_OUTPUT_FRAMES * sizeof(float));
}

} // namespace

LiveSound::LiveSound(uint32_t ownChannel)
	: ownChannel_(ownChannel), everywhere_(audio_output_get_sample_rate(obs_get_audio()), 2)
{
}

void LiveSound::collect(const std::vector<Scene> &scenes, int64_t dropBefore,
			const std::function<bool(obs_source_t *)> &leaveOut)
{
	const uint32_t rate = audio_output_get_sample_rate(obs_get_audio());
	const size_t channels = audio_output_get_channels(obs_get_audio());

	// Channel 0 is the scene picked in OBS; the rest are heard everywhere.
	Sources roots, global, live;
	for (uint32_t i = 0; i < MAX_CHANNELS; i++) {
		obs_source_t *s = i == ownChannel_ ? nullptr : obs_get_output_source(i);
		if (!s)
			continue;
		roots.push_back(s);
		findSound(i == 0 ? live : global, s);
	}
	Sources skipped; // borrowed from `global`
	for (auto *s : global)
		if (leaveOut && leaveOut(s))
			skipped.push_back(s);
	record(everywhere_, global, skipped, rate);
	everywhere_.dropBefore(dropBefore);

	for (auto &scene : scenes) {
		Sources own;
		findSound(own, scene.source);
		// A mic that is also set up globally would be heard twice.
		Sources except = global;
		for (auto *s : own)
			if (leaveOut && leaveOut(s))
				except.push_back(s);
		record(*scene.sound, own, except, rate);
		scene.sound->dropBefore(dropBefore);
		for (auto *s : own)
			addIfSound(live, s);
		release(own);
	}

	for (auto *list : {&roots, &global, &live})
		for (auto *s : *list)
			blank(s, channels);

	std::vector<std::string> names;
	for (auto *s : global)
		names.push_back(obs_source_get_name(s));
	{
		std::lock_guard<std::mutex> l(mutex_);
		names_.swap(names);
	}
	for (auto *list : {&roots, &global, &live})
		release(*list);
}

std::vector<std::string> LiveSound::everywhereNames() const
{
	std::lock_guard<std::mutex> l(mutex_);
	return names_;
}

} // namespace tl
