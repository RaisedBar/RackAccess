#pragma once
// Stops Rack loading every ASIO driver on the computer to look for a device
// that isn't there.
//
// When a patch names an ASIO device, Rack asks its ASIO driver object for all
// devices, which loads and starts each installed ASIO driver in turn. One of
// them can take the sound hardware from other programs, and a screen reader
// then goes silent until it is restarted. Rack gives plugins no way to step
// in, so this replaces one entry, getDeviceIds(), in that object's table of
// virtual functions, with a copy of the table made for that object alone.
// Rack's other drivers get the same, only to notice when a patch asks for one
// of their devices.
#include <audio.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace rackaccess {

struct DeviceListGuard {
	// Returns true to answer "no devices" without asking the driver
	std::function<bool()> refuse;

	bool install(rack::audio::Driver* d) {
		if (driver || !d)
			return false;
		size_t slot = slotOf(&rack::audio::Driver::getDeviceIds);
		size_t last = slotOf(&rack::audio::Driver::unsubscribe);
		if (slot == 0 || last != ENTRIES - 1 || slot >= last)
			return false;
		static Guarded guarded;
		void** real = table(d);
		// With the two entries in front of the table (offset and type)
		std::memcpy(copy, real - 2, sizeof(copy));
		copy[2 + slot] = table(&guarded)[slot];
		original = real;
		driver = d;
		guards().push_back(this);
		setTable(d, copy + 2);
		return true;
	}

	// Only while the driver still exists
	void uninstall() {
		if (driver)
			setTable(driver, original);
		forget();
	}

	// The driver has been deleted
	void forget() {
		driver = NULL;
		std::vector<DeviceListGuard*>& all = guards();
		all.erase(std::remove(all.begin(), all.end(), this), all.end());
	}

	rack::audio::Driver* driver = NULL;

private:
	// Two destructors, then the eight functions of audio::Driver
	static const size_t ENTRIES = 10;
	void* copy[2 + ENTRIES];
	void** original = NULL;

	static std::vector<DeviceListGuard*>& guards() {
		static std::vector<DeviceListGuard*> all;
		return all;
	}
	static void** table(rack::audio::Driver* d) {
		void** t;
		std::memcpy(&t, (void*) d, sizeof(t));
		return t;
	}
	static void setTable(rack::audio::Driver* d, void** t) {
		*(void** volatile*) (void*) d = t;
	}
	// The place of a virtual function in the table: GCC and Clang store it,
	// in bytes plus one, in a pointer to the member function
	template <typename F>
	static size_t slotOf(F f) {
		uintptr_t v;
		std::memcpy(&v, &f, sizeof(v));
		return (v & 1) ? (v - 1) / sizeof(void*) : 0;
	}

	// Its getDeviceIds() runs with "this" being the real driver, so it must
	// not use anything else of its own
	struct Guarded : rack::audio::Driver {
		std::vector<int> getDeviceIds() override {
			rack::audio::Driver* volatile holder = this;
			rack::audio::Driver* d = holder;
			DeviceListGuard* g = NULL;
			for (DeviceListGuard* each : guards())
				if (each->driver == d)
					g = each;
			if (!g)
				return {};
			if (g->refuse && g->refuse())
				return {};
			// The real one, with the real table in place meanwhile
			struct Restore {
				rack::audio::Driver* d;
				void** t;
				~Restore() {
					setTable(d, t);
				}
			} restore = {d, table(d)};
			setTable(d, g->original);
			return d->getDeviceIds();
		}
	};
};

// Whether an audio device's saved name is in a list of installed ASIO
// drivers. Rack cuts ASIO names to 31 characters.
inline bool asioNameInstalled(const std::string& saved, const std::vector<std::string>& installed) {
	for (const std::string& name : installed)
		if (name.substr(0, 31) == saved.substr(0, 31))
			return true;
	return false;
}

} // namespace rackaccess