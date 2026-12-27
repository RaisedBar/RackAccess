#pragma once
// The lights that belong to a module's buttons: what a sighted user sees
// change when a mode button is pressed. Kept apart from Access.cpp so a test
// program can run the same rules on every installed module.
#include <rack.hpp>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace rackaccess {

// The lights belonging to one button
struct ButtonLights {
	std::vector<rack::app::ModuleLightWidget*> lights;
	// A row or column of lights, of which the button moves the lit one, in
	// order from the top or left. Otherwise the lights are all in one place
	// on the button, and are seen as one.
	bool line = false;
};

// Works out, from where things are on the panel, which light belongs to
// which momentary button, by parameter id. Rack doesn't record this. Buttons
// whose light is unclear are left out.
std::map<int, ButtonLights> matchButtonLights(rack::app::ModuleWidget* mw);

// The colour of a light, such as "green", in one word
std::string colourName(NVGcolor c);

// Follows the lights of every button over a few seconds, to tell a steady
// light from a flashing one, and both from one that shows a level.
struct LightWatcher {
	enum Mode { STEADY, FLASHING, LEVEL };
	struct Sample {
		double time;
		float brightness;
		std::string colour;
	};
	struct Track {
		std::deque<Sample> samples;
		Mode mode = STEADY;
		std::string colour;  // empty when off
		bool settled = false;  // since the last reset
		double seen = 0;
	};
	struct Button {
		std::vector<Track> tracks;
		bool line = false;
		double seen = 0;
	};
	std::map<std::pair<int64_t, int>, Button> buttons;

	// Look at a module's lights now
	void sample(rack::app::ModuleWidget* mw, double now);
	// Forget buttons not seen in the last sample
	void prune(double now);
	// A button has just been pressed: judge its lights afresh
	void reset(int64_t moduleId, int paramId);
	// Whether its lights have been judged since the reset
	bool settled(int64_t moduleId, int paramId) const;
	// What the button's lights show, such as "Green", "Off", "Green,
	// flashing" or "Green, light 3 of 8". Empty if it has none we are sure
	// of, or they show a level.
	std::string text(int64_t moduleId, int paramId) const;
};

} // namespace rackaccess
