#include "lights.hpp"
#include <algorithm>
#include <cmath>
#include <set>

using namespace rack;

namespace rackaccess {

namespace {

// Lights further than this from a button (6 mm, edge to edge) aren't its own
const float MAX_GAP = 17.7f;
// Another button this many times as far away, or nearer, makes it unclear
// which one the light belongs to
const float CLEARLY_NEARER = 1.25f;
// A single light must be straight above, below or beside its button, give or
// take 2 mm. Those off at an angle usually show something else, such as the
// envelope lights near the trigger buttons of Befaco's ADSR and Kickall.
const float ALIGNED = 6.f;
// Dimmer than this, a light looks off
const float LIT = 0.2f;
// How long lights are followed, in seconds: long enough to see three
// flashes that are a little over a second apart
const double HISTORY = 4.5;

struct Thing {
	math::Rect box;
	int paramId = -1;
};

struct Lamp {
	app::ModuleLightWidget* w;
	math::Rect box;
};

math::Rect boxIn(widget::Widget* w, widget::Widget* mw) {
	return math::Rect(w->getRelativeOffset(math::Vec(0, 0), mw), w->box.size);
}

// The distance between the edges of two boxes, 0 if they touch or overlap
float gap(const math::Rect& a, const math::Rect& b) {
	float dx = std::max(0.f, std::max(a.pos.x - (b.pos.x + b.size.x), b.pos.x - (a.pos.x + a.size.x)));
	float dy = std::max(0.f, std::max(a.pos.y - (b.pos.y + b.size.y), b.pos.y - (a.pos.y + a.size.y)));
	return std::sqrt(dx * dx + dy * dy);
}

void findLamps(widget::Widget* w, app::ModuleWidget* mw, std::vector<Lamp>& lamps) {
	for (widget::Widget* c : w->children) {
		if (!c->visible)
			continue;
		app::ModuleLightWidget* l = dynamic_cast<app::ModuleLightWidget*>(c);
		if (l && l->module && l->firstLightId >= 0 && l->getNumColors() > 0)
			lamps.push_back({l, boxIn(l, mw)});
		findLamps(c, mw, lamps);
	}
}

// Rows or columns of three or more lights of one size, evenly and closely
// spaced. Indices into lamps, from the top or left.
std::vector<std::vector<int>> findLines(const std::vector<Lamp>& lamps, const std::vector<bool>& used) {
	std::vector<std::vector<int>> lines;
	for (int axis = 0; axis < 2; axis++) {
		auto along = [&](int i) {
			math::Vec c = lamps[i].box.getCenter();
			return axis ? c.x : c.y;
		};
		auto across = [&](int i) {
			math::Vec c = lamps[i].box.getCenter();
			return axis ? c.y : c.x;
		};
		std::vector<int> rest;
		for (int i = 0; i < (int) lamps.size(); i++)
			if (!used[i])
				rest.push_back(i);
		while (!rest.empty()) {
			int first = rest[0];
			std::vector<int> same, others;
			for (int i : rest) {
				bool match = std::fabs(across(i) - across(first)) < 1.f
					&& std::fabs(lamps[i].box.size.x - lamps[first].box.size.x) < 0.5f
					&& std::fabs(lamps[i].box.size.y - lamps[first].box.size.y) < 0.5f;
				(match ? same : others).push_back(i);
			}
			rest = others;
			std::sort(same.begin(), same.end(), [&](int a, int b) { return along(a) < along(b); });
			float size = axis ? lamps[first].box.size.x : lamps[first].box.size.y;
			size_t a = 0;
			while (a + 2 < same.size()) {
				float step = along(same[a + 1]) - along(same[a]);
				size_t b = a + 1;
				while (b + 1 < same.size() && std::fabs(along(same[b + 1]) - along(same[b]) - step) < 1.5f)
					b++;
				if (b - a >= 2 && step > 1.f && step < 3.f * size)
					lines.push_back(std::vector<int>(same.begin() + a, same.begin() + b + 1));
				a = b;
			}
		}
	}
	return lines;
}

} // namespace

std::map<int, ButtonLights> matchButtonLights(app::ModuleWidget* mw) {
	std::map<int, ButtonLights> found;
	std::vector<Thing> buttons, others;
	std::vector<bool> wanted;
	std::vector<widget::Widget*> buttonWidgets;
	bool any = false;
	for (app::ParamWidget* pw : mw->getParams()) {
		if (!pw->visible)
			continue;
		app::Switch* sw = dynamic_cast<app::Switch*>(pw);
		app::SvgSwitch* svg = dynamic_cast<app::SvgSwitch*>(pw);
		Thing t;
		t.box = boxIn(pw, mw);
		t.paramId = pw->paramId;
		if (sw && (sw->momentary || (svg && svg->latch))) {
			// Latching buttons say whether they are pressed, so only the
			// others need a light, but both can own one
			buttons.push_back(t);
			buttonWidgets.push_back(pw);
			wanted.push_back(sw->momentary);
			any = any || sw->momentary;
		}
		else {
			others.push_back(t);
		}
	}
	if (!any)
		return found;
	for (app::PortWidget* pw : mw->getPorts()) {
		Thing t;
		t.box = boxIn(pw, mw);
		others.push_back(t);
	}
	std::vector<Lamp> lamps;
	findLamps(mw, mw, lamps);
	std::vector<bool> used(lamps.size(), false);
	std::vector<bool> done(buttons.size(), false);

	// Lights on the button itself
	for (size_t b = 0; b < buttons.size(); b++) {
		ButtonLights own;
		for (size_t l = 0; l < lamps.size(); l++) {
			if (used[l])
				continue;
			bool inside = buttons[b].box.contains(lamps[l].box.getCenter());
			for (widget::Widget* p = lamps[l].w->parent; p && p != mw && !inside; p = p->parent)
				inside = p == buttonWidgets[b];
			if (inside) {
				used[l] = true;
				own.lights.push_back(lamps[l].w);
			}
		}
		if (!own.lights.empty()) {
			done[b] = true;
			if (wanted[b])
				found[buttons[b].paramId] = own;
		}
	}
	// Lights on something else, such as a slider's
	for (size_t l = 0; l < lamps.size(); l++)
		for (const Thing& t : others)
			if (t.box.contains(lamps[l].box.getCenter()))
				used[l] = true;

	// Each remaining light's nearest button, and any other about as near
	std::vector<std::vector<int>> owners(lamps.size());
	std::vector<float> ownerGap(lamps.size(), INFINITY);
	for (size_t l = 0; l < lamps.size(); l++) {
		if (used[l])
			continue;
		float best = INFINITY;
		for (const Thing& t : buttons)
			best = std::min(best, gap(t.box, lamps[l].box));
		if (best > MAX_GAP)
			continue;
		bool taken = false;
		for (const Thing& t : others)
			taken = taken || gap(t.box, lamps[l].box) < best;
		if (taken)
			continue;
		ownerGap[l] = best;
		for (size_t b = 0; b < buttons.size(); b++)
			if (gap(buttons[b].box, lamps[l].box) <= best * CLEARLY_NEARER + 1.f)
				owners[l].push_back(b);
	}

	// Rows and columns. If its lights each belong to a different button, such
	// as a sequencer's steps, it isn't one display. One with a button at each
	// end, as on Streams, belongs to the nearer.
	for (const std::vector<int>& line : findLines(lamps, used)) {
		std::set<int> single;
		for (int l : line)
			if (owners[l].size() == 1)
				single.insert(owners[l][0]);
		int front = line.front(), back = line.back();
		int end = ownerGap[front] <= ownerGap[back] ? front : back;
		if (owners[end].empty())
			continue;
		if (single.size() > 2 || (single.size() == 2 && line.size() == 3))
			continue;
		// Must start at a button, not pass it by
		bool nearest = true;
		for (int l : line)
			nearest = nearest && ownerGap[l] >= ownerGap[end];
		for (int l : line)
			used[l] = true;
		if (!nearest)
			continue;
		ButtonLights bl;
		bl.line = true;
		for (int l : line)
			bl.lights.push_back(lamps[l].w);
		for (int b : owners[end]) {
			// A button with two displays: unclear
			if (done[b]) {
				if (found.count(buttons[b].paramId) && found[buttons[b].paramId].line)
					found.erase(buttons[b].paramId);
				continue;
			}
			done[b] = true;
			if (wanted[b])
				found[buttons[b].paramId] = bl;
		}
	}

	// Single lights: each the button's clear nearest, and it the light's.
	// Lights about as near to another button aren't counted, as on Tides,
	// which has a light between its two buttons' own.
	for (size_t b = 0; b < buttons.size(); b++) {
		if (done[b] || !wanted[b])
			continue;
		int best = -1;
		float bestGap = INFINITY, second = INFINITY;
		for (size_t l = 0; l < lamps.size(); l++) {
			if (used[l] || owners[l].size() != 1 || owners[l][0] != (int) b)
				continue;
			math::Vec off = lamps[l].box.getCenter().minus(buttons[b].box.getCenter());
			if (std::min(std::fabs(off.x), std::fabs(off.y)) > ALIGNED)
				continue;
			float g = gap(buttons[b].box, lamps[l].box);
			if (g < bestGap) {
				second = bestGap;
				bestGap = g;
				best = l;
			}
			else {
				second = std::min(second, g);
			}
		}
		if (best < 0 || second <= bestGap * CLEARLY_NEARER + 1.f)
			continue;
		found[buttons[b].paramId].lights.push_back(lamps[best].w);
	}
	return found;
}

std::string colourName(NVGcolor c) {
	float hi = std::max(c.r, std::max(c.g, c.b));
	float lo = std::min(c.r, std::min(c.g, c.b));
	float d = hi - lo;
	if (hi <= 0.f || d < 0.2f * hi)
		return "white";
	float h;
	if (hi == c.r)
		h = (c.g - c.b) / d;
	else if (hi == c.g)
		h = 2.f + (c.b - c.r) / d;
	else
		h = 4.f + (c.r - c.g) / d;
	h *= 60.f;
	if (h < 0.f)
		h += 360.f;
	// The limits put each of Rack's own light colours well inside its name
	if (h < 20.f || h >= 345.f)
		return "red";
	if (h < 43.f)
		return "orange";
	if (h < 70.f)
		return "yellow";
	if (h < 165.f)
		return "green";
	if (h < 190.f)
		return "cyan";
	if (h < 255.f)
		return "blue";
	if (h < 320.f)
		return "purple";
	return "pink";
}

// --- Following lights over time ---

namespace {

void judge(LightWatcher::Track& t) {
	const auto& s = t.samples;
	double now = s.back().time;
	float peak = 0.f;
	for (const auto& x : s)
		peak = std::max(peak, x.brightness);
	// When it last came on, each time, and the colour at its brightest
	std::vector<double> rises;
	// The first sample may be part way up: that isn't coming on
	bool high = s.front().brightness >= 0.4f * peak;
	std::string peakColour;
	float brightest = 0.f;
	for (const auto& x : s) {
		if (!high && x.brightness > 0.6f * peak) {
			high = true;
			rises.push_back(x.time);
		}
		else if (high && x.brightness < 0.4f * peak) {
			high = false;
		}
		// Later samples win, so a change of colour while flashing counts
		if (x.brightness >= 0.8f * peak && x.brightness >= LIT) {
			brightest = x.brightness;
			peakColour = x.colour;
		}
	}
	// How long it has looked as it does now
	const LightWatcher::Sample& last = s.back();
	bool lit = last.brightness >= LIT;
	double steady = 0;
	for (auto it = s.rbegin(); it != s.rend(); ++it) {
		if ((it->brightness >= LIT) != lit || (lit && it->colour != last.colour)
			|| std::fabs(it->brightness - last.brightness) > 0.25f * std::max(peak, LIT))
			break;
		steady = now - it->time;
	}
	if (brightest > 0.f && rises.size() >= 3 && steady < 1.2) {
		double lo = INFINITY, hi = 0, sum = 0;
		for (size_t i = 1; i < rises.size(); i++) {
			double d = rises[i] - rises[i - 1];
			lo = std::min(lo, d);
			hi = std::max(hi, d);
			sum += d;
		}
		double mean = sum / (rises.size() - 1);
		// Rises are timed only to the nearest sample
		bool regular = hi - lo <= 0.2 * mean + 0.12 && now - rises.back() < 1.5 * mean + 0.12;
		t.mode = regular ? LightWatcher::FLASHING : LightWatcher::LEVEL;
		t.colour = peakColour;
		t.settled = true;
		return;
	}
	if (t.mode != LightWatcher::STEADY && steady < 1.2) {
		// Too soon to say it has stopped, but its colour may have changed.
		// It is still flashing if its brightness has moved since a press.
		float low = peak;
		for (const auto& x : s)
			low = std::min(low, x.brightness);
		if (!peakColour.empty()) {
			t.colour = peakColour;
			if (now - s.front().time >= 0.6 && low < 0.6f * peak)
				t.settled = true;
		}
		return;
	}
	if (steady >= 0.25) {
		t.mode = LightWatcher::STEADY;
		t.colour = lit ? last.colour : "";
		t.settled = true;
	}
}

// How bright a light is, 0 to 1: its brightest colour. The colour Rack mixes
// is no use for this, as it dims far less than the light does, which hides
// the dark part of a flash.
float lampBrightness(app::ModuleLightWidget* w) {
	float top = 0.f;
	for (int i = 0; i < w->getNumColors(); i++) {
		engine::Light* light = w->getLight(i);
		float v = light ? light->getBrightness() : 0.f;
		if (std::isfinite(v))
			top = std::max(top, v);
	}
	return std::min(top, 1.f);
}

// A light's colour as it is when fully lit. Rack's mix of two colours, such
// as green and red (which it shows as yellow), shifts in hue as it dims.
std::string lampColour(app::ModuleLightWidget* w) {
	std::vector<float> b;
	float top = 0.f;
	int on = 0;
	for (int i = 0; i < w->getNumColors(); i++) {
		engine::Light* light = w->getLight(i);
		float v = light ? light->getBrightness() : 0.f;
		b.push_back(std::isfinite(v) ? std::max(v, 0.f) : 0.f);
		top = std::max(top, b.back());
		on += b.back() > 0.f;
	}
	if (on < 2)
		return colourName(w->color);
	app::MultiLightWidget full;
	full.baseColors = w->baseColors;
	for (float& v : b)
		v /= top;
	full.setBrightnesses(b);
	return colourName(full.color);
}

std::string capital(std::string s) {
	if (!s.empty())
		s[0] = std::toupper((unsigned char) s[0]);
	return s;
}

} // namespace

void LightWatcher::sample(app::ModuleWidget* mw, double now) {
	if (!mw->module)
		return;
	for (const auto& m : matchButtonLights(mw)) {
		Button& b = buttons[std::make_pair(mw->module->id, m.first)];
		b.line = m.second.line;
		b.seen = now;
		// Lights in one place are seen as one: the brightest
		std::vector<app::ModuleLightWidget*> shown = m.second.lights;
		if (!b.line) {
			auto top = std::max_element(shown.begin(), shown.end(), [](app::ModuleLightWidget* x, app::ModuleLightWidget* y) {
				return lampBrightness(x) < lampBrightness(y);
			});
			shown = {*top};
		}
		b.tracks.resize(shown.size());
		for (size_t i = 0; i < shown.size(); i++) {
			Track& t = b.tracks[i];
			t.samples.push_back({now, lampBrightness(shown[i]), lampColour(shown[i])});
			while (now - t.samples.front().time > HISTORY)
				t.samples.pop_front();
			judge(t);
		}
	}
}

void LightWatcher::prune(double now) {
	for (auto it = buttons.begin(); it != buttons.end();) {
		if (it->second.seen < now)
			it = buttons.erase(it);
		else
			++it;
	}
}

void LightWatcher::reset(int64_t moduleId, int paramId) {
	auto it = buttons.find(std::make_pair(moduleId, paramId));
	if (it == buttons.end())
		return;
	for (Track& t : it->second.tracks) {
		t.samples.clear();
		t.settled = false;
	}
}

bool LightWatcher::settled(int64_t moduleId, int paramId) const {
	auto it = buttons.find(std::make_pair(moduleId, paramId));
	if (it == buttons.end())
		return true;
	for (const Track& t : it->second.tracks)
		if (!t.settled)
			return false;
	return true;
}

std::string LightWatcher::text(int64_t moduleId, int paramId) const {
	auto it = buttons.find(std::make_pair(moduleId, paramId));
	if (it == buttons.end() || it->second.tracks.empty())
		return "";
	const Button& b = it->second;
	// The lit lights by what they look like, such as "green, flashing"
	std::vector<std::pair<std::string, std::vector<int>>> looks;
	for (size_t i = 0; i < b.tracks.size(); i++) {
		const Track& t = b.tracks[i];
		if (t.mode == LEVEL)
			return "";
		if (t.colour.empty())
			continue;
		std::string look = t.colour + (t.mode == FLASHING ? ", flashing" : "");
		auto l = looks.begin();
		while (l != looks.end() && l->first != look)
			++l;
		if (l == looks.end())
			l = looks.insert(l, std::make_pair(look, std::vector<int>()));
		l->second.push_back(i + 1);
	}
	if (looks.empty())
		return "Off";
	std::string out;
	for (const auto& l : looks) {
		if (!out.empty())
			out += ". ";
		out += capital(l.first);
		if (!b.line)
			continue;
		out += l.second.size() == 1 ? ", light " : ", lights ";
		for (size_t i = 0; i < l.second.size(); i++) {
			if (i)
				out += i + 1 == l.second.size() ? " and " : ", ";
			out += std::to_string(l.second[i]);
		}
		out += string::f(" of %d", (int) b.tracks.size());
	}
	return out;
}

} // namespace rackaccess
