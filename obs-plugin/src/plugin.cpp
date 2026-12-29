#include "dock.hpp"
#include "engine.hpp"
#include "widgets.hpp"
#include <obs-frontend-api.h>
#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-timeline", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Edit your live stream on a timeline, a few minutes behind live";
}

static tl::Dock *dock = nullptr; // owned by the OBS window

static void onFrontendEvent(obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		dock->load();
		break;
	case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		dock->refreshScenes();
		break;
	// The recorder holds on to scenes; let go before OBS deletes them.
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
	case OBS_FRONTEND_EVENT_PROFILE_CHANGING:
		dock->stop();
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		dock->save();
		dock->stop();
		obs_frontend_remove_event_callback(onFrontendEvent, nullptr);
		break;
	default:
		break;
	}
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

// Runs once every plugin is loaded, so all transitions are known.
void obs_module_post_load(void)
{
	// No window (OBS running headless, as in the tests): engine only.
	if (!obs_frontend_get_main_window())
		return;
	dock = new tl::Dock(static_cast<QWidget *>(obs_frontend_get_main_window()));
	obs_frontend_add_dock_by_id("timeline-dock", obs_module_text("Timeline"), dock);
	obs_frontend_add_dock_by_id("timeline-monitor", obs_module_text("Timeline preview"), dock->monitor());
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
}

void obs_module_unload(void)
{
	tl::Engine::get().stop();
}
