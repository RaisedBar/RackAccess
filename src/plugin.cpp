#include <rack.hpp>
#include "filelog.hpp"

#include <cstdarg>
#include <cstdio>
#include <mutex>

using namespace rack;

extern Model* modelAccess;
void accessInit();
void accessShutdown();
void accessSettingsTick();
json_t* accessSettingsToJson();
void accessSettingsFromJson(json_t* rootJ);

Plugin* pluginInstance;

#ifndef RACKACCESS_COMMIT
#define RACKACCESS_COMMIT "unknown"
#endif

namespace rackaccess {
void fileLog(const char* level, const char* file, int line, const char* func, const char* format, ...) {
#ifdef RACKACCESS_FILELOG
	static std::mutex mutex;
	static FILE* f = NULL;
	static bool opened = false;
	std::lock_guard<std::mutex> lock(mutex);
	if (!opened) {
		opened = true;
		f = std::fopen(asset::user("rack-access-log.txt").c_str(), "w");
	}
	if (!f)
		return;
	std::fprintf(f, "[%.3f %s %s:%d %s] ", system::getTime(), level, file, line, func);
	va_list args;
	va_start(args, format);
	std::vfprintf(f, format, args);
	va_end(args);
	std::fputc('\n', f);
	std::fflush(f);
#endif
}
}

#ifdef RACKACCESS_FILELOG
// Runs when the system loads the plugin's library, before Rack calls init(),
// so the file log shows whether the library was loaded at all
namespace {
struct LoadNote {
	LoadNote() {
		rackaccess::fileLog("info", __FILE__, __LINE__, "load", "Rack Access: library loaded, built from commit %s; Rack's user folder is %s",
			RACKACCESS_COMMIT, asset::userDir.c_str());
	}
} loadNote;
}
#endif

void init(Plugin* p) {
	pluginInstance = p;
	INFO("Rack Access: version %s, built from commit %s", p->version.c_str(), RACKACCESS_COMMIT);
	p->addModel(modelAccess);
	// Watch for Rack's window, to turn on when a screen reader is running
	accessInit();
	INFO("Rack Access: init() finished");
}

// Rack calls this just before it unloads the plugin, when it closes and when
// it restarts itself after updating plugins or changing language
void destroy() {
	accessShutdown();
	INFO("Rack Access: destroy() finished");
}

// Rack calls this on its main thread whenever it saves its settings, about
// every 15 seconds. On Linux it is the first chance to notice that Rack's
// window is ready, to turn on when a screen reader is running; on Windows
// and macOS it is a fallback for the platform's own, quicker check.
json_t* settingsToJson() {
	accessSettingsTick();
	return accessSettingsToJson();
}

// Rack calls this once the plugin is loaded, with the settings saved last time
void settingsFromJson(json_t* rootJ) {
	accessSettingsFromJson(rootJ);
}
