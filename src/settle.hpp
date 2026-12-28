#pragma once
#include <string>

namespace rackaccess {

// Notices when a value has stopped changing. A control turned from a MIDI
// controller, or moved by a module such as CV-MAP, changes many times a
// second, and only where it stops should be spoken.
struct ValueSettler {
	// Seconds without a change before a value counts as settled: the same as
	// in the owner's editors for knobs turned on an instrument
	static constexpr double SETTLE_TIME = 0.4;

	std::string latest;
	double changedAt = 0;
	bool waiting = false;

	// Whether to keep quiet about value for now. spoken is the value the
	// screen reader has. Call it regularly while the two may differ.
	bool hold(const std::string& value, const std::string& spoken, double now) {
		if (!waiting && value == spoken)
			return false;
		if (!waiting || value != latest) {
			waiting = true;
			latest = value;
			changedAt = now;
			return true;
		}
		if (now - changedAt < SETTLE_TIME)
			return true;
		waiting = false;
		return false;
	}

	void reset() {
		waiting = false;
	}
};

}  // namespace rackaccess
