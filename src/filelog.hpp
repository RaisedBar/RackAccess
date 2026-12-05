#pragma once
// A test-build log of Rack Access's own, in rack-access-log.txt in Rack's
// user folder, written with plain file calls rather than Rack's logger. It
// was added because a Mac tester's log.txt had no Rack Access lines at all,
// even from init(). Built only when the Makefile's RACKACCESS_FILELOG is 1;
// set it to 0 for releases.
//
// Include this after rack.hpp: with the file log on, it makes INFO and WARN
// write to both Rack's log and this file.

#include <rack.hpp>

namespace rackaccess {
void fileLog(const char* level, const char* file, int line, const char* func, const char* format, ...)
	__attribute__((format(printf, 5, 6)));
}

#ifdef RACKACCESS_FILELOG
#undef INFO
#undef WARN
#define INFO(format, ...) do { \
	rack::logger::log(rack::logger::INFO_LEVEL, __FILE__, __LINE__, __FUNCTION__, format, ##__VA_ARGS__); \
	rackaccess::fileLog("info", __FILE__, __LINE__, __FUNCTION__, format, ##__VA_ARGS__); \
} while (0)
#define WARN(format, ...) do { \
	rack::logger::log(rack::logger::WARN_LEVEL, __FILE__, __LINE__, __FUNCTION__, format, ##__VA_ARGS__); \
	rackaccess::fileLog("warn", __FILE__, __LINE__, __FUNCTION__, format, ##__VA_ARGS__); \
} while (0)
#endif
