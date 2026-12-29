#include "engine.hpp"
#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-timeline", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Edit your live stream on a timeline, a few minutes behind live";
}

bool obs_module_load(void)
{
	// Older versions don't mix the sound of scenes that are off air, so the
	// recording would be silent.
	if (obs_get_version() < MAKE_SEMANTIC_VERSION(33, 0, 0)) {
		blog(LOG_ERROR, "[timeline] needs OBS 33 or newer, this is %s", obs_get_version_string());
		return false;
	}
	tl::registerTrackTypes();
	tl::registerProgramType();
	return true;
}

void obs_module_unload(void)
{
	tl::Engine::get().stop();
}
