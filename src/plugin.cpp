#include <rack.hpp>

using namespace rack;

extern Model* modelAccess;
void accessInit();
void accessSettingsTick();
json_t* accessSettingsToJson();
void accessSettingsFromJson(json_t* rootJ);

Plugin* pluginInstance;

void init(Plugin* p) {
	pluginInstance = p;
	p->addModel(modelAccess);
	// Watch for Rack's window, to turn on when a screen reader is running
	accessInit();
}

// Rack calls this on its main thread whenever it saves its settings, about
// every 15 seconds. On Linux it is also the first chance to notice that
// Rack's window is ready, to turn on when Orca is running.
json_t* settingsToJson() {
#if defined(__linux__)
	accessSettingsTick();
#endif
	return accessSettingsToJson();
}

// Rack calls this once the plugin is loaded, with the settings saved last time
void settingsFromJson(json_t* rootJ) {
	accessSettingsFromJson(rootJ);
}
