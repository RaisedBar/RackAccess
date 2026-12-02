// Rack Access: gives VCV Rack's window a UI Automation tree through
// AccessKit, built from the modules in the patch, and adds keyboard
// navigation. It turns on by itself when Rack starts if a screen reader is
// running, or when an "Access" module is added, and then stays on until
// Rack closes, whatever patch is loaded.
//
// Keys, while Rack's window has focus:
//   Tab / Shift+Tab             next / previous control, input or output, in panel order
//   Ctrl+Tab / Ctrl+Shift+Tab   first control of the next / previous module
//   Ctrl+Page Up / Ctrl+Page Down   the module in the row above / below
//   Ctrl+G                      go to a module by column and row, such as 3, 2
//   Up / Down                   change the focused knob by a small step
//   Page Up / Page Down         change it by a large step
//   Home / End                  set it to its minimum / maximum
//   Space or Enter              press a button, step a switch, or type a knob's value;
//                               on an input or output, start a cable, or connect
//                               the cable you started
//   Escape                      cancel the cable you started
//   F2                          type an exact value for a knob or switch
//   Delete or Backspace         reset the focused control to its default;
//                               on an input or output, remove its top cable
//   Applications or Shift+F10   menu for the focused control or port: go to the
//                               other end of a cable, delete cables, and more,
//                               with a submenu holding Rack's own module menu
//   Ctrl+Enter                  the focused module's menu on its own, including
//                               audio and MIDI device settings
//   F10                         Rack's menu bar: File, Edit, View, Engine, Library, Help
//   Ctrl+B, or Enter with nothing focused   module browser: add a module
//   Ctrl+D / Ctrl+Shift+D       duplicate the focused module, without / with cables
//   Ctrl+I / Ctrl+R / Ctrl+U    initialize / randomize / disconnect it
//   Ctrl+Shift+R                give it a name of your own, such as "Bass"
//   Ctrl+E                      bypass it, or stop bypassing it
//   Ctrl+Delete or Ctrl+Backspace   delete it
//   Ctrl+Left / Ctrl+Right      move it one place left / right in its row
//   Ctrl+Up / Ctrl+Down         move it to the row above / below
//   Ctrl+F1                     open its user manual in the web browser
//
// While a cable is started, Tab and Ctrl+Tab only visit ports it can connect to.
//
// Clicking or dragging a control, port or module with the mouse moves focus
// there too, so a screen reader follows what a sighted helper does. Values
// changed by a mouse drag are spoken once, when the drag ends.
//
// This file is the shared core: it describes the patch to AccessKit, and
// handles keys, menus and dialogs through platform.hpp. Each operating system
// has its own platform file for the window, keys, menus and dialogs.
//
// Design notes (see the report for details):
// - AccessKit is built with panic=abort, so its errors can't be caught: an
//   invalid tree update ends Rack. We therefore only send trees that are
//   valid by construction (unique ids, every child present, focus present),
//   and never let a C++ exception reach AccessKit, the operating system or
//   Rack.
// - Rack has no module names of its own, so names given with Ctrl+Shift+R
//   are kept in rack-access.json in Rack's autosave folder. Rack packs that
//   whole folder into the .vcv file when saving and unpacks it when opening,
//   so the names travel with the patch.
// - The Linux adapter asks for the tree from its own thread, so the
//   description of the patch is guarded by a lock.

#include <rack.hpp>
#include <tag.hpp>
#include <patch.hpp>

#include "platform.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <tuple>

using namespace rack;

extern Plugin* pluginInstance;

namespace rackaccess {

const accesskit_node_id ROOT_ID = 1;
const accesskit_node_id ANNOUNCE_ID = 2;

enum ItemKind { KIND_MODULE, KIND_PARAM, KIND_INPUT, KIND_OUTPUT, KIND_TEXT };

// Something the keyboard can focus: a knob, switch, button, input or output.
struct Item {
	ItemKind kind;
	int64_t moduleId;
	int index;  // paramId or portId
};

// Everything we need to make one AccessKit node.
struct NodeDesc {
	accesskit_node_id id = 0;
	accesskit_role role = ACCESSKIT_ROLE_UNKNOWN;
	std::string label, value, description;
	bool hasRange = false;
	double num = 0, min = 0, max = 0, step = 0;
	bool hasBounds = false;
	double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	std::vector<accesskit_node_id> children;
	std::vector<accesskit_action> actions;

	bool same(const NodeDesc& o) const {
		return id == o.id && role == o.role && label == o.label && value == o.value
			&& description == o.description && hasRange == o.hasRange && num == o.num
			&& min == o.min && max == o.max && step == o.step && hasBounds == o.hasBounds
			&& x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1
			&& children == o.children && actions == o.actions;
	}
};

struct State {
	// Accessibility is on
	bool attached = false;
	// For noticing a different patch being opened
	std::string patchPath;
	bool hadModules = false;

	// A message to speak a little later, after a focus change
	std::string delayedAnnouncement;
	double delayedAnnouncementTime = 0;

	// A message shown for a moment at the start of one module's name
	accesskit_node_id prefixGroup = 0;
	std::string groupPrefix;
	double prefixUntil = 0;

	std::map<std::tuple<int64_t, int, int>, accesskit_node_id> ids;
	accesskit_node_id nextId = 100;

	accesskit_node_id focusId = ROOT_ID;
	std::string announcement;

	// Rebuilt by describe()
	std::vector<NodeDesc> nodes;           // root first, live region last
	std::vector<accesskit_node_id> order;  // focusable items in navigation order
	std::map<accesskit_node_id, Item> items;

	// What AccessKit has now, so updates only carry nodes that changed
	std::map<accesskit_node_id, NodeDesc> sent;
	accesskit_node_id sentFocus = 0;

	// Last value of the focused control, to speak it when it changes by
	// something other than the arrow keys (which screen readers read
	// themselves): Space, Enter, reset, undo, the mouse, MIDI mapping.
	accesskit_node_id lastFocusId = 0;
	std::string lastFocusValue;
	bool quietValueChange = false;
	// No value announcements until this time: a new or duplicated module's
	// settings arrive a moment after it is made, which would otherwise be
	// spoken over the message saying what happened
	double quietUntil = 0;

	// Module names as spoken, numbered when several share a name
	std::map<int64_t, std::string> moduleLabels;
	// Names the user has given modules, by module id
	std::map<int64_t, std::string> customNames;

	// Port a cable was started from with Enter, waiting for its other end
	accesskit_node_id cableStart = 0;
	// A MIDI-Map slot learning a mapping for a control, waiting for a
	// controller to move: the MIDI-Map module's id and the slot's number
	int64_t midiMapModule = -1;
	int midiMapSlot = -1;
	std::string midiMapWhat;  // the control, such as "VCO Frequency"
	// What the started cable is: a new cable (Enter), an existing cable
	// picked up at this port to move it (Shift+Enter), or a copy of one
	// (port menu). For moves and copies, the cable's id.
	int carryMode = 0;
	int64_t carryCableId = -1;
	// Colour chosen for a new cable from the port menu
	bool carryHasColor = false;
	NVGcolor carryColor;

	// What the mouse is pressing or dragging, as Rack's event state has it,
	// and whether that is the focused item, whose value changes are then
	// held back until the mouse button is released
	widget::Widget* lastDragged = NULL;
	bool mouseDragging = false;

	// Momentary button waiting to be released
	accesskit_node_id pendingRelease = 0;
	double releaseTime = 0;
	double lastPoll = 0;
};

State S;

// Guards the description of the patch (nodes, items, focus and what
// AccessKit has), which the Linux adapter reads from its own thread
std::recursive_mutex treeMutex;

// Runs f, logging instead of letting an exception escape into AccessKit,
// Windows or Rack.
template <typename F>
void guarded(const char* where, F f) {
	try {
		f();
	}
	catch (std::exception& e) {
		WARN("Rack Access: error in %s: %s", where, e.what());
	}
	catch (...) {
		WARN("Rack Access: unknown error in %s", where);
	}
}

accesskit_node_id idFor(int64_t moduleId, ItemKind kind, int index) {
	auto key = std::make_tuple(moduleId, (int) kind, index);
	auto it = S.ids.find(key);
	if (it != S.ids.end())
		return it->second;
	accesskit_node_id id = S.nextId++;
	S.ids[key] = id;
	return id;
}

bool isOurs(ModuleWidget* mw) {
	return mw->model && mw->model->plugin == pluginInstance;
}

// An empty, invisible child widget we add to each module widget, to tell
// when Rack has replaced all of them by opening a patch
struct Marker : widget::Widget {};

bool hasMarker(ModuleWidget* mw) {
	for (widget::Widget* c : mw->children)
		if (dynamic_cast<Marker*>(c))
			return true;
	return false;
}

void markModules() {
	for (ModuleWidget* mw : APP->scene->rack->getModules())
		if (!hasMarker(mw))
			mw->addChild(new Marker);
}

std::vector<ModuleWidget*> modulesInOrder() {
	std::vector<ModuleWidget*> out;
	for (ModuleWidget* mw : APP->scene->rack->getModules()) {
		// Leave out our own Access modules, which have nothing to show
		if (!mw->module || isOurs(mw))
			continue;
		out.push_back(mw);
	}
	// Row by row, left to right
	std::sort(out.begin(), out.end(), [](ModuleWidget* a, ModuleWidget* b) {
		if (a->box.pos.y != b->box.pos.y)
			return a->box.pos.y < b->box.pos.y;
		return a->box.pos.x < b->box.pos.x;
	});
	return out;
}

// Screen position of a widget, in physical pixels from the top left of the
// window's content, which is what every AccessKit adapter expects (the
// macOS one converts to points itself).
void setBounds(NodeDesc& n, widget::Widget* w) {
	float ratio = APP->window->pixelRatio;
	math::Vec a = w->getAbsoluteOffset(math::Vec(0, 0)).mult(ratio);
	math::Vec b = w->getAbsoluteOffset(w->box.size).mult(ratio);
	n.hasBounds = true;
	n.x0 = std::round(a.x);
	n.y0 = std::round(a.y);
	n.x1 = std::round(b.x);
	n.y1 = std::round(b.y);
}

// A module's spoken name: "VCO", or "VCO 2" if there are several VCOs; with
// a name of the user's own, "Bass, VCO", or "Bass 2, VCO" if there are
// several VCOs called Bass
std::string moduleLabel(engine::Module* m) {
	if (!m)
		return "Unknown module";
	auto it = S.moduleLabels.find(m->id);
	if (it != S.moduleLabels.end())
		return it->second;
	return m->model ? m->model->name : "Unknown module";
}

void numberModules(const std::vector<ModuleWidget*>& mods) {
	std::map<std::pair<std::string, std::string>, int> counts, seen;
	auto keyOf = [](ModuleWidget* mw) {
		auto it = S.customNames.find(mw->module->id);
		return std::make_pair(it == S.customNames.end() ? std::string() : it->second, mw->model->name);
	};
	for (ModuleWidget* mw : mods)
		counts[keyOf(mw)]++;
	S.moduleLabels.clear();
	for (ModuleWidget* mw : mods) {
		auto key = keyOf(mw);
		const std::string& base = key.first.empty() ? key.second : key.first;
		std::string label = counts[key] > 1 ? string::f("%s %d", base.c_str(), ++seen[key]) : base;
		if (!key.first.empty())
			label += ", " + key.second;
		S.moduleLabels[mw->module->id] = label;
	}
}

// --- Names of the user's own ---

std::string namesPath() {
	return system::join(APP->patch->autosavePath, "rack-access.json");
}

// Reads the names kept with the patch, after it is opened or when turning
// on. Names of modules no longer in the patch are dropped.
void loadNames() {
	S.customNames.clear();
	std::string path = namesPath();
	if (!system::isFile(path))
		return;
	json_error_t error;
	json_t* rootJ = json_load_file(path.c_str(), 0, &error);
	if (!rootJ) {
		WARN("Rack Access: can't read module names from %s: %s", path.c_str(), error.text);
		return;
	}
	json_t* namesJ = json_object_get(rootJ, "names");
	const char* key;
	json_t* nameJ;
	json_object_foreach(namesJ, key, nameJ) {
		try {
			int64_t id = std::stoll(key);
			if (json_is_string(nameJ) && APP->engine->getModule(id))
				S.customNames[id] = json_string_value(nameJ);
		}
		catch (std::exception&) {}
	}
	json_decref(rootJ);
}

void saveNames() {
	std::string path = namesPath();
	if (S.customNames.empty()) {
		system::remove(path);
		return;
	}
	json_t* namesJ = json_object();
	for (auto& n : S.customNames)
		json_object_set_new(namesJ, std::to_string(n.first).c_str(), json_string(n.second.c_str()));
	json_t* rootJ = json_object();
	json_object_set_new(rootJ, "names", namesJ);
	system::createDirectories(APP->patch->autosavePath);
	if (json_dump_file(rootJ, path.c_str(), JSON_INDENT(2)) != 0)
		WARN("Rack Access: can't save module names to %s", path.c_str());
	json_decref(rootJ);
}

void setCustomName(int64_t id, const std::string& name) {
	if (name.empty())
		S.customNames.erase(id);
	else
		S.customNames[id] = name;
	saveNames();
}

std::string customName(int64_t id) {
	auto it = S.customNames.find(id);
	return it == S.customNames.end() ? "" : it->second;
}

// Renaming is a step in Rack's undo history, like other changes
struct RenameAction : history::Action {
	int64_t moduleId;
	std::string oldName, newName;
	void undo() override {
		runGuarded("undoing a rename", [&]() { setCustomName(moduleId, oldName); });
	}
	void redo() override {
		runGuarded("redoing a rename", [&]() { setCustomName(moduleId, newName); });
	}
};

// A cable colour's name: the label set for it in Rack's cable colour
// settings, else the name of Rack's factory colour (Rack's source calls
// them red, yellow, green, blue and purple), else a plain colour name
// worked out from its hue.
std::string cableColourName(NVGcolor c) {
	for (size_t i = 0; i < settings::cableColors.size(); i++) {
		if (color::isEqual(settings::cableColors[i], c) && i < settings::cableLabels.size() && !settings::cableLabels[i].empty())
			return settings::cableLabels[i];
	}
	const std::pair<const char*, const char*> factory[] = {
		{"#f3374b", "red"}, {"#ffb437", "yellow"}, {"#00b56e", "green"}, {"#3695ef", "blue"}, {"#8b4ade", "purple"},
	};
	for (const auto& f : factory)
		if (color::isEqual(color::fromHexString(f.first), c))
			return f.second;
	float r = c.r, g = c.g, b = c.b;
	float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
	float l = (mx + mn) / 2;
	float d = mx - mn;
	float sat = (d == 0) ? 0 : d / (1 - std::fabs(2 * l - 1));
	if (sat < 0.15f || d < 0.05f)
		return l > 0.85f ? "white" : l < 0.15f ? "black" : "grey";
	float h;
	if (mx == r)
		h = 60 * std::fmod((g - b) / d, 6.f);
	else if (mx == g)
		h = 60 * ((b - r) / d + 2);
	else
		h = 60 * ((r - g) / d + 4);
	if (h < 0)
		h += 360;
	const char* name = h < 15 ? "red" : h < 45 ? "orange" : h < 70 ? "yellow" : h < 165 ? "green"
		: h < 195 ? "cyan" : h < 255 ? "blue" : h < 290 ? "purple" : h < 335 ? "pink" : "red";
	return name;
}

// Whether ports and messages say cable colours. Control+Shift+C turns it
// on and off; it is saved in Rack's settings file with the plugin's
// settings.
bool speakCableColours = true;

// "a red cable", "an orange cable"
std::string aCable(NVGcolor c) {
	std::string name = cableColourName(c);
	bool vowel = !name.empty() && std::string("aeiouAEIOU").find(name[0]) != std::string::npos;
	return (vowel ? "an " : "a ") + name + " cable";
}

std::string describeConnections(PortWidget* pw) {
	std::vector<std::string> ends;
	for (CableWidget* cw : APP->scene->rack->getCompleteCablesOnPort(pw)) {
		engine::Cable* c = cw->cable;
		if (!c)
			continue;
		engine::Module* other = (pw->type == engine::Port::INPUT) ? c->outputModule : c->inputModule;
		int otherId = (pw->type == engine::Port::INPUT) ? c->outputId : c->inputId;
		if (!other || !other->model)
			continue;
		auto& infos = (pw->type == engine::Port::INPUT) ? other->outputInfos : other->inputInfos;
		std::string portName = (otherId >= 0 && otherId < (int) infos.size()) ? infos[otherId]->getFullName() : "port";
		ends.push_back("to " + moduleLabel(other) + " " + portName + (speakCableColours ? " by " + aCable(cw->color) : std::string()));
	}
	if (ends.empty())
		return "not connected";
	std::string text = "connected";
	for (size_t i = 0; i < ends.size(); i++)
		text += (i == 0 ? " " : (i + 1 == ends.size() ? ", and " : ", ")) + ends[i];
	return text;
}

// The text boxes inside a widget, in the order Rack holds them
void findTextFields(widget::Widget* w, std::vector<ui::TextField*>& out) {
	for (widget::Widget* c : w->children) {
		if (ui::TextField* tf = dynamic_cast<ui::TextField*>(c))
			out.push_back(tf);
		else
			findTextFields(c, out);
	}
}

std::string textFieldLabel(ui::TextField* tf) {
	std::string label = tf->placeholder;
	size_t end = label.find_last_not_of(". ");
	label = (end == std::string::npos) ? "" : label.substr(0, end + 1);
	if (label.empty())
		label = tf->multiline ? "Text" : "Text box";
	return tf->password ? label + ", password" : label;
}

// One control or port of a module, with its place on the panel
struct Entry {
	NodeDesc node;
	Item item;
	float cx, cy, top, bottom;
};

void placeEntry(Entry& e, widget::Widget* w, ModuleWidget* mw) {
	math::Vec pos = w->getRelativeOffset(math::Vec(0, 0), mw);
	e.top = pos.y;
	e.bottom = pos.y + w->box.size.y;
	e.cx = pos.x + w->box.size.x / 2;
	e.cy = pos.y + w->box.size.y / 2;
}

// Reading order: rows from top to bottom, each row left to right. An entry
// joins the current row if its centre is within the height of the row's
// first (highest) entry.
void sortByPanel(std::vector<Entry>& es) {
	std::stable_sort(es.begin(), es.end(), [](const Entry& a, const Entry& b) {
		return a.cy < b.cy;
	});
	size_t i = 0;
	while (i < es.size()) {
		float top = es[i].top, bottom = es[i].bottom;
		size_t j = i + 1;
		while (j < es.size() && es[j].cy >= top && es[j].cy <= bottom)
			j++;
		std::stable_sort(es.begin() + i, es.begin() + j, [](const Entry& a, const Entry& b) {
			return a.cx < b.cx;
		});
		i = j;
	}
}

// Read the patch and build node descriptions and focus order. Builds into
// local variables and only replaces the state at the end, so an exception
// part way through leaves the last good description in place.
void describe() {
	std::vector<NodeDesc> nodes;
	std::vector<accesskit_node_id> order;
	std::map<accesskit_node_id, Item> items;
	std::set<accesskit_node_id> seen = {ROOT_ID, ANNOUNCE_ID};

	NodeDesc root;
	root.id = ROOT_ID;
	root.role = ACCESSKIT_ROLE_WINDOW;
	// No label: UI Automation then uses the window title, which names the patch.

	std::vector<NodeDesc> rest;
	std::vector<ModuleWidget*> mods = modulesInOrder();
	numberModules(mods);
	for (ModuleWidget* mw : mods) {
		int64_t mid = mw->module->id;
		NodeDesc group;
		group.id = idFor(mid, KIND_MODULE, 0);
		if (!seen.insert(group.id).second)
			continue;
		group.role = ACCESSKIT_ROLE_GROUP;
		group.label = moduleLabel(mw->module);
		if (mw->module->isBypassed())
			group.label += ", bypassed";
		if (APP->scene->rack->isSelected(mw))
			group.label += ", selected";
		if (group.id == S.prefixGroup && system::getTime() < S.prefixUntil)
			group.label = S.groupPrefix + " " + group.label;
		// "VCV. Low-frequency oscillator", as in the module browser
		if (mw->model->plugin)
			group.description = mw->model->plugin->brand;
		if (!mw->model->description.empty())
			group.description += (group.description.empty() ? "" : ". ") + mw->model->description;
		setBounds(group, mw);

		std::vector<Entry> entries;
		for (ParamWidget* pw : mw->getParams()) {
			engine::ParamQuantity* pq = pw->getParamQuantity();
			if (!pq)
				continue;
			Entry e;
			NodeDesc& n = e.node;
			n.id = idFor(mid, KIND_PARAM, pw->paramId);
			// Some modules have two widgets for one parameter: keep the first
			if (!seen.insert(n.id).second)
				continue;
			n.label = pq->getLabel();
			n.description = pq->getDescription();
			app::Switch* sw = dynamic_cast<app::Switch*>(pw);
			if (sw && sw->momentary) {
				n.role = ACCESSKIT_ROLE_BUTTON;
				n.actions = {ACCESSKIT_ACTION_FOCUS, ACCESSKIT_ACTION_CLICK};
			}
			else {
				n.role = ACCESSKIT_ROLE_SLIDER;
				n.value = pq->getDisplayValueString() + pq->getUnit();
				n.hasRange = true;
				n.num = pq->getValue();
				n.min = pq->getMinValue();
				n.max = pq->getMaxValue();
				n.step = pq->snapEnabled ? 1.0 : (n.max - n.min) / 100.0;
				n.actions = {ACCESSKIT_ACTION_FOCUS, ACCESSKIT_ACTION_INCREMENT, ACCESSKIT_ACTION_DECREMENT};
				if (sw)
					n.actions.push_back(ACCESSKIT_ACTION_CLICK);
			}
			setBounds(n, pw);
			e.item = {KIND_PARAM, mid, pw->paramId};
			placeEntry(e, pw, mw);
			entries.push_back(e);
		}

		auto addPorts = [&](const std::vector<PortWidget*>& ports, ItemKind kind) {
			for (PortWidget* pw : ports) {
				engine::PortInfo* pi = pw->getPortInfo();
				if (!pi)
					continue;
				Entry e;
				NodeDesc& n = e.node;
				n.id = idFor(mid, kind, pw->portId);
				if (!seen.insert(n.id).second)
					continue;
				n.role = ACCESSKIT_ROLE_BUTTON;
				n.label = pi->getFullName();
				n.value = describeConnections(pw);
				n.description = pi->getDescription();
				n.actions = {ACCESSKIT_ACTION_FOCUS, ACCESSKIT_ACTION_CLICK};
				setBounds(n, pw);
				e.item = {kind, mid, pw->portId};
				placeEntry(e, pw, mw);
				entries.push_back(e);
			}
		};
		addPorts(mw->getInputs(), KIND_INPUT);
		addPorts(mw->getOutputs(), KIND_OUTPUT);

		// Text boxes on the panel, such as the Notes module's
		std::vector<ui::TextField*> fields;
		findTextFields(mw, fields);
		for (size_t i = 0; i < fields.size(); i++) {
			ui::TextField* tf = fields[i];
			Entry e;
			NodeDesc& n = e.node;
			n.id = idFor(mid, KIND_TEXT, (int) i);
			if (!seen.insert(n.id).second)
				continue;
			n.role = tf->multiline ? ACCESSKIT_ROLE_MULTILINE_TEXT_INPUT : ACCESSKIT_ROLE_TEXT_INPUT;
			n.label = textFieldLabel(tf);
			// Never read out a password
			n.value = tf->password ? "" : tf->text;
			n.description = "Press Enter to edit";
			n.actions = {ACCESSKIT_ACTION_FOCUS, ACCESSKIT_ACTION_CLICK};
			setBounds(n, tf);
			e.item = {KIND_TEXT, mid, (int) i};
			placeEntry(e, tf, mw);
			entries.push_back(e);
		}

		// A module with nothing to Tab to, such as MIDI-Map or Blank, gets
		// one button for its menu, so it can still be reached and used
		if (entries.empty()) {
			Entry e;
			NodeDesc& n = e.node;
			n.id = idFor(mid, KIND_MODULE, 1);
			n.role = ACCESSKIT_ROLE_BUTTON;
			n.label = "Module menu";
			n.description = "This module has no controls or ports. Press Enter for its menu.";
			n.actions = {ACCESSKIT_ACTION_FOCUS, ACCESSKIT_ACTION_CLICK};
			setBounds(n, mw);
			e.item = {KIND_MODULE, mid, 0};
			placeEntry(e, mw, mw);
			entries.push_back(e);
		}

		sortByPanel(entries);
		for (Entry& e : entries) {
			// Screen readers' own "show menu" commands open our menu
			e.node.actions.push_back(ACCESSKIT_ACTION_SHOW_CONTEXT_MENU);
			group.children.push_back(e.node.id);
			order.push_back(e.node.id);
			items[e.node.id] = e.item;
			rest.push_back(e.node);
		}

		root.children.push_back(group.id);
		rest.push_back(group);
	}

	NodeDesc ann;
	ann.id = ANNOUNCE_ID;
	ann.role = ACCESSKIT_ROLE_LABEL;
	ann.value = S.announcement;
	root.children.push_back(ANNOUNCE_ID);

	nodes.reserve(rest.size() + 2);
	nodes.push_back(root);
	nodes.insert(nodes.end(), rest.begin(), rest.end());
	nodes.push_back(ann);

	{
		std::lock_guard<std::recursive_mutex> lock(treeMutex);
		S.nodes.swap(nodes);
		S.order.swap(order);
		S.items.swap(items);
	}

	// Keep focus on something that still exists
	if (S.focusId != ROOT_ID && !S.items.count(S.focusId))
		S.focusId = S.order.empty() ? ROOT_ID : S.order[0];
}

accesskit_node* makeNode(const NodeDesc& d) {
	accesskit_node* n = accesskit_node_new(d.role);
	if (!d.label.empty())
		accesskit_node_set_label(n, d.label.c_str());
	if (!d.value.empty() || d.id == ANNOUNCE_ID)
		accesskit_node_set_value(n, d.value.c_str());
	if (!d.description.empty())
		accesskit_node_set_description(n, d.description.c_str());
	if (d.hasRange) {
		accesskit_node_set_numeric_value(n, d.num);
		accesskit_node_set_min_numeric_value(n, d.min);
		accesskit_node_set_max_numeric_value(n, d.max);
		accesskit_node_set_numeric_value_step(n, d.step);
	}
	if (d.hasBounds)
		accesskit_node_set_bounds(n, accesskit_rect_new(d.x0, d.y0, d.x1, d.y1));
	for (accesskit_node_id c : d.children)
		accesskit_node_push_child(n, c);
	for (accesskit_action a : d.actions)
		accesskit_node_add_action(n, a);
	if (d.id == ANNOUNCE_ID)
		accesskit_node_set_live(n, ACCESSKIT_LIVE_POLITE);
	return n;
}

bool nodeChanged(const NodeDesc& d) {
	auto it = S.sent.find(d.id);
	return it == S.sent.end() || !it->second.same(d);
}

// A full tree: just the root window, empty. Used if building the real
// tree fails, because AccessKit must always get a valid update.
accesskit_tree_update* emptyTree() {
	std::lock_guard<std::recursive_mutex> lock(treeMutex);
	S.sent.clear();
	S.sentFocus = ROOT_ID;
	accesskit_tree_update* u = accesskit_tree_update_with_capacity_and_focus(1, ROOT_ID);
	accesskit_tree_update_set_tree_info(u, accesskit_tree_info_new(ROOT_ID));
	accesskit_tree_update_push_node(u, ROOT_ID, accesskit_node_new(ACCESSKIT_ROLE_WINDOW));
	return u;
}

// Builds an update from the last describe(). A full update has every node;
// otherwise only nodes that differ from what AccessKit already has. Nodes
// no longer reachable from the root are removed by AccessKit itself.
accesskit_tree_update* makeUpdate(bool full) {
	std::lock_guard<std::recursive_mutex> lock(treeMutex);
	if (S.nodes.empty() || S.nodes.front().id != ROOT_ID)
		return emptyTree();
	accesskit_node_id focus = (S.focusId == ROOT_ID || S.items.count(S.focusId)) ? S.focusId : ROOT_ID;

	std::vector<const NodeDesc*> out;
	for (const NodeDesc& d : S.nodes)
		if (full || nodeChanged(d))
			out.push_back(&d);

	accesskit_tree_update* u = accesskit_tree_update_with_capacity_and_focus(out.size(), focus);
	if (full)
		accesskit_tree_update_set_tree_info(u, accesskit_tree_info_new(ROOT_ID));
	for (const NodeDesc* d : out)
		accesskit_tree_update_push_node(u, d->id, makeNode(*d));

	S.sent.clear();
	for (const NodeDesc& d : S.nodes)
		S.sent[d.id] = d;
	S.sentFocus = focus;
	return u;
}

// AccessKit's tree update factories. Called only when AccessKit is active,
// so S.sent only ever records what AccessKit really has. They use the last
// description of the patch, made on the main thread, so they are safe on
// any thread.
accesskit_tree_update* buildIncrementalTree(void*) {
	try {
		return makeUpdate(false);
	}
	catch (...) {
		WARN("Rack Access: could not build a tree update, sending an empty tree");
		return emptyTree();
	}
}

// When a screen reader first connects: send it all
accesskit_tree_update* buildFullTree(void*) {
	try {
		return makeUpdate(true);
	}
	catch (...) {
		WARN("Rack Access: could not build the first tree, sending an empty tree");
		return emptyTree();
	}
}

bool treeChanged() {
	std::lock_guard<std::recursive_mutex> lock(treeMutex);
	if (S.focusId != S.sentFocus || S.sent.size() != S.nodes.size())
		return true;
	for (const NodeDesc& d : S.nodes)
		if (nodeChanged(d))
			return true;
	return false;
}

void pushTree() {
	if (treeChanged())
		platformUpdateTree();
}

// Put text in the live region of the last describe(). If it is the same
// text as last time, blank it first, or screen readers would not repeat it.
void setAnnouncement(const std::string& text) {
	if (S.announcement == text) {
		{
			std::lock_guard<std::recursive_mutex> lock(treeMutex);
			S.nodes.back().value = "";
		}
		pushTree();
	}
	std::lock_guard<std::recursive_mutex> lock(treeMutex);
	S.announcement = text;
	S.nodes.back().value = text;
}

std::string focusedValue() {
	for (const NodeDesc& d : S.nodes)
		if (d.id == S.focusId)
			return d.value;
	return "";
}

// Re-read the patch and send an update if anything changed.
void announce(const std::string& text);
void clearCarry();

void refresh() {
	if (!S.attached)
		return;
	describe();
	if (S.cableStart && !S.items.count(S.cableStart)) {
		clearCarry();
		announce("Cable cancelled, because the port it started from was removed.");
		return;
	}
	std::string value = focusedValue();
	// While the mouse drags the focused control, keep the value from before
	// the drag, so the final value is spoken once when it ends
	bool holding = S.mouseDragging && S.focusId == S.lastFocusId;
	if (!holding && S.focusId == S.lastFocusId && value != S.lastFocusValue && !S.quietValueChange && system::getTime() >= S.quietUntil)
		setAnnouncement(value);
	S.lastFocusId = S.focusId;
	if (!holding)
		S.lastFocusValue = value;
	S.quietValueChange = false;
	pushTree();
}

void announce(const std::string& text) {
	if (!S.attached)
		return;
	describe();
	S.lastFocusId = S.focusId;
	S.lastFocusValue = focusedValue();
	setAnnouncement(text);
	pushTree();
}

void setFocus(accesskit_node_id id) {
	S.focusId = id;
	refresh();
}

enum CarryMode { CARRY_NEW = 0, CARRY_MOVE = 1, CARRY_COPY = 2 };

// The kind of port the started cable can connect to. A new cable goes to
// the other kind; a moved or copied cable end goes to the same kind as the
// port it was taken from.
ItemKind cableTargetKind() {
	auto it = S.items.find(S.cableStart);
	if (it == S.items.end())
		return KIND_MODULE;
	if (S.carryMode != CARRY_NEW)
		return it->second.kind;
	return it->second.kind == KIND_OUTPUT ? KIND_INPUT : KIND_OUTPUT;
}

const char* kindName(ItemKind kind) {
	return kind == KIND_INPUT ? "input" : kind == KIND_OUTPUT ? "output" : "control";
}

// Whether Tab can stop here: anything normally, only the right kind of
// port while a cable is started.
bool canVisit(accesskit_node_id id) {
	if (!S.cableStart)
		return true;
	auto it = S.items.find(id);
	return it != S.items.end() && it->second.kind == cableTargetKind();
}

std::string nothingToVisit() {
	if (S.cableStart)
		return string::f("No other %ss to connect to. Press Escape to cancel the cable.", kindName(cableTargetKind()));
	return "No modules in the patch";
}

// Move focus through the flat order by one item
void moveItem(int dir) {
	int n = (int) S.order.size();
	auto it = std::find(S.order.begin(), S.order.end(), S.focusId);
	int i = (it == S.order.end()) ? (dir > 0 ? -1 : n) : (int) (it - S.order.begin());
	for (int step = 0; step < n; step++) {
		i = (i + dir + n) % n;
		if (canVisit(S.order[i])) {
			setFocus(S.order[i]);
			return;
		}
	}
	announce(nothingToVisit());
}

// Move focus to the first item of the next or previous module that has one
void moveModule(int dir) {
	auto it = S.items.find(S.focusId);
	int64_t current = (it == S.items.end()) ? -1 : it->second.moduleId;
	// Modules in order, and the first item Tab can stop at in each (or 0)
	std::vector<int64_t> mods;
	std::vector<accesskit_node_id> firsts;
	for (accesskit_node_id id : S.order) {
		int64_t m = S.items[id].moduleId;
		if (mods.empty() || mods.back() != m) {
			mods.push_back(m);
			firsts.push_back(0);
		}
		if (!firsts.back() && canVisit(id))
			firsts.back() = id;
	}
	int n = (int) mods.size();
	int i = (int) (std::find(mods.begin(), mods.end(), current) - mods.begin());
	if (i >= n)
		i = (dir > 0) ? -1 : n;
	for (int step = 0; step < n; step++) {
		i = (i + dir + n) % n;
		if (firsts[i]) {
			setFocus(firsts[i]);
			return;
		}
	}
	announce(nothingToVisit());
}

engine::ParamQuantity* paramFor(const Item& item, app::ParamWidget** pwOut = NULL) {
	if (item.kind != KIND_PARAM)
		return NULL;
	ModuleWidget* mw = APP->scene->rack->getModule(item.moduleId);
	if (!mw)
		return NULL;
	ParamWidget* pw = mw->getParam(item.index);
	if (!pw)
		return NULL;
	if (pwOut)
		*pwOut = pw;
	return pw->getParamQuantity();
}

// --- Cables ---

PortWidget* portFor(const Item& item) {
	if (item.kind != KIND_INPUT && item.kind != KIND_OUTPUT)
		return NULL;
	ModuleWidget* mw = APP->scene->rack->getModule(item.moduleId);
	if (!mw)
		return NULL;
	return item.kind == KIND_INPUT ? mw->getInput(item.index) : mw->getOutput(item.index);
}

PortWidget* focusedPort() {
	auto it = S.items.find(S.focusId);
	return it == S.items.end() ? NULL : portFor(it->second);
}

// "VCF Audio input"
std::string portName(PortWidget* pw) {
	std::string module = moduleLabel(pw->module);
	engine::PortInfo* pi = pw->getPortInfo();
	return module + " " + (pi ? pi->getFullName() : "port");
}

PortWidget* otherEnd(CableWidget* cw, PortWidget* pw) {
	return pw->type == engine::Port::INPUT ? cw->outputPort : cw->inputPort;
}

accesskit_node_id nodeForPort(PortWidget* pw) {
	if (!pw || !pw->module)
		return 0;
	return idFor(pw->module->id, pw->type == engine::Port::INPUT ? KIND_INPUT : KIND_OUTPUT, pw->portId);
}

// Same steps as Rack's undo of a cable removal (history::CableAdd::redo)
void addCable(PortWidget* out, PortWidget* in, const NVGcolor* color = NULL, history::ComplexAction* complex = NULL) {
	engine::Cable* cable = new engine::Cable;
	cable->outputModule = out->module;
	cable->outputId = out->portId;
	cable->inputModule = in->module;
	cable->inputId = in->portId;
	APP->engine->addCable(cable);

	CableWidget* cw = new CableWidget;
	cw->setCable(cable);
	cw->color = color ? *color : APP->scene->rack->getNextCableColor();
	APP->scene->rack->addCable(cw);

	history::CableAdd* h = new history::CableAdd;
	h->setCable(cw);
	if (complex)
		complex->push(h);
	else
		APP->history->push(h);
}

// Same steps as PortWidget::deleteTopCableAction, for any cable. If
// complex is given, the undo step goes into it instead of the history.
void removeCable(CableWidget* cw, history::ComplexAction* complex = NULL) {
	history::CableRemove* h = new history::CableRemove;
	h->setCable(cw);
	if (complex)
		complex->push(h);
	else
		APP->history->push(h);
	APP->scene->rack->removeCable(cw);
	delete cw;
}

void clearCarry() {
	S.cableStart = 0;
	S.carryMode = CARRY_NEW;
	S.carryCableId = -1;
	S.carryHasColor = false;
}

// The name of one of Rack's cable colours, by its place in the list
std::string colorName(size_t colorId) {
	if (colorId >= settings::cableColors.size())
		return string::f("colour %d", (int) colorId + 1);
	return cableColourName(settings::cableColors[colorId]);
}

// Enter on a port: a new cable, in Rack's next colour or the one given
void startCable(int colorId = -1) {
	PortWidget* pw = focusedPort();
	if (!pw)
		return;
	clearCarry();
	S.cableStart = S.focusId;
	std::string colour;
	if (colorId >= 0 && colorId < (int) settings::cableColors.size()) {
		S.carryHasColor = true;
		S.carryColor = settings::cableColors[colorId];
		colour = " " + colorName(colorId);
	}
	announce(string::f("New%s cable from %s. Tab now moves between %ss only. Press Enter on one to connect, or Escape to cancel.",
		colour.c_str(), portName(pw).c_str(), kindName(cableTargetKind())));
}

// Shift+Enter, or the port menu: pick up this port's end of a cable to move
// it, as dragging from a connected port does in Rack. With copy, the cable
// stays and a copy is made, as Control+Shift+drag does in Rack. Nothing
// changes until the other port is chosen.
void takeCable(int64_t cableId, bool copy) {
	PortWidget* pw = focusedPort();
	if (!pw)
		return;
	CableWidget* cw = (cableId >= 0) ? APP->scene->rack->getCable(cableId) : APP->scene->rack->getTopCable(pw);
	if (!cw || !cw->isComplete() || !cw->cable) {
		announce("Not connected. Press Enter to start a new cable.");
		return;
	}
	PortWidget* other = otherEnd(cw, pw);
	clearCarry();
	S.cableStart = S.focusId;
	S.carryMode = copy ? CARRY_COPY : CARRY_MOVE;
	S.carryCableId = cw->cable->id;
	const char* kind = kindName(cableTargetKind());
	if (copy)
		announce(string::f("Copying the cable between %s and %s. The copy stays connected to %s. Tab now moves between %ss only. Press Enter on one to connect the copy there, or Escape to cancel.",
			portName(pw).c_str(), portName(other).c_str(), portName(other).c_str(), kind));
	else
		announce(string::f("Picked up the cable between %s and %s, at %s. Tab now moves between %ss only. Press Enter on one to move it there, or Escape to leave it where it is.",
			portName(pw).c_str(), portName(other).c_str(), portName(pw).c_str(), kind));
}

void cancelCable() {
	int mode = S.carryMode;
	clearCarry();
	announce(mode == CARRY_MOVE ? "Cable left where it was." : mode == CARRY_COPY ? "Copy cancelled." : "Cable cancelled.");
}

// Enter on the chosen port for a moved or copied cable end
void finishTakenCable(PortWidget* from, PortWidget* to) {
	CableWidget* cw = APP->scene->rack->getCable(S.carryCableId);
	if (!cw || !cw->isComplete()) {
		clearCarry();
		announce("Cable cancelled, because it was removed.");
		return;
	}
	PortWidget* fixed = otherEnd(cw, from);
	PortWidget* out = (fixed->type == engine::Port::OUTPUT) ? fixed : to;
	PortWidget* in = (fixed->type == engine::Port::OUTPUT) ? to : fixed;
	if (APP->scene->rack->getCable(out, in)) {
		announce(portName(out) + " is already connected to " + portName(in) + ". Move to another port, or press Escape to cancel.");
		return;
	}
	NVGcolor color = cw->color;
	bool copy = S.carryMode == CARRY_COPY;
	clearCarry();
	if (copy) {
		addCable(out, in, &color);
		announce("Connected a copy of the cable: " + portName(out) + " to " + portName(in) + ".");
		return;
	}
	// Rack's own name for this undo step
	history::ComplexAction* h = new history::ComplexAction;
	h->name = string::translate("PortWidget.history.moveCable");
	removeCable(cw, h);
	addCable(out, in, &color, h);
	APP->history->push(h);
	announce("Moved the cable. It now connects " + portName(out) + " to " + portName(in) + ".");
}

void connectCable() {
	auto from = S.items.find(S.cableStart);
	PortWidget* a = (from == S.items.end()) ? NULL : portFor(from->second);
	PortWidget* b = focusedPort();
	if (!a) {
		clearCarry();
		announce("Cable cancelled, because the port it started from was removed.");
		return;
	}
	if (!b)
		return;
	if (S.carryMode != CARRY_NEW) {
		if (a->type != b->type) {
			const char* kind = kindName(cableTargetKind());
			announce(string::f("This end can only go to an %s. Move to an %s, or press Escape to cancel.", kind, kind));
			return;
		}
		finishTakenCable(a, b);
		return;
	}
	if (a->type == b->type) {
		const char* kind = kindName(from->second.kind);
		announce(string::f("Can't connect an %s to an %s. Move to an %s, or press Escape to cancel.",
			kind, kind, kindName(cableTargetKind())));
		return;
	}
	PortWidget* out = (a->type == engine::Port::OUTPUT) ? a : b;
	PortWidget* in = (a->type == engine::Port::OUTPUT) ? b : a;
	if (APP->scene->rack->getCable(out, in)) {
		announce(portName(out) + " is already connected to " + portName(in) + ". Move to another port, or press Escape to cancel.");
		return;
	}
	NVGcolor color = S.carryColor;
	bool hasColor = S.carryHasColor;
	clearCarry();
	addCable(out, in, hasColor ? &color : NULL);
	CableWidget* made = APP->scene->rack->getCable(out, in);
	announce("Connected " + portName(out) + " to " + portName(in) + (made && speakCableColours ? " with " + aCable(made->color) + "." : "."));
}

// Delete or Backspace on a port: remove the top cable, as Shift+click does
void deleteTopCable(PortWidget* pw) {
	CableWidget* cw = APP->scene->rack->getTopCable(pw);
	if (!cw || !cw->isComplete()) {
		announce("Not connected.");
		return;
	}
	std::string other = otherEnd(cw, pw) ? portName(otherEnd(cw, pw)) : "a port";
	removeCable(cw);
	size_t left = APP->scene->rack->getCompleteCablesOnPort(pw).size();
	std::string text = "Disconnected from " + other + ".";
	if (left == 1)
		text += " 1 cable left.";
	else if (left > 1)
		text += string::f(" %d cables left.", (int) left);
	announce(text);
}

void deleteAllCables(PortWidget* pw) {
	std::vector<CableWidget*> cws = APP->scene->rack->getCompleteCablesOnPort(pw);
	if (cws.empty()) {
		announce("Not connected.");
		return;
	}
	history::ComplexAction* complex = new history::ComplexAction;
	complex->name = "remove cables";
	for (CableWidget* cw : cws)
		removeCable(cw, complex);
	APP->history->push(complex);
	announce(string::f("Removed %d cables.", (int) cws.size()));
}

void pushParamHistory(const Item& item, const std::string& name, float oldValue, float newValue) {
	history::ParamChange* h = new history::ParamChange;
	h->name = name;
	h->moduleId = item.moduleId;
	h->paramId = item.index;
	h->oldValue = oldValue;
	h->newValue = newValue;
	APP->history->push(h);
}

void setParam(const Item& item, engine::ParamQuantity* pq, float value) {
	float old = pq->getValue();
	value = math::clamp(value, pq->getMinValue(), pq->getMaxValue());
	if (pq->snapEnabled)
		value = std::round(value);
	if (value == old)
		return;
	pq->setValue(value);
	// Make the change undoable, like a mouse drag
	pushParamHistory(item, "change " + pq->getLabel(), old, value);
}

// dir: +1 or -1. size: 0 small step, 1 large step, 2 to the end,
// 3 fine step, 4 finer step.
bool adjust(int dir, int size) {
	auto it = S.items.find(S.focusId);
	if (it == S.items.end())
		return false;
	app::ParamWidget* pw = NULL;
	engine::ParamQuantity* pq = paramFor(it->second, &pw);
	if (!pq)
		return false;
	app::Switch* sw = dynamic_cast<app::Switch*>(pw);
	if (sw && sw->momentary)
		return false;
	float min = pq->getMinValue(), max = pq->getMaxValue();
	float value;
	if (size == 2) {
		value = dir > 0 ? max : min;
	}
	else {
		// Steps as a fraction of the range: a tenth (Page Up/Down), a
		// hundredth (arrows), a thousandth (F5 and F6) and a ten-thousandth
		// (Shift+F5 and Shift+F6). The fine ones match dragging with Control or
		// Control+Shift in Rack. Snapped controls such as switches move by
		// whole positions.
		const float fractions[] = {100.f, 10.f, 0.f, 1000.f, 10000.f};
		float step = (max - min) / fractions[size];
		if (pq->snapEnabled)
			step = (size == 1) ? std::max(1.f, std::round((max - min) / 10.f)) : 1.f;
		value = pq->getValue() + dir * step;
	}
	setParam(it->second, pq, value);
	// Screen readers read slider values after arrow keys themselves, but
	// not after F5 and F6, so we speak the value for those.
	S.quietValueChange = size != 3 && size != 4;
	refresh();
	return true;
}

ui::TextField* textFieldFor(const Item& item) {
	if (item.kind != KIND_TEXT)
		return NULL;
	ModuleWidget* mw = APP->scene->rack->getModule(item.moduleId);
	if (!mw)
		return NULL;
	std::vector<ui::TextField*> fields;
	findTextFields(mw, fields);
	return (item.index >= 0 && item.index < (int) fields.size()) ? fields[item.index] : NULL;
}

// Delete or Backspace: reset to the default value, as a double-click does
void resetFocused() {
	auto it = S.items.find(S.focusId);
	if (it == S.items.end())
		return;
	if (it->second.kind == KIND_TEXT) {
		announce("Press Enter to edit the text.");
		return;
	}
	if (PortWidget* port = portFor(it->second)) {
		deleteTopCable(port);
		return;
	}
	app::ParamWidget* pw = NULL;
	engine::ParamQuantity* pq = paramFor(it->second, &pw);
	if (!pq)
		return;
	app::Switch* sw = dynamic_cast<app::Switch*>(pw);
	if (sw && sw->momentary) {
		announce("Buttons have no value to reset.");
		return;
	}
	if (!pq->resetEnabled || !pq->isBounded()) {
		announce(pq->getLabel() + " can't be reset.");
		return;
	}
	float old = pq->getValue();
	pw->resetAction();
	std::string value = pq->getDisplayValueString() + pq->getUnit();
	if (pq->getValue() == old)
		announce(pq->getLabel() + " already at default, " + value);
	else
		announce(pq->getLabel() + " reset to " + value);
}

// --- Typing an exact value ---

std::string trim(const std::string& s) {
	size_t a = s.find_first_not_of(" \t\r\n");
	if (a == std::string::npos)
		return "";
	size_t b = s.find_last_not_of(" \t\r\n");
	return s.substr(a, b - a + 1);
}

// How Rack would show value v of this parameter (see ParamQuantity::getDisplayValue)
std::string displayString(engine::ParamQuantity* pq, float v) {
	if (pq->displayBase < 0.f)
		v = std::log(v) / std::log(-pq->displayBase);
	else if (pq->displayBase > 0.f)
		v = std::pow(pq->displayBase, v);
	v = v * pq->displayMultiplier + pq->displayOffset;
	return string::f("%.*g", pq->getDisplayPrecision(), math::normalizeZero(v));
}

bool isPlainNumber(const std::string& s) {
	char* end = NULL;
	std::strtod(s.c_str(), &end);
	return end && end != s.c_str() && *end == '\0';
}

const char* UNREADABLE_HELP = "Type a number, such as 2.5. "
	"Sums such as 440*2 also work, and pitch controls accept note names such as C4.";

KeepFullScreen::KeepFullScreen() {
	GLFWwindow* win = APP->window->win;
	old = glfwGetWindowAttrib(win, GLFW_AUTO_ICONIFY);
	glfwSetWindowAttrib(win, GLFW_AUTO_ICONIFY, GLFW_FALSE);
}

KeepFullScreen::~KeepFullScreen() {
	glfwSetWindowAttrib(APP->window->win, GLFW_AUTO_ICONIFY, old);
}

// Edits a text box's text in a dialog, multi-line if the box is. A password
// box starts empty. Returns true if the text was changed.
bool editTextField(ui::TextField* tf, const std::string& label, bool refreshAfter) {
	ValuePrompt p;
	p.title = "Edit " + label;
	p.prompt = label + ":";
	p.initial = tf->password ? "" : tf->text;
	p.multiline = tf->multiline;
	p.apply = [tf, refreshAfter](const std::string& text, int) -> std::string {
		// setText sends Rack's change event, as typing would
		tf->setText(text);
		if (refreshAfter) {
			// Update the tree now, while the dialog still has focus, so the
			// screen reader reads the new text when focus returns
			S.quietValueChange = true;
			refresh();
		}
		return "";
	};
	return platformPromptValue(p);
}

// Enter or F2 on a text box
void editText() {
	auto it = S.items.find(S.focusId);
	if (it == S.items.end())
		return;
	ui::TextField* tf = textFieldFor(it->second);
	if (!tf) {
		announce("This text box no longer exists.");
		return;
	}
	editTextField(tf, textFieldLabel(tf), true);
}

// Enter on a knob, or F2 on a knob or switch
void enterValue() {
	auto it = S.items.find(S.focusId);
	if (it == S.items.end())
		return;
	if (it->second.kind == KIND_TEXT) {
		editText();
		return;
	}
	app::ParamWidget* pw = NULL;
	engine::ParamQuantity* pq = paramFor(it->second, &pw);
	if (!pq) {
		announce("Only knobs, sliders and switches have a value to type.");
		return;
	}
	app::Switch* sw = dynamic_cast<app::Switch*>(pw);
	if (sw && sw->momentary) {
		announce("Buttons have no value to type. Press Space to press it.");
		return;
	}

	ValuePrompt p;
	Item item = it->second;
	std::string label = pq->getLabel();
	p.title = "Set " + label;
	engine::SwitchQuantity* sq = dynamic_cast<engine::SwitchQuantity*>(pq);
	if (sq && !sq->labels.empty()) {
		p.choices = sq->labels;
		int index = (int) std::round(pq->getValue() - pq->getMinValue());
		p.initialChoice = math::clamp(index, 0, (int) p.choices.size() - 1);
		p.prompt = label + " position:";
	}
	else {
		std::string unit = trim(pq->getUnit());
		std::string prompt = label;
		if (!unit.empty())
			prompt += " in " + unit;
		if (pq->isBounded())
			prompt += ", from " + displayString(pq, pq->getMinValue()) + " to " + displayString(pq, pq->getMaxValue());
		p.prompt = prompt + ":";
		p.initial = pq->getDisplayValueString();
	}
	std::string initial = p.initial;
	bool list = !p.choices.empty();
	p.apply = [item, initial, list](const std::string& typed, int choice) -> std::string {
		app::ParamWidget* pw = NULL;
		engine::ParamQuantity* pq = paramFor(item, &pw);
		if (!pq) {
			announce("This control no longer exists. Its module may have been removed.");
			return "";
		}
		if (list) {
			if (choice < 0)
				return "Choose a position from the list, or press Escape to cancel.";
			setParam(item, pq, pq->getMinValue() + (float) choice);
		}
		else {
			std::string text = trim(typed);
			if (text.empty())
				return "Type a value, or press Escape to cancel.";
			float old = pq->getValue();
			pq->setDisplayValueString(text);
			float now = pq->getValue();
			if (now == old) {
				// Rack ignores text it can't read, so an unchanged value means
				// either the same value or text it couldn't read.
				if (!isPlainNumber(text) && text != initial)
					return "Rack could not read \"" + text + "\" as a value. " + UNREADABLE_HELP;
			}
			else {
				pushParamHistory(item, "set " + pq->getLabel(), old, now);
			}
		}
		// Update the tree now, while the dialog still has focus, so the screen
		// reader reads the new value when focus returns to the control.
		S.quietValueChange = true;
		refresh();
		return "";
	};
	platformPromptValue(p);
}

// A slider inside a menu: any Quantity, not a parameter, so no undo step
// (Rack's menus don't add one either)
void enterQuantityValue(Quantity* q) {
	ValuePrompt p;
	std::string label = q->getLabel();
	if (label.empty())
		label = "Value";
	p.title = "Set " + label;
	std::string unit = trim(q->getUnit());
	p.prompt = label + (unit.empty() ? "" : " in " + unit) + ":";
	p.initial = q->getDisplayValueString();
	std::string initial = p.initial;
	p.apply = [q, initial](const std::string& typed, int) -> std::string {
		std::string text = trim(typed);
		if (text.empty())
			return "Type a value, or press Escape to cancel.";
		float old = q->getValue();
		q->setDisplayValueString(text);
		if (q->getValue() == old && !isPlainNumber(text) && text != initial)
			return "Rack could not read \"" + text + "\" as a value. " + UNREADABLE_HELP;
		return "";
	};
	if (platformPromptValue(p))
		announce(q->getString());
}

// Space or Enter, or a screen reader's "click"
void moduleMenu();

void activate() {
	auto it = S.items.find(S.focusId);
	if (it == S.items.end())
		return;
	const Item& item = it->second;
	if (item.kind == KIND_TEXT) {
		editText();
		return;
	}
	if (item.kind == KIND_MODULE) {
		moduleMenu();
		return;
	}
	if (item.kind != KIND_PARAM) {
		if (!S.cableStart)
			startCable();
		else if (S.cableStart == S.focusId)
			cancelCable();
		else
			connectCable();
		return;
	}
	app::ParamWidget* pw = NULL;
	engine::ParamQuantity* pq = paramFor(item, &pw);
	if (!pq)
		return;
	app::Switch* sw = dynamic_cast<app::Switch*>(pw);
	if (!sw) {
		enterValue();
		return;
	}
	if (sw->momentary) {
		// Hold the button down briefly so the module sees the press
		pq->setValue(pq->getMaxValue());
		S.pendingRelease = S.focusId;
		S.releaseTime = system::getTime() + 0.05;
		announce(pq->getLabel() + " pressed");
		return;
	}
	// Step a switch to its next position, wrapping
	float next = pq->getValue() + 1.f;
	if (next > pq->getMaxValue())
		next = pq->getMinValue();
	setParam(item, pq, next);
	refresh();
}

// --- Module actions ---

ModuleWidget* focusedModule() {
	auto it = S.items.find(S.focusId);
	if (it == S.items.end())
		return NULL;
	return APP->scene->rack->getModule(it->second.moduleId);
}

std::string moduleName(ModuleWidget* mw) {
	return mw ? moduleLabel(mw->module) : "module";
}

// First item Tab would stop at in a module, or 0
accesskit_node_id firstItemOf(int64_t moduleId) {
	for (accesskit_node_id id : S.order)
		if (S.items[id].moduleId == moduleId)
			return id;
	return 0;
}

// The patch's modules as rows of modules, top to bottom, each row left to
// right. Rows with no modules are left out, so row 1 is the first row that
// has any.
std::vector<std::vector<ModuleWidget*>> moduleRows() {
	std::vector<std::vector<ModuleWidget*>> rows;
	float y = 0;
	for (ModuleWidget* mw : modulesInOrder()) {
		if (rows.empty() || mw->box.pos.y != y) {
			rows.emplace_back();
			y = mw->box.pos.y;
		}
		rows.back().push_back(mw);
	}
	return rows;
}

// Reads "column, row", such as "3, 2", ignoring spaces. Returns false if
// the text isn't two whole numbers separated by a comma.
bool parseColumnRow(const std::string& text, int* column, int* row) {
	std::string s;
	for (char c : text)
		if (!std::isspace((unsigned char) c))
			s += c;
	size_t comma = s.find(',');
	if (comma == std::string::npos || comma == 0 || comma + 1 >= s.size())
		return false;
	std::string a = s.substr(0, comma), b = s.substr(comma + 1);
	for (const std::string* part : {&a, &b}) {
		if (part->size() > 6)
			return false;
		for (char c : *part)
			if (!std::isdigit((unsigned char) c))
				return false;
	}
	*column = std::atoi(a.c_str());
	*row = std::atoi(b.c_str());
	return true;
}

// The first item Tab can stop at in a module, or 0: while a cable is
// started, only ports it can connect to
accesskit_node_id firstVisitableOf(int64_t moduleId) {
	for (accesskit_node_id id : S.order)
		if (S.items[id].moduleId == moduleId && canVisit(id))
			return id;
	return 0;
}

// Control+Page Up / Control+Page Down: focus the module in the row above or
// below that is nearest across to the focused one. Nothing moves.
void moveRow(int dir) {
	std::vector<std::vector<ModuleWidget*>> rows = moduleRows();
	if (rows.empty()) {
		announce("No modules in the patch. Press Control+B to add one.");
		return;
	}
	ModuleWidget* current = focusedModule();
	int r = -1;
	for (int i = 0; i < (int) rows.size() && r < 0; i++)
		if (std::find(rows[i].begin(), rows[i].end(), current) != rows[i].end())
			r = i;
	float x = current ? current->box.getCenter().x : 0;
	int target;
	if (r < 0)
		target = (dir > 0) ? 0 : (int) rows.size() - 1;
	else
		target = r + dir;
	if (target < 0) {
		announce("First row");
		return;
	}
	if (target >= (int) rows.size()) {
		announce("Last row");
		return;
	}
	// Nearest across first; if a started cable can't connect to it, the
	// next nearest that it can
	std::vector<ModuleWidget*> row = rows[target];
	std::stable_sort(row.begin(), row.end(), [x](ModuleWidget* a, ModuleWidget* b) {
		return std::fabs(a->box.getCenter().x - x) < std::fabs(b->box.getCenter().x - x);
	});
	for (ModuleWidget* mw : row)
		if (accesskit_node_id id = firstVisitableOf(mw->module->id)) {
			setFocus(id);
			return;
		}
	if (S.cableStart)
		announce(string::f("No %ss to connect to in row %d. Press Escape to cancel the cable.", kindName(cableTargetKind()), target + 1));
	else
		announce(string::f("Nothing to focus in row %d.", target + 1));
}

// Control+G: go to the module at a column and row. Column 3, row 2 is the
// third module from the left in the second row of modules.
void goToPosition() {
	if (moduleRows().empty()) {
		announce("No modules in the patch. Press Control+B to add one.");
		return;
	}
	// Start with where the focused module is, so the box says where you are
	std::string initial;
	if (ModuleWidget* current = focusedModule()) {
		std::vector<std::vector<ModuleWidget*>> rows = moduleRows();
		for (size_t r = 0; r < rows.size() && initial.empty(); r++)
			for (size_t c = 0; c < rows[r].size(); c++)
				if (rows[r][c] == current) {
					initial = string::f("%d, %d", (int) c + 1, (int) r + 1);
					break;
				}
	}
	ValuePrompt p;
	p.title = "Go to module";
	p.prompt = "Column and row, such as 3, 2 for the third module in the second row:";
	p.initial = initial;
	p.apply = [](const std::string& typed, int) -> std::string {
		int column = 0, row = 0;
		if (!parseColumnRow(typed, &column, &row) || column < 1 || row < 1)
			return "Type a column and a row as two numbers from 1 up, separated by a comma, such as 3, 2.";
		// Read the patch again: it can change while the box is open
		std::vector<std::vector<ModuleWidget*>> rows = moduleRows();
		if (rows.empty()) {
			announce("No modules in the patch. Press Control+B to add one.");
			return "";
		}
		if (row > (int) rows.size())
			return rows.size() == 1
				? "There is only 1 row of modules. Type a row of 1."
				: string::f("There are only %d rows of modules. Type a row from 1 to %d.", (int) rows.size(), (int) rows.size());
		const std::vector<ModuleWidget*>& r = rows[row - 1];
		if (column > (int) r.size())
			return r.size() == 1
				? string::f("Row %d has only 1 module. Type a column of 1.", row)
				: string::f("Row %d has only %d modules. Type a column from 1 to %d.", row, (int) r.size(), (int) r.size());
		ModuleWidget* mw = r[column - 1];
		describe();
		int64_t id = mw->module->id;
		accesskit_node_id target = firstVisitableOf(id);
		if (!target) {
			if (S.cableStart)
				announce(string::f("%s has no %ss to connect to. Press Escape to cancel the cable.", moduleName(mw).c_str(), kindName(cableTargetKind())));
			else
				announce(moduleName(mw) + " has nothing to focus.");
			return "";
		}
		setFocus(target);
		return "";
	};
	platformPromptValue(p);
}

enum ModuleOp { OP_DUPLICATE, OP_DUPLICATE_CABLES, OP_INITIALIZE, OP_RANDOMIZE, OP_DISCONNECT, OP_BYPASS, OP_DELETE };

// The module commands from Rack's module menu, on the focused module
void moduleAction(ModuleOp op) {
	ModuleWidget* mw = focusedModule();
	if (!mw || !mw->module) {
		announce("No module has focus. Press Control+B to add one.");
		return;
	}
	std::string name = moduleName(mw);
	int64_t id = mw->module->id;
	switch (op) {
	case OP_DUPLICATE:
	case OP_DUPLICATE_CABLES: {
		std::set<int64_t> before;
		for (ModuleWidget* m : APP->scene->rack->getModules())
			if (m->module)
				before.insert(m->module->id);
		mw->cloneAction(op == OP_DUPLICATE_CABLES);
		describe();
		std::string copy;
		for (ModuleWidget* m : APP->scene->rack->getModules()) {
			if (m->module && !before.count(m->module->id)) {
				std::string own = customName(id);
				if (!own.empty()) {
					setCustomName(m->module->id, own);
					describe();
				}
				copy = moduleLabel(m->module);
				if (accesskit_node_id first = firstItemOf(m->module->id))
					S.focusId = first;
			}
		}
		S.quietUntil = system::getTime() + 0.5;
		announce("Duplicated " + name + (op == OP_DUPLICATE_CABLES ? " with its cables" : "")
			+ (copy.empty() ? "." : ". The copy is " + copy + ", and the original is " + moduleLabel(mw->module) + "."));
		break;
	}
	case OP_INITIALIZE:
		mw->resetAction();
		announce(name + " initialized.");
		break;
	case OP_RANDOMIZE:
		mw->randomizeAction();
		announce(name + " randomized.");
		break;
	case OP_DISCONNECT:
		mw->disconnectAction();
		announce(name + " disconnected from all its cables.");
		break;
	case OP_BYPASS: {
		bool bypassed = mw->module->isBypassed();
		mw->bypassAction(!bypassed);
		announce(name + (bypassed ? " no longer bypassed." : " bypassed."));
		break;
	}
	case OP_DELETE: {
		// Focus moves to the next module, or the previous one if it was last
		std::vector<int64_t> mods;
		for (accesskit_node_id i : S.order) {
			int64_t m = S.items[i].moduleId;
			if (mods.empty() || mods.back() != m)
				mods.push_back(m);
		}
		auto it = std::find(mods.begin(), mods.end(), id);
		int64_t next = -1;
		if (it != mods.end() && it + 1 != mods.end())
			next = *(it + 1);
		else if (it != mods.end() && it != mods.begin())
			next = *(it - 1);
		mw->removeAction();
		describe();
		accesskit_node_id target = (next >= 0) ? firstItemOf(next) : 0;
		S.focusId = target ? target : (S.order.empty() ? ROOT_ID : S.order[0]);
		announce("Deleted " + name + "." + (S.order.empty() ? " The patch has no other modules. Press Enter to add one." : ""));
		break;
	}
	}
}

// Control+Left or Control+Right: swap the focused module with its neighbour
// in the same row. setModulePosForce is what Rack uses to insert a module
// and shove the others aside; the old positions make it undoable.
void shiftModule(int dir) {
	ModuleWidget* mw = focusedModule();
	if (!mw)
		return;
	RackWidget* rack = APP->scene->rack;
	math::Rect box = mw->getGridBox();
	ModuleWidget* neighbour = NULL;
	for (ModuleWidget* o : rack->getModules()) {
		// Our own Access module isn't in the tree, so step over it
		if (o == mw || isOurs(o))
			continue;
		math::Rect ob = o->getGridBox();
		if (ob.getTop() != box.getTop())
			continue;
		if (dir < 0 && ob.getLeft() < box.getLeft() && (!neighbour || ob.getLeft() > neighbour->getGridBox().getLeft()))
			neighbour = o;
		if (dir > 0 && ob.getLeft() > box.getLeft() && (!neighbour || ob.getLeft() < neighbour->getGridBox().getLeft()))
			neighbour = o;
	}
	std::string name = moduleName(mw);
	if (!neighbour) {
		announce(name + string::f(" is already the %s module in its row.", dir < 0 ? "first" : "last"));
		return;
	}
	rack->updateModuleOldPositions();
	// Put whichever of the two is on the right at the left one's place
	if (dir < 0)
		rack->setModulePosForce(mw, neighbour->box.pos);
	else
		rack->setModulePosForce(neighbour, mw->box.pos);
	history::ComplexAction* h = rack->getModuleDragAction();
	if (h->isEmpty())
		delete h;
	else
		APP->history->push(h);
	announce(name + (dir < 0 ? " moved left, before " : " moved right, after ") + moduleName(neighbour) + ".");
}

// Control+Up or Control+Down: move the focused module straight up or down
// one row, as if dragged there, shoving aside any modules in its way.
// Rack's rack has no top or bottom edge, so this always works.
void shiftModuleRow(int dir) {
	ModuleWidget* mw = focusedModule();
	if (!mw)
		return;
	RackWidget* rack = APP->scene->rack;
	rack->updateModuleOldPositions();
	rack->setModulePosForce(mw, mw->box.pos.plus(math::Vec(0, dir * RACK_GRID_HEIGHT)));
	history::ComplexAction* h = rack->getModuleDragAction();
	if (h->isEmpty())
		delete h;
	else
		APP->history->push(h);

	// Say where it landed: its neighbours in the new row
	math::Rect box = mw->getGridBox();
	ModuleWidget* left = NULL;
	ModuleWidget* right = NULL;
	for (ModuleWidget* o : rack->getModules()) {
		if (o == mw || isOurs(o))
			continue;
		math::Rect ob = o->getGridBox();
		if (ob.getTop() != box.getTop())
			continue;
		if (ob.getLeft() < box.getLeft() && (!left || ob.getLeft() > left->getGridBox().getLeft()))
			left = o;
		if (ob.getLeft() > box.getLeft() && (!right || ob.getLeft() < right->getGridBox().getLeft()))
			right = o;
	}
	std::string msg = moduleName(mw) + (dir < 0 ? " moved up" : " moved down");
	if (left && right)
		msg += ", between " + moduleName(left) + " and " + moduleName(right) + ".";
	else if (left)
		msg += ", after " + moduleName(left) + ", at the end of the row.";
	else if (right)
		msg += ", before " + moduleName(right) + ", at the start of the row.";
	else
		msg += ", alone in its row.";
	announce(msg);
}

// Control+F1: Rack's key for opening a module's user manual, on the
// focused module rather than the one under the mouse pointer
void openManual() {
	ModuleWidget* mw = focusedModule();
	if (!mw)
		return;
	std::string url = mw->model->getManualUrl();
	if (url.empty()) {
		announce(moduleName(mw) + " has no user manual. Its developer may have a website: see Info in its module menu, Control+Enter.");
		return;
	}
	announce("Opening the user manual for " + moduleName(mw) + ".");
	system::openBrowser(url);
}

// Control+F4: Rack's key for zooming the view to a module, on the focused
// module rather than the one under the mouse pointer. Lets a sighted helper
// see what the screen reader is on.
void zoomToModule() {
	ModuleWidget* mw = focusedModule();
	if (!mw)
		return;
	APP->scene->rackScroll->zoomToBound(mw->getBox());
	announce("Zoomed to " + moduleName(mw) + ".");
}

// Control+Shift+R: give the focused module a name of its own, or remove it
void renameModule() {
	ModuleWidget* mw = focusedModule();
	if (!mw)
		return;
	int64_t id = mw->module->id;
	std::string model = mw->model->name;
	std::string old = customName(id);
	ValuePrompt p;
	p.title = "Rename " + moduleName(mw);
	p.prompt = "Name for this " + model + ". Leave it empty to call it " + model + " again:";
	p.initial = old;
	p.apply = [id, model, old](const std::string& typed, int choice) -> std::string {
		ModuleWidget* mw = APP->scene->rack->getModule(id);
		if (!mw) {
			announce("This module no longer exists. It may have been removed.");
			return "";
		}
		std::string name = trim(typed);
		if (name == old)
			return "";
		std::string before = moduleName(mw);
		setCustomName(id, name);
		RenameAction* h = new RenameAction;
		h->name = "rename module";
		h->moduleId = id;
		h->oldName = old;
		h->newName = name;
		APP->history->push(h);
		describe();
		if (name.empty())
			announce(before + " is called " + moduleName(mw) + " again.");
		else
			announce(before + " renamed " + moduleName(mw) + ".");
		return "";
	};
	platformPromptValue(p);
}

// Same steps as Rack's module browser (chooseModel in Browser.cpp), but
// placed just after the focused module instead of at the mouse pointer.
void addModel(plugin::Model* model) {
	RackWidget* rack = APP->scene->rack;
	ModuleWidget* after = focusedModule();
	if (!after) {
		// Nothing focused: after the last module, if there is one
		std::vector<ModuleWidget*> mods = modulesInOrder();
		if (!mods.empty())
			after = mods.back();
	}

	history::ComplexAction* h = new history::ComplexAction;
	h->name = "add module";
	engine::Module* module = model->createModule();
	APP->engine->addModule(module);
	ModuleWidget* mw = model->createModuleWidget(module);
	rack->deselectAll();
	rack->updateModuleOldPositions();
	if (after)
		rack->setModulePosForce(mw, after->box.pos.plus(math::Vec(after->box.size.x, 0)));
	else
		rack->setModulePosNearest(mw, RACK_OFFSET);
	rack->addModule(mw);
	h->push(rack->getModuleDragAction());
	mw->loadTemplate();
	history::ModuleAdd* ha = new history::ModuleAdd;
	ha->setModule(mw);
	h->push(ha);
	APP->history->push(h);

	describe();
	if (accesskit_node_id first = firstItemOf(module->id))
		S.focusId = first;
	std::string text = "Added " + moduleLabel(module) + " by " + model->plugin->brand;
	if (after)
		text += ", after " + moduleName(after);
	S.quietUntil = system::getTime() + 0.5;
	announce(text + ".");
}

// --- Selecting several modules ---

// The selected modules in Tab order, leaving out our own Access module
std::vector<ModuleWidget*> selectedModules() {
	std::vector<ModuleWidget*> out;
	for (ModuleWidget* mw : modulesInOrder())
		if (APP->scene->rack->isSelected(mw))
			out.push_back(mw);
	return out;
}

std::string selectedCount(int n) {
	if (n == 0)
		return "No modules are selected.";
	return n == 1 ? "1 module is selected." : string::f("%d modules are selected.", n);
}

std::string modulesText(int n) {
	return n == 1 ? "1 selected module" : string::f("%d selected modules", n);
}

// Control+Space: select the focused module, or deselect it, as Shift+click
// does in Rack
void toggleSelected() {
	ModuleWidget* mw = focusedModule();
	if (!mw) {
		announce("No module has focus.");
		return;
	}
	RackWidget* rack = APP->scene->rack;
	bool sel = !rack->isSelected(mw);
	rack->select(mw, sel);
	refresh();
	announce(moduleName(mw) + (sel ? " selected. " : " deselected. ") + selectedCount((int) selectedModules().size()));
}

// Control+Shift+Space: say which modules are selected
void describeSelection() {
	std::vector<ModuleWidget*> sel = selectedModules();
	if (sel.empty()) {
		announce("No modules are selected.");
		return;
	}
	std::string list;
	for (size_t i = 0; i < sel.size(); i++)
		list += (i ? ", " : "") + moduleName(sel[i]);
	announce((sel.size() == 1 ? std::string("1 module selected: ") : string::f("%d modules selected: ", (int) sel.size())) + list + ".");
}

// Control+A, as in Rack
void selectAllModules() {
	RackWidget* rack = APP->scene->rack;
	rack->selectAll();
	// Never our own Access module, so deleting everything leaves it alone
	for (ModuleWidget* mw : rack->getModules())
		if (isOurs(mw))
			rack->select(mw, false);
	int n = (int) selectedModules().size();
	refresh();
	if (n == 0)
		announce("The patch has no modules to select.");
	else
		announce(n == 1 ? "The only module is selected." : string::f("All %d modules selected.", n));
}

// Control+Shift+A, as in Rack
void deselectAllModules() {
	RackWidget* rack = APP->scene->rack;
	bool had = rack->hasSelection();
	rack->deselectAll();
	refresh();
	announce(had ? "Selection cleared. No modules are selected." : "No modules were selected.");
}

void placePasted(const std::vector<ModuleWidget*>& pasted, ModuleWidget* after);
void announcePlaced(const std::vector<ModuleWidget*>& pasted, ModuleWidget* after, const std::string& verb, bool selected);

// Rack's selection commands, used by the module keys while modules are
// selected, as in Rack
void selectionAction(ModuleOp op) {
	RackWidget* rack = APP->scene->rack;
	std::vector<ModuleWidget*> sel = selectedModules();
	int n = (int) sel.size();
	if (n == 0) {
		announce("No modules are selected.");
		return;
	}
	std::string what = modulesText(n);
	switch (op) {
	case OP_INITIALIZE:
		rack->resetSelectionAction();
		announce(what + " initialized.");
		break;
	case OP_RANDOMIZE:
		rack->randomizeSelectionAction();
		announce(what + " randomized.");
		break;
	case OP_DISCONNECT:
		rack->disconnectSelectionAction();
		announce(what + " disconnected from all their cables.");
		break;
	case OP_BYPASS: {
		bool bypassed = rack->isSelectionBypassed();
		rack->bypassSelectionAction(!bypassed);
		announce(what + (bypassed ? " no longer bypassed." : " bypassed."));
		break;
	}
	case OP_DUPLICATE:
	case OP_DUPLICATE_CABLES: {
		std::set<int64_t> before;
		for (ModuleWidget* m : rack->getModules())
			if (m->module)
				before.insert(m->module->id);
		ModuleWidget* last = sel.back();
		rack->cloneSelectionAction(op == OP_DUPLICATE_CABLES);
		std::vector<ModuleWidget*> copies;
		for (ModuleWidget* m : rack->getModules())
			if (m->module && !before.count(m->module->id))
				copies.push_back(m);
		if (copies.empty()) {
			announce("Nothing was duplicated.");
			return;
		}
		// Rack puts the copies at the mouse pointer; we put them after the
		// last selected module. As in Rack, the copies become the selection.
		placePasted(copies, last);
		announcePlaced(copies, last, op == OP_DUPLICATE_CABLES ? "Duplicated with cables:" : "Duplicated:", true);
		break;
	}
	case OP_DELETE: {
		// If focus is on a module being deleted, it moves to the next
		// unselected module, or the previous one
		ModuleWidget* focused = focusedModule();
		bool moveFocus = focused && rack->isSelected(focused);
		int64_t target = -1;
		if (moveFocus) {
			std::vector<ModuleWidget*> mods = modulesInOrder();
			auto it = std::find(mods.begin(), mods.end(), focused);
			for (auto j = it; j != mods.end() && target < 0; ++j)
				if (!rack->isSelected(*j))
					target = (*j)->module->id;
			for (auto j = it; j != mods.begin() && target < 0;) {
				--j;
				if (!rack->isSelected(*j))
					target = (*j)->module->id;
			}
		}
		rack->deleteSelectionAction();
		describe();
		if (moveFocus) {
			accesskit_node_id first = (target >= 0) ? firstItemOf(target) : 0;
			S.focusId = first ? first : (S.order.empty() ? ROOT_ID : S.order[0]);
		}
		announce("Deleted " + what + "." + (S.order.empty() ? " The patch has no other modules. Press Enter to add one." : ""));
		break;
	}
	}
}

// --- Cable colours ---

// Control+Shift+C, or "Speak cable colours" in the View menu
void toggleCableColours() {
	speakCableColours = !speakCableColours;
	refresh();
	announce(speakCableColours ? "Cable colours on." : "Cable colours off.");
}

// --- CPU meter ---

// F3: Rack's key for showing each module's CPU use on its panel, which
// plugins can't read. We say whether it is on or off, for a sighted helper.
void toggleCpuMeter() {
	settings::cpuMeter ^= true;
	announce(settings::cpuMeter ? "CPU meters shown on modules." : "CPU meters hidden.");
}

// Control+Shift+F3: the whole engine's CPU use, as in Rack's menu bar
void speakCpu() {
	double avg = APP->engine->getMeterAverage() * 100.0;
	double peak = APP->engine->getMeterMax() * 100.0;
	announce(string::f("CPU %.1f%% average, %.1f%% peak.", avg, peak));
}

// --- Undo and redo ---

// The name of an output or input, such as "VCO Sine output", if its module
// exists
std::string portText(int64_t moduleId, int portId, bool output) {
	ModuleWidget* mw = APP->scene->rack->getModule(moduleId);
	if (!mw || !mw->module)
		return "";
	engine::PortInfo* info = NULL;
	if (output && portId >= 0 && portId < (int) mw->module->outputInfos.size())
		info = mw->module->outputInfos[portId];
	if (!output && portId >= 0 && portId < (int) mw->module->inputInfos.size())
		info = mw->module->inputInfos[portId];
	return moduleName(mw) + " " + (info ? info->getFullName() : (output ? "output" : "input"));
}

// What an undo step was done to, such as "VCO Frequency" or "from VCO Sine
// output to VCF Audio input", or "" if it isn't about one thing. Called
// while the modules involved exist.
void actionSubject(history::Action* a, std::set<int64_t>& modules, std::string& detail, int& count) {
	if (history::ComplexAction* c = dynamic_cast<history::ComplexAction*>(a)) {
		for (history::Action* sub : c->actions)
			actionSubject(sub, modules, detail, count);
		return;
	}
	if (history::CableAdd* ca = dynamic_cast<history::CableAdd*>(a)) {
		count++;
		std::string from = portText(ca->outputModuleId, ca->outputId, true);
		std::string to = portText(ca->inputModuleId, ca->inputId, false);
		if (!from.empty() && !to.empty())
			detail = "from " + from + " to " + to;
		return;
	}
	if (history::ParamChange* pc = dynamic_cast<history::ParamChange*>(a)) {
		modules.insert(pc->moduleId);
		ModuleWidget* mw = APP->scene->rack->getModule(pc->moduleId);
		if (mw && mw->module && pc->paramId >= 0 && pc->paramId < (int) mw->module->paramQuantities.size()) {
			count++;
			detail = moduleName(mw) + " " + mw->module->paramQuantities[pc->paramId]->getLabel();
		}
		return;
	}
	if (history::ModuleAction* ma = dynamic_cast<history::ModuleAction*>(a))
		modules.insert(ma->moduleId);
}

std::string describeAction(history::Action* a) {
	std::set<int64_t> modules;
	std::string detail;
	int count = 0;
	actionSubject(a, modules, detail, count);
	// One cable or control: name it. Otherwise one module: name that.
	if (count == 1 && !detail.empty())
		return detail;
	if (count == 0 && modules.size() == 1) {
		ModuleWidget* mw = APP->scene->rack->getModule(*modules.begin());
		if (mw)
			return moduleName(mw);
	}
	return "";
}

// Control+Z and Control+Shift+Z: Rack's undo and redo, saying what was
// undone or redone, and the focused control's new value if it changed
void undoRedo(bool redo) {
	history::State* hs = APP->history;
	if (redo ? !hs->canRedo() : !hs->canUndo()) {
		announce(redo ? "Nothing to redo." : "Nothing to undo.");
		return;
	}
	history::Action* a = hs->actions[redo ? hs->actionIndex : hs->actionIndex - 1];
	std::string name = a->name;
	// Name what it acts on both before and after, since an undo can remove
	// or bring back the modules involved
	std::string subject = describeAction(a);
	accesskit_node_id focus = S.focusId;
	std::string oldValue = focusedValue();
	if (redo)
		hs->redo();
	else
		hs->undo();
	describe();
	if (subject.empty())
		subject = describeAction(a);
	// Our own steps are named after the control, as in "change Frequency",
	// so "VCO Frequency" becomes just "VCO"
	size_t space = name.find(' ');
	if (space != std::string::npos) {
		std::string rest = " " + name.substr(space + 1);
		if (subject.size() > rest.size() && subject.compare(subject.size() - rest.size(), rest.size(), rest) == 0)
			subject.erase(subject.size() - rest.size());
	}
	std::string msg = std::string(redo ? "Redo " : "Undo ") + name;
	if (!subject.empty() && name.find(subject) == std::string::npos)
		msg += ", " + subject;
	msg += ".";
	if (S.focusId == focus) {
		std::string value = focusedValue();
		if (!value.empty() && value != oldValue)
			msg += " " + value;
	}
	S.quietUntil = system::getTime() + 0.5;
	announce(msg);
}

// --- Copy and paste ---

// Control+C: Rack copies its selection if there is one, otherwise the module
// under the mouse pointer. We copy the focused module instead of that one.
void copyModule() {
	RackWidget* rack = APP->scene->rack;
	if (rack->hasSelection()) {
		size_t n = rack->getSelected().size();
		rack->copyClipboardSelection();
		announce(n == 1 ? "Copied 1 selected module." : string::f("Copied %d selected modules.", (int) n));
		return;
	}
	ModuleWidget* mw = focusedModule();
	if (!mw) {
		announce("No module has focus, so nothing was copied.");
		return;
	}
	mw->copyClipboard();
	announce("Copied " + moduleName(mw) + ".");
}

void announcePlaced(const std::vector<ModuleWidget*>& pasted, ModuleWidget* after, const std::string& verb, bool selected);

// Puts freshly pasted modules just after `after` in its row, keeping their
// layout, and shoving other modules aside as Control+B does. The move goes
// into the paste's own undo step.
void placePasted(const std::vector<ModuleWidget*>& pasted, ModuleWidget* after) {
	RackWidget* rack = APP->scene->rack;
	math::Vec anchor(0, 0);  // grid position of the block's top left
	if (after) {
		math::Rect b = after->getGridBox();
		anchor = math::Vec(b.getRight(), b.getTop());
	}
	math::Vec minPos(INFINITY, INFINITY);
	for (ModuleWidget* mw : pasted)
		minPos = minPos.min(mw->getGridBox().pos);
	struct Placing { ModuleWidget* mw; math::Vec offset; };
	std::vector<Placing> order;
	for (ModuleWidget* mw : pasted)
		order.push_back({mw, mw->getGridBox().pos.minus(minPos)});
	std::sort(order.begin(), order.end(), [](const Placing& a, const Placing& b) {
		return a.offset.y != b.offset.y ? a.offset.y < b.offset.y : a.offset.x < b.offset.x;
	});

	rack->updateModuleOldPositions();
	// Park them out of the way first, so placing one doesn't shove another
	for (size_t i = 0; i < order.size(); i++)
		order[i].mw->setGridPosition(math::Vec(0, 100000 + (float) i));
	// Left to right, row by row, so each shoves only modules to its right
	for (const Placing& p : order)
		rack->setModulePosForce(p.mw, anchor.plus(p.offset).mult(RACK_GRID_SIZE).plus(RACK_OFFSET));

	history::ComplexAction* move = rack->getModuleDragAction();
	history::State* hs = APP->history;
	history::ComplexAction* paste = NULL;
	if (hs->actionIndex > 0 && hs->actionIndex <= (int) hs->actions.size())
		paste = dynamic_cast<history::ComplexAction*>(hs->actions[hs->actionIndex - 1]);
	if (move->isEmpty())
		delete move;
	else if (paste)
		paste->push(move);
	else
		hs->push(move);
}

// Control+V, and "Paste as new module" in the module menu (asNew).
// Rack pastes a copied module's settings onto a module of the same kind
// under the mouse pointer, and otherwise adds the copy at the pointer. We
// do the same with the focused module standing in for the pointer.
void pasteModules(bool asNew) {
	RackWidget* rack = APP->scene->rack;
	const char* text = glfwGetClipboardString(APP->window->win);
	json_t* rootJ = text ? json_loads(text, 0, NULL) : NULL;
	if (!rootJ || !json_is_object(rootJ)) {
		if (rootJ)
			json_decref(rootJ);
		announce("The clipboard has no copied module. Copy one first with Control+C.");
		return;
	}
	DEFER({json_decref(rootJ);});

	ModuleWidget* focused = focusedModule();
	json_t* modulesJ = json_object_get(rootJ, "modules");
	bool single = !modulesJ;
	if (single && !json_object_get(rootJ, "model")) {
		announce("The clipboard has no copied module. Copy one first with Control+C.");
		return;
	}

	// One module of the same kind as the focused one: paste its settings
	if (single && !asNew && focused && focused->module) {
		const char* pluginSlug = json_string_value(json_object_get(rootJ, "plugin"));
		const char* modelSlug = json_string_value(json_object_get(rootJ, "model"));
		if (pluginSlug && modelSlug && focused->model->plugin->slug == pluginSlug && focused->model->slug == modelSlug) {
			json_t* copyJ = json_deep_copy(rootJ);
			bool ok = focused->pasteJsonAction(copyJ);
			json_decref(copyJ);
			S.quietUntil = system::getTime() + 0.5;
			if (ok)
				announce("Pasted settings into " + moduleName(focused) + ".");
			else
				announce("Could not paste settings into " + moduleName(focused) + ". Rack's log may say why.");
			return;
		}
	}

	// Otherwise add the copies, using Rack's own paste for a selection. A
	// single module is wrapped up as a selection of one.
	json_t* selJ = NULL;
	if (single) {
		json_t* moduleJ = json_deep_copy(rootJ);
		if (!json_object_get(moduleJ, "id"))
			json_object_set_new(moduleJ, "id", json_integer(0));
		json_object_set_new(moduleJ, "pos", json_pack("[i, i]", 0, 0));
		selJ = json_pack("{s: [o], s: []}", "modules", moduleJ, "cables");
	}
	else {
		selJ = json_deep_copy(rootJ);
	}
	DEFER({json_decref(selJ);});

	ModuleWidget* after = focused;
	std::set<int64_t> before;
	for (ModuleWidget* m : rack->getModules())
		if (m->module)
			before.insert(m->module->id);
	if (!after) {
		std::vector<ModuleWidget*> mods = modulesInOrder();
		if (!mods.empty())
			after = mods.back();
	}

	rack->pasteJsonAction(selJ);
	std::vector<ModuleWidget*> pasted;
	for (ModuleWidget* m : rack->getModules())
		if (m->module && !before.count(m->module->id))
			pasted.push_back(m);
	if (pasted.empty()) {
		announce("Nothing was pasted. The copied modules may come from plugins that are not installed.");
		return;
	}
	placePasted(pasted, after);
	// Like Rack: a pasted group stays selected, a single module doesn't
	if (single)
		rack->deselectAll();
	announcePlaced(pasted, after, "Pasted", !single);
}

// Describes modules just added by a paste or duplicate, moves focus to the
// first of them and says what happened
void announcePlaced(const std::vector<ModuleWidget*>& pasted, ModuleWidget* after, const std::string& verb, bool selected) {
	RackWidget* rack = APP->scene->rack;
	describe();
	S.quietUntil = system::getTime() + 0.5;
	// Focus the first pasted module in Tab order, and list them in that order
	std::vector<std::string> names;
	accesskit_node_id first = 0;
	std::set<int64_t> done;
	std::set<int64_t> pastedIds;
	for (ModuleWidget* m : pasted)
		pastedIds.insert(m->module->id);
	for (accesskit_node_id id : S.order) {
		int64_t m = S.items[id].moduleId;
		if (!pastedIds.count(m) || done.count(m))
			continue;
		done.insert(m);
		if (!first)
			first = id;
		if (ModuleWidget* mw = rack->getModule(m))
			names.push_back(moduleName(mw));
	}
	if (first)
		S.focusId = first;
	std::string where = after ? " after " + moduleName(after) : "";
	if (pasted.size() == 1) {
		announce(verb + " " + moduleName(pasted[0]) + where + ".");
	}
	else {
		std::string list;
		for (size_t i = 0; i < names.size(); i++)
			list += (i ? ", " : "") + names[i];
		announce(verb + string::f(" %d modules", (int) pasted.size()) + where + ": " + list + "."
			+ (selected ? " They are selected." : ""));
	}
}

// --- Module browser: a search, then a list of matches ---

std::string lastSearch;  // kept between uses of the browser

std::string modelText(plugin::Model* m) {
	std::string s = m->name + ", " + m->plugin->brand;
	if (!m->description.empty())
		s += ". " + m->description;
	return s;
}

// Control+B, or Enter when nothing has focus
void openBrowser() {
	ModuleWidget* after = focusedModule();
	std::vector<plugin::Model*> all;  // sorted by brand, then name
	for (plugin::Plugin* p : plugin::plugins) {
		if (p == pluginInstance)
			continue;
		for (plugin::Model* m : p->models) {
			if (!m->hidden)
				all.push_back(m);
		}
	}
	std::sort(all.begin(), all.end(), [](plugin::Model* x, plugin::Model* y) {
		std::string bx = string::lowercase(x->plugin->brand), by = string::lowercase(y->plugin->brand);
		if (bx != by)
			return bx < by;
		return string::lowercase(x->name) < string::lowercase(y->name);
	});
	// Lower case text to search, for each module
	std::vector<std::string> haystacks;
	for (plugin::Model* m : all) {
		std::string s = m->plugin->brand + " " + m->plugin->name + " " + m->name + " " + m->slug + " " + m->description;
		for (int tagId : m->tagIds)
			s += " " + tag::getTag(tagId);
		haystacks.push_back(string::lowercase(s));
	}

	ModulePrompt p;
	p.title = after ? "Add a module after " + moduleName(after) : "Add a module";
	p.search = lastSearch;
	// Every word typed must appear somewhere in the module's text
	p.filter = [&](const std::string& search, std::vector<int>& indices, std::vector<std::string>& texts) {
		indices.clear();
		texts.clear();
		std::vector<std::string> words = string::split(string::lowercase(trim(search)), " ");
		for (size_t i = 0; i < all.size(); i++) {
			bool match = true;
			for (const std::string& w : words)
				if (!w.empty() && haystacks[i].find(w) == std::string::npos)
					match = false;
			if (match) {
				indices.push_back((int) i);
				texts.push_back(modelText(all[i]));
			}
		}
	};
	// Control+F1, as in Rack's browser
	p.openManual = [&](int i) -> std::string {
		if (i < 0 || i >= (int) all.size())
			return "";
		std::string url = all[i]->getManualUrl();
		if (url.empty())
			return all[i]->name + " has no user manual. Its developer may have a website, listed under Info in its module menu once it is added.";
		system::openBrowser(url);
		return "";
	};
	bool chosen = platformChooseModule(p);
	lastSearch = p.search;
	if (chosen && p.chosen >= 0 && p.chosen < (int) all.size())
		addModel(all[p.chosen]);
}

// --- MIDI-Map ---
//
// Rack's MIDI-Map module learns a mapping when you click one of its slots,
// click a control, and move a controller. Its internals aren't open to
// plugins, so we do what the mouse does: select the empty slot, mark the
// control as touched, and deselect the slot. The slots are found by their
// widgets, so a change to MIDI-Map in a later Rack could stop this working;
// then we say so.

bool isMidiMap(ModuleWidget* mw) {
	return mw && mw->model && mw->model->plugin && mw->model->plugin->slug == "Core" && mw->model->slug == "MIDI-Map";
}

// MIDI-Map's slots, in order: the text displays in its scrolling list
std::vector<app::LedDisplayChoice*> midiMapSlots(ModuleWidget* mw) {
	std::vector<app::LedDisplayChoice*> out;
	std::function<void(widget::Widget*)> find = [&](widget::Widget* w) {
		if (app::LedDisplayChoice* c = dynamic_cast<app::LedDisplayChoice*>(w)) {
			if (c->getAncestorOfType<ui::ScrollWidget>())
				out.push_back(c);
		}
		for (widget::Widget* child : w->children)
			find(child);
	};
	find(mw);
	return out;
}

std::string slotText(app::LedDisplayChoice* c) {
	// MIDI-Map sets the text each frame
	c->step();
	return c->text;
}

// The first MIDI-Map module in Tab order
ModuleWidget* findMidiMap() {
	for (ModuleWidget* mw : modulesInOrder())
		if (isMidiMap(mw))
			return mw;
	return NULL;
}

// What a right-click on a slot does: clear its mapping
void clearMidiMapSlot(app::LedDisplayChoice* c) {
	widget::EventContext context;
	widget::Widget::ButtonEvent e;
	e.context = &context;
	e.pos = math::Vec(1, 1);
	e.button = GLFW_MOUSE_BUTTON_RIGHT;
	e.action = GLFW_PRESS;
	e.mods = 0;
	c->onButton(e);
}

// Stops any slot of this MIDI-Map learning, as clicking elsewhere does
void stopMidiMapLearning(const std::vector<app::LedDisplayChoice*>& slots) {
	for (app::LedDisplayChoice* c : slots)
		if (APP->event->getSelectedWidget() == c)
			APP->event->setSelectedWidget(NULL);
}

// "Map to MIDI controller" in a control's menu
void mapToMidi() {
	auto it = S.items.find(S.focusId);
	app::ParamWidget* pw = NULL;
	if (it == S.items.end() || !paramFor(it->second, &pw) || !pw) {
		announce("Move to a knob, switch or button first.");
		return;
	}
	ModuleWidget* mm = findMidiMap();
	if (!mm) {
		announce("This patch has no MIDI-Map module. Add one with Control+B, choose your controller in its menu with Control+Enter, then try again.");
		return;
	}
	std::vector<app::LedDisplayChoice*> slots = midiMapSlots(mm);
	int slot = -1;
	for (int i = 0; i < (int) slots.size(); i++) {
		if (!slots[i]->visible)
			continue;
		std::string t = slotText(slots[i]);
		if (t == "Unmapped" || t == "Mapping...") {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		announce("Could not find an empty slot on " + moduleName(mm) + ". It may be full, or this version of Rack may have changed it.");
		return;
	}
	std::string what = moduleName(pw->getAncestorOfType<ModuleWidget>()) + " " + paramFor(it->second)->getLabel();
	// Click the slot, then the control, as the mouse would
	APP->event->setSelectedWidget(slots[slot]);
	APP->scene->rack->setTouchedParam(pw);
	APP->event->setSelectedWidget(NULL);
	S.midiMapModule = mm->module->id;
	S.midiMapSlot = slot;
	S.midiMapWhat = what;
	announce("Mapping " + what + ". Move a knob or slider on your MIDI controller now, or press Escape to cancel.");
}

// Escape while waiting: clear the half-made mapping
void cancelMidiMap() {
	ModuleWidget* mm = APP->scene->rack->getModule(S.midiMapModule);
	if (mm) {
		std::vector<app::LedDisplayChoice*> slots = midiMapSlots(mm);
		if (S.midiMapSlot >= 0 && S.midiMapSlot < (int) slots.size()) {
			clearMidiMapSlot(slots[S.midiMapSlot]);
			stopMidiMapLearning(slots);
		}
	}
	S.midiMapModule = -1;
	S.midiMapSlot = -1;
	announce("Mapping cancelled.");
}

// From poll(): has the controller been moved yet?
void checkMidiMap() {
	if (S.midiMapModule < 0)
		return;
	ModuleWidget* mm = APP->scene->rack->getModule(S.midiMapModule);
	std::vector<app::LedDisplayChoice*> slots = mm ? midiMapSlots(mm) : std::vector<app::LedDisplayChoice*>();
	if (S.midiMapSlot < 0 || S.midiMapSlot >= (int) slots.size()) {
		S.midiMapModule = -1;
		announce("Mapping cancelled, because the MIDI-Map module was removed.");
		return;
	}
	std::string t = slotText(slots[S.midiMapSlot]);
	if (t.compare(0, 2, "CC") != 0)
		return;
	// MIDI-Map moves on to learn its next slot; stop that, as clicking
	// elsewhere would
	stopMidiMapLearning(slots);
	int cc = std::atoi(t.c_str() + 2);
	S.midiMapModule = -1;
	S.midiMapSlot = -1;
	announce(S.midiMapWhat + string::f(" is now mapped to controller CC %d.", cc));
}

// --- Menus ---

// The keyboard shortcut name Rack uses for its "Ctrl" keys: Ctrl, or Cmd on
// a Mac
std::string ctrlKey(const std::string& key) {
	return std::string(RACK_MOD_CTRL_NAME) + "+" + key;
}

MenuSpec menuItem(const std::string& text, const std::string& shortcut, std::function<void()> action) {
	MenuSpec e;
	e.text = text;
	e.shortcut = shortcut;
	e.action = action;
	return e;
}

MenuSpec menuSeparator() {
	MenuSpec e;
	e.kind = MenuSpec::SEPARATOR;
	return e;
}

MenuSpec menuLabel(const std::string& text) {
	MenuSpec e;
	e.kind = MenuSpec::LABEL;
	e.text = text;
	e.disabled = true;
	return e;
}

// Rack's own menus, opened out of sight so their items can be listed in
// ours. Rack's menu widgets stay alive until this is destroyed, so a chosen
// item can be run exactly as a click would run it.
struct RackMenus {
	std::vector<ui::MenuOverlay*> overlays;
	std::vector<ui::Menu*> childMenus;

	~RackMenus() {
		for (ui::Menu* m : childMenus)
			delete m;
		for (ui::MenuOverlay* o : overlays)
			o->requestDelete();
	}

	// Runs make(), which should open a Rack menu (as a click would), and
	// returns that menu
	template <typename F>
	ui::Menu* capture(F make) {
		size_t before = APP->scene->children.size();
		make();
		if (APP->scene->children.size() <= before)
			return NULL;
		ui::MenuOverlay* overlay = dynamic_cast<ui::MenuOverlay*>(APP->scene->children.back());
		if (!overlay)
			return NULL;
		overlays.push_back(overlay);
		return overlay->children.empty() ? NULL : dynamic_cast<ui::Menu*>(overlay->children.front());
	}
};

std::string removeAll(std::string s, const std::string& what) {
	size_t pos;
	while ((pos = s.find(what)) != std::string::npos)
		s.erase(pos, what.size());
	return s;
}

// Runs an item from one of Rack's menus. In a module's menu, Rack's standard
// items use our versions, which say what happened and keep focus somewhere
// sensible.
void selectionAction(ModuleOp op);
void selectAllModules();
void deselectAllModules();

// Where a converted Rack menu came from, which decides what its standard
// items act on
enum MenuSource { FROM_RACK = 0, FROM_MODULE = 1, FROM_SELECTION = 2, FROM_PARAM = 3 };

void runRackItem(ui::MenuItem* mi, int source) {
	// Rack's Edit menu: Undo and Redo, said like Control+Z and
	// Control+Shift+Z. Their text changes with the action, so they are
	// known by their shortcuts.
	if (mi->rightText == widget::getKeyCommandName(GLFW_KEY_Z, RACK_MOD_CTRL)) {
		undoRedo(false);
		return;
	}
	if (mi->rightText == widget::getKeyCommandName(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
		undoRedo(true);
		return;
	}
	if (source == FROM_SELECTION) {
		std::string text = trim(removeAll(mi->text, "└"));
		const std::pair<const char*, ModuleOp> ops[] = {
			{"RackWidget.initialize", OP_INITIALIZE},
			{"RackWidget.randomize", OP_RANDOMIZE},
			{"RackWidget.disconnectCables", OP_DISCONNECT},
			{"RackWidget.bypass", OP_BYPASS},
			{"RackWidget.duplicate", OP_DUPLICATE},
			{"RackWidget.duplicateWithCables", OP_DUPLICATE_CABLES},
			{"RackWidget.delete", OP_DELETE},
		};
		for (const auto& op : ops) {
			if (text == string::translate(op.first)) {
				selectionAction(op.second);
				return;
			}
		}
		if (text == string::translate("RackWidget.selectAll")) { selectAllModules(); return; }
		if (text == string::translate("RackWidget.deselect")) { deselectAllModules(); return; }
		if (text == string::translate("RackWidget.copy")) { copyModule(); return; }
		if (text == string::translate("RackWidget.paste")) { pasteModules(false); return; }
	}
	if (source == FROM_MODULE) {
		std::string text = trim(removeAll(mi->text, "└"));
		const std::pair<const char*, ModuleOp> ops[] = {
			{"ModuleWidget.initialize", OP_INITIALIZE},
			{"ModuleWidget.randomize", OP_RANDOMIZE},
			{"ModuleWidget.disconnectCables", OP_DISCONNECT},
			{"ModuleWidget.bypass", OP_BYPASS},
			{"ModuleWidget.duplicate", OP_DUPLICATE},
			{"ModuleWidget.duplicateWithCables", OP_DUPLICATE_CABLES},
			{"ModuleWidget.delete", OP_DELETE},
		};
		for (const auto& op : ops) {
			if (text == string::translate(op.first)) {
				moduleAction(op.second);
				return;
			}
		}
	}
	mi->doAction();
	refresh();
}

void convertMenu(std::vector<MenuSpec>& out, ui::Menu* menu, RackMenus& rm, int depth, int forModule);

// Converts one entry of a Rack menu
void convertEntry(std::vector<MenuSpec>& out, widget::Widget* w, RackMenus& rm, int depth, int forModule) {
	if (dynamic_cast<ui::MenuSeparator*>(w)) {
		out.push_back(menuSeparator());
	}
	else if (ui::MenuLabel* label = dynamic_cast<ui::MenuLabel*>(w)) {
		if (!label->text.empty())
			out.push_back(menuLabel(label->text));
	}
	else if (ui::MenuItem* mi = dynamic_cast<ui::MenuItem*>(w)) {
		// Some items work out their check mark in step()
		mi->step();
		std::string text = trim(removeAll(mi->text, "└"));
		// Rack shows this indented under Duplicate, as just "with cables"
		if (text == string::translate("ModuleWidget.duplicateWithCables"))
			text = string::translate("ModuleWidget.duplicate") + " " + text;
		else if (forModule == FROM_SELECTION && text == string::translate("RackWidget.duplicateWithCables"))
			text = string::translate("RackWidget.duplicate") + " " + text;
		std::string right = mi->rightText;
		bool checked = right.find(CHECKMARK_STRING) != std::string::npos;
		right = trim(removeAll(removeAll(right, CHECKMARK_STRING), RIGHT_ARROW));
		// Our key for deleting a module differs from Rack's
		if (forModule == FROM_MODULE && text == string::translate("ModuleWidget.delete"))
			right = ctrlKey("Delete");
		if (forModule == FROM_SELECTION && text == string::translate("RackWidget.delete"))
			right = ctrlKey("Delete");
		ui::Menu* child = (depth < 4) ? mi->createChildMenu() : NULL;
		// Some menus hold items with no text, drawn as decoration
		if (text.empty() && !child)
			return;
		if (child) {
			rm.childMenus.push_back(child);
			MenuSpec sub;
			sub.kind = MenuSpec::SUBMENU;
			sub.text = text;
			sub.disabled = mi->disabled;
			convertMenu(sub.children, child, rm, depth + 1, forModule);
			if (sub.children.empty())
				sub.children.push_back(menuLabel("Empty"));
			out.push_back(sub);
		}
		else {
			MenuSpec e = menuItem(text, right, [mi, forModule]() { runRackItem(mi, forModule); });
			e.checked = checked;
			e.disabled = mi->disabled;
			out.push_back(e);
		}
	}
	else if (ui::Slider* slider = dynamic_cast<ui::Slider*>(w)) {
		if (Quantity* q = slider->quantity)
			out.push_back(menuItem(q->getString() + "...", "", [q]() { enterQuantityValue(q); }));
	}
	else if (forModule == FROM_PARAM && dynamic_cast<ui::TextField*>(w)) {
		// The value field in a control's menu: "Type a value" does this
	}
	else if (ui::TextField* field = dynamic_cast<ui::TextField*>(w)) {
		// A text box in a menu, such as the Library's sign-in boxes
		std::string label = textFieldLabel(field);
		std::string text = label;
		if (!field->password && !field->text.empty())
			text += ": " + field->text;
		out.push_back(menuItem("Edit " + text + "...", "", [field, label]() { editTextField(field, label, false); }));
	}
}

void convertMenu(std::vector<MenuSpec>& out, ui::Menu* menu, RackMenus& rm, int depth, int forModule) {
	for (widget::Widget* w : menu->children)
		convertEntry(out, w, rm, depth, forModule);
}

// Converts a long Rack menu made of labelled sections (like Rack's audio
// and MIDI menus: a label, then choices) into one submenu per section,
// named after the label and the ticked choice, such as
// "Sample rate: 48000 Hz".
void convertSectioned(std::vector<MenuSpec>& out, ui::Menu* menu, RackMenus& rm) {
	MenuSpec section;
	bool inSection = false;
	std::string current;
	auto flush = [&]() {
		if (!inSection)
			return;
		if (section.children.empty())
			section.children.push_back(menuLabel("None available"));
		if (!current.empty())
			section.text += ": " + current;
		out.push_back(section);
		inSection = false;
		current.clear();
	};
	for (widget::Widget* w : menu->children) {
		if (ui::MenuLabel* label = dynamic_cast<ui::MenuLabel*>(w)) {
			flush();
			section = MenuSpec();
			section.kind = MenuSpec::SUBMENU;
			section.text = label->text;
			inSection = true;
			continue;
		}
		if (dynamic_cast<ui::MenuSeparator*>(w)) {
			flush();
			continue;
		}
		if (ui::MenuItem* mi = dynamic_cast<ui::MenuItem*>(w)) {
			mi->step();
			if (mi->rightText.find(CHECKMARK_STRING) != std::string::npos)
				current = trim(mi->text);
		}
		convertEntry(inSection ? section.children : out, w, rm, 1, false);
	}
	flush();
}

// The audio and MIDI ports behind a module's device displays, such as
// the panel display of Rack's Audio and MIDI modules, which open menus
// when clicked
void findDevicePorts(widget::Widget* w, std::vector<audio::Port*>& audioPorts, std::vector<midi::Port*>& midiPorts) {
	audio::Port* ap = NULL;
	midi::Port* mp = NULL;
	// Modules use different parts of Rack's displays (the small Audio 2 has
	// only a device choice), so look for any of them
	if (app::AudioDriverChoice* c = dynamic_cast<app::AudioDriverChoice*>(w))
		ap = c->port;
	else if (app::AudioDeviceChoice* c = dynamic_cast<app::AudioDeviceChoice*>(w))
		ap = c->port;
	else if (app::AudioSampleRateChoice* c = dynamic_cast<app::AudioSampleRateChoice*>(w))
		ap = c->port;
	else if (app::AudioBlockSizeChoice* c = dynamic_cast<app::AudioBlockSizeChoice*>(w))
		ap = c->port;
	else if (app::AudioButton* b = dynamic_cast<app::AudioButton*>(w))
		ap = b->port;
	else if (app::MidiDriverChoice* c = dynamic_cast<app::MidiDriverChoice*>(w))
		mp = c->port;
	else if (app::MidiDeviceChoice* c = dynamic_cast<app::MidiDeviceChoice*>(w))
		mp = c->port;
	else if (app::MidiChannelChoice* c = dynamic_cast<app::MidiChannelChoice*>(w))
		mp = c->port;
	else if (app::MidiButton* b = dynamic_cast<app::MidiButton*>(w))
		mp = b->port;
	if (ap && std::find(audioPorts.begin(), audioPorts.end(), ap) == audioPorts.end())
		audioPorts.push_back(ap);
	if (mp && std::find(midiPorts.begin(), midiPorts.end(), mp) == midiPorts.end())
		midiPorts.push_back(mp);
	for (widget::Widget* child : w->children)
		findDevicePorts(child, audioPorts, midiPorts);
}

// The module's menu: ours, the module's audio and MIDI device settings if it
// has any (from Rack's appendAudioMenu and appendMidiMenu), then Rack's own
// menu for the module
// MIDI-Map's mappings, with Unmap for each, for its module menu
void appendMidiMapEntries(std::vector<MenuSpec>& out, ModuleWidget* mw) {
	if (!isMidiMap(mw))
		return;
	std::vector<app::LedDisplayChoice*> slots = midiMapSlots(mw);
	int64_t id = mw->module->id;
	std::vector<MenuSpec> items;
	for (int i = 0; i < (int) slots.size(); i++) {
		if (!slots[i]->visible)
			continue;
		std::string t = slotText(slots[i]);
		if (t.empty() || t == "Unmapped" || t == "Mapping...")
			continue;
		MenuSpec e = menuItem("Unmap " + t, "", [id, i, t]() {
			ModuleWidget* mm = APP->scene->rack->getModule(id);
			std::vector<app::LedDisplayChoice*> slots = mm ? midiMapSlots(mm) : std::vector<app::LedDisplayChoice*>();
			if (i >= (int) slots.size()) {
				announce("That mapping no longer exists.");
				return;
			}
			clearMidiMapSlot(slots[i]);
			stopMidiMapLearning(slots);
			announce("Removed the mapping " + t + ".");
		});
		e.runBeforeClose = true;
		items.push_back(e);
	}
	out.push_back(menuSeparator());
	if (items.empty()) {
		out.push_back(menuLabel("No mappings yet. Use Map to MIDI controller in a control's menu."));
		return;
	}
	out.push_back(menuLabel(items.size() == 1 ? "1 mapping:" : string::f("%d mappings:", (int) items.size())));
	out.insert(out.end(), items.begin(), items.end());
}

std::vector<MenuSpec> moduleMenuEntries(ModuleWidget* mw, RackMenus& rm) {
	std::vector<MenuSpec> out;
	out.push_back(menuItem("Add a module after this one...", ctrlKey("B"), []() { openBrowser(); }));
	out.push_back(menuItem("Paste as new module", "", []() { pasteModules(true); }));
	appendMidiMapEntries(out, mw);
	out.push_back(menuItem("Move left", ctrlKey("Left"), []() { shiftModule(-1); }));
	out.push_back(menuItem("Move right", ctrlKey("Right"), []() { shiftModule(1); }));
	out.push_back(menuItem("Move up a row", ctrlKey("Up"), []() { shiftModuleRow(-1); }));
	out.push_back(menuItem("Move down a row", ctrlKey("Down"), []() { shiftModuleRow(1); }));
	out.push_back(menuItem("Rename...", ctrlKey("Shift+R"), []() { renameModule(); }));
	out.push_back(menuItem(APP->scene->rack->isSelected(mw) ? "Deselect" : "Select", "Control+Space", []() { toggleSelected(); }));

	std::vector<audio::Port*> audioPorts;
	std::vector<midi::Port*> midiPorts;
	findDevicePorts(mw, audioPorts, midiPorts);
	for (audio::Port* port : audioPorts) {
		ui::Menu* menu = new ui::Menu;
		rm.childMenus.push_back(menu);
		app::appendAudioMenu(menu, port);
		out.push_back(menuSeparator());
		convertSectioned(out, menu, rm);
	}
	for (midi::Port* port : midiPorts) {
		ui::Menu* menu = new ui::Menu;
		rm.childMenus.push_back(menu);
		app::appendMidiMenu(menu, port);
		out.push_back(menuSeparator());
		convertSectioned(out, menu, rm);
	}

	if (ui::Menu* menu = rm.capture([=]() { mw->createContextMenu(); })) {
		out.push_back(menuSeparator());
		convertMenu(out, menu, rm, 0, true);
	}
	return out;
}

void showMenu(const std::vector<MenuSpec>& entries) {
	float x = 0, y = 0;
	focusPoint(&x, &y);
	platformShowMenu(entries, x, y);
}

// Rack's menu for its selected modules, as a submenu, when any are selected
void appendSelectionSubmenu(std::vector<MenuSpec>& m, RackMenus& rm) {
	RackWidget* rack = APP->scene->rack;
	if (!rack->hasSelection())
		return;
	ui::Menu* menu = new ui::Menu;
	rm.childMenus.push_back(menu);
	rack->appendSelectionContextMenu(menu);
	MenuSpec sub;
	sub.kind = MenuSpec::SUBMENU;
	int n = (int) selectedModules().size();
	sub.text = n == 1 ? "Selection, 1 module" : string::f("Selection, %d modules", n);
	convertMenu(sub.children, menu, rm, 1, FROM_SELECTION);
	m.push_back(menuSeparator());
	m.push_back(sub);
}

// Adds a submenu for the focused item's module to the end of a menu
void appendModuleSubmenu(std::vector<MenuSpec>& m, RackMenus& rm) {
	ModuleWidget* mw = focusedModule();
	if (!mw)
		return;
	MenuSpec sub;
	sub.kind = MenuSpec::SUBMENU;
	sub.text = moduleName(mw) + " module";
	sub.shortcut = ctrlKey("Enter");
	sub.children = moduleMenuEntries(mw, rm);
	m.push_back(menuSeparator());
	m.push_back(sub);
	appendSelectionSubmenu(m, rm);
}

// Ctrl+Enter: the focused module's menu on its own
void moduleMenu() {
	ModuleWidget* mw = focusedModule();
	if (!mw)
		return;
	RackMenus rm;
	std::vector<MenuSpec> m = moduleMenuEntries(mw, rm);
	appendSelectionSubmenu(m, rm);
	showMenu(m);
}

// F10: Rack's menu bar (File, Edit, View, Engine, Library, Help) as one menu
// with a submenu for each. Each of Rack's menu buttons builds its menu when
// clicked, so we click them, out of sight, and convert the results.
void mainMenu() {
	RackMenus rm;
	std::vector<MenuSpec> m;
	const char* names[] = {"MenuBar.file", "MenuBar.edit", "MenuBar.view", "MenuBar.engine", "MenuBar.library", "MenuBar.help"};
	std::vector<ui::Button*> buttons;
	std::function<void(widget::Widget*)> find = [&](widget::Widget* w) {
		if (ui::Button* b = dynamic_cast<ui::Button*>(w))
			buttons.push_back(b);
		for (widget::Widget* c : w->children)
			find(c);
	};
	find(APP->scene->menuBar);
	for (const char* name : names) {
		std::string text = string::translate(name);
		for (ui::Button* b : buttons) {
			if (b->text != text)
				continue;
			ui::Menu* menu = rm.capture([=]() {
				widget::EventContext context;
				widget::Widget::ActionEvent e;
				e.context = &context;
				b->onAction(e);
			});
			if (!menu)
				break;
			MenuSpec sub;
			sub.kind = MenuSpec::SUBMENU;
			sub.text = text;
			sub.mnemonic = true;
			convertMenu(sub.children, menu, rm, 0, false);
			// Rack Access's own view option
			if (std::string(name) == "MenuBar.view") {
				sub.children.push_back(menuSeparator());
				MenuSpec e = menuItem("Speak cable colours", ctrlKey("Shift+C"), []() { toggleCableColours(); });
				e.checked = speakCableColours;
				sub.children.push_back(e);
			}
			m.push_back(sub);
			break;
		}
	}
	if (m.empty()) {
		announce("Could not find Rack's menus.");
		return;
	}
	showMenu(m);
}

void portMenu(PortWidget* pw) {
	std::vector<MenuSpec> m;
	if (!S.cableStart) {
		m.push_back(menuItem("Start a cable here", "Enter", []() { startCable(); }));
		// Rack's "New cable" colours
		if (!settings::cableColors.empty()) {
			MenuSpec sub;
			sub.kind = MenuSpec::SUBMENU;
			sub.text = "Start a cable here in a colour";
			for (size_t c = 0; c < settings::cableColors.size(); c++) {
				int colorId = (int) c;
				sub.children.push_back(menuItem(colorName(c), "", [colorId]() { startCable(colorId); }));
			}
			m.push_back(sub);
		}
	}
	else if (S.cableStart == S.focusId)
		m.push_back(menuItem("Cancel the cable started here", "Escape", []() { cancelCable(); }));
	else {
		m.push_back(menuItem("Connect the started cable here", "Enter", []() { connectCable(); }));
		m.push_back(menuItem("Cancel the started cable", "Escape", []() { cancelCable(); }));
	}
	// Cables are found again by id when chosen, in case anything changed
	std::vector<int64_t> cableIds;
	std::vector<std::string> names;
	for (CableWidget* cw : APP->scene->rack->getCompleteCablesOnPort(pw)) {
		PortWidget* other = otherEnd(cw, pw);
		if (!cw->cable || !other)
			continue;
		cableIds.push_back(cw->cable->id);
		names.push_back(portName(other));
	}
	if (!cableIds.empty()) {
		m.push_back(menuSeparator());
		for (size_t i = 0; i < cableIds.size(); i++) {
			int64_t id = cableIds[i];
			m.push_back(menuItem("Go to " + names[i], "", [id, pw]() {
				CableWidget* cw = APP->scene->rack->getCable(id);
				accesskit_node_id target = cw ? nodeForPort(otherEnd(cw, pw)) : 0;
				if (!target || !S.items.count(target))
					announce("That cable no longer exists.");
				else
					setFocus(target);
			}));
		}
		if (!S.cableStart) {
			m.push_back(menuSeparator());
			// The most recent cable is last, and is the one Shift+Enter takes
			for (size_t i = 0; i < cableIds.size(); i++) {
				int64_t id = cableIds[i];
				bool top = i + 1 == cableIds.size();
				m.push_back(menuItem("Move the cable to " + names[i] + "...", top ? "Shift+Enter" : "", [id]() { takeCable(id, false); }));
			}
			for (size_t i = 0; i < cableIds.size(); i++) {
				int64_t id = cableIds[i];
				m.push_back(menuItem("Copy the cable to " + names[i] + "...", "", [id]() { takeCable(id, true); }));
			}
		}
		// Rack's colour submenu for each cable on a port
		if (!settings::cableColors.empty()) {
			m.push_back(menuSeparator());
			for (size_t i = 0; i < cableIds.size(); i++) {
				int64_t id = cableIds[i];
				std::string name = names[i];
				CableWidget* cw = APP->scene->rack->getCable(id);
				MenuSpec sub;
				sub.kind = MenuSpec::SUBMENU;
				sub.text = "Colour of the cable to " + name;
				for (size_t c = 0; c < settings::cableColors.size(); c++) {
					NVGcolor color = settings::cableColors[c];
					std::string colour = colorName(c);
					MenuSpec e = menuItem(colour, "", [id, color, colour, name]() {
						CableWidget* cw = APP->scene->rack->getCable(id);
						if (!cw) {
							announce("That cable no longer exists.");
							return;
						}
						// As Rack's CableColorItem does
						history::CableColorChange* h = new history::CableColorChange;
						h->setCable(cw);
						h->newColor = color;
						h->oldColor = cw->color;
						APP->history->push(h);
						cw->color = color;
						announce("The cable to " + name + " is now " + colour + ".");
					});
					e.checked = cw && color::isEqual(cw->color, color);
					e.runBeforeClose = true;
					sub.children.push_back(e);
				}
				m.push_back(sub);
			}
			// All the port's cables at once, in one undo step
			if (cableIds.size() > 1) {
				MenuSpec sub;
				sub.kind = MenuSpec::SUBMENU;
				sub.text = string::f("Colour of all %d cables", (int) cableIds.size());
				for (size_t c = 0; c < settings::cableColors.size(); c++) {
					NVGcolor color = settings::cableColors[c];
					std::string colour = colorName(c);
					MenuSpec e = menuItem(colour, "", [cableIds, color, colour]() {
						history::ComplexAction* h = new history::ComplexAction;
						h->name = "change cable colors";
						int changed = 0;
						for (int64_t id : cableIds) {
							CableWidget* cw = APP->scene->rack->getCable(id);
							if (!cw)
								continue;
							history::CableColorChange* ch = new history::CableColorChange;
							ch->setCable(cw);
							ch->newColor = color;
							ch->oldColor = cw->color;
							h->push(ch);
							cw->color = color;
							changed++;
						}
						if (h->isEmpty()) {
							delete h;
							announce("Those cables no longer exist.");
							return;
						}
						APP->history->push(h);
						announce(changed == 1 ? "The cable is now " + colour + "." : string::f("All %d cables are now ", changed) + colour + ".");
					});
					bool all = true;
					for (int64_t id : cableIds) {
						CableWidget* cw = APP->scene->rack->getCable(id);
						if (!cw || !color::isEqual(cw->color, color))
							all = false;
					}
					e.checked = all;
					e.runBeforeClose = true;
					sub.children.push_back(e);
				}
				m.push_back(sub);
			}
		}
		m.push_back(menuSeparator());
		for (size_t i = 0; i < cableIds.size(); i++) {
			int64_t id = cableIds[i];
			std::string name = names[i];
			MenuSpec del = menuItem("Delete cable to " + name, "", [id, name]() {
				CableWidget* cw = APP->scene->rack->getCable(id);
				if (!cw) {
					announce("That cable no longer exists.");
					return;
				}
				removeCable(cw);
				announce("Disconnected from " + name + ".");
			});
			del.runBeforeClose = true;
			m.push_back(del);
		}
		if (cableIds.size() > 1) {
			MenuSpec all = menuItem(string::f("Delete all %d cables", (int) cableIds.size()), "", [pw]() { deleteAllCables(pw); });
			all.runBeforeClose = true;
			m.push_back(all);
		}
	}
	RackMenus rm;
	appendModuleSubmenu(m, rm);
	showMenu(m);
}

// Rack's own menu for a control, converted, leaving out what our items
// already do (the value field and Initialize). This brings in Unmap for
// MIDI-mapped controls, a switch's positions, and items plugins add.
void appendRackParamMenu(std::vector<MenuSpec>& m, engine::ParamQuantity* pq, app::ParamWidget* pw, RackMenus& rm) {
	ui::Menu* menu = rm.capture([=]() { pw->createContextMenu(); });
	if (!menu)
		return;
	std::vector<MenuSpec> rack;
	convertMenu(rack, menu, rm, 0, FROM_PARAM);

	std::set<std::string> positions;
	if (engine::SwitchQuantity* sq = dynamic_cast<engine::SwitchQuantity*>(pq))
		positions.insert(sq->labels.begin(), sq->labels.end());
	std::string unmap = string::translate("ParamWidget.unmap");
	std::vector<MenuSpec> kept;
	for (MenuSpec& e : rack) {
		if (e.kind == MenuSpec::ITEM && e.text == string::translate("ParamWidget.initialize"))
			continue;
		if (e.kind == MenuSpec::ITEM && e.text == string::translate("ParamWidget.fine"))
			e.shortcut = "F5 and F6";
		// These change the control without opening a window, so they run
		// before the menu closes and the screen reader reads the result
		if (e.kind == MenuSpec::ITEM && positions.count(e.text))
			e.runBeforeClose = true;
		if (e.kind == MenuSpec::ITEM && e.text == unmap) {
			std::string from = e.shortcut;
			std::function<void()> run = e.action;
			e.action = [run, from]() {
				run();
				announce(from.empty() ? "Mapping removed." : "Mapping to " + from + " removed.");
			};
			e.runBeforeClose = true;
		}
		// No two separators together, and none at the start
		if (e.kind == MenuSpec::SEPARATOR && (kept.empty() || kept.back().kind == MenuSpec::SEPARATOR))
			continue;
		kept.push_back(e);
	}
	while (!kept.empty() && kept.back().kind == MenuSpec::SEPARATOR)
		kept.pop_back();
	if (kept.empty())
		return;
	m.push_back(menuSeparator());
	m.insert(m.end(), kept.begin(), kept.end());
}

void paramMenu(engine::ParamQuantity* pq, app::ParamWidget* pw) {
	std::vector<MenuSpec> m;
	app::Switch* sw = dynamic_cast<app::Switch*>(pw);
	if (sw && sw->momentary) {
		m.push_back(menuItem("Press", "Space", []() { activate(); }));
	}
	else {
		m.push_back(menuItem("Type a value...", "F2", []() { enterValue(); }));
		if (pq->resetEnabled && pq->isBounded())
			m.push_back(menuItem("Reset to default, " + displayString(pq, pq->getDefaultValue()) + pq->getUnit(), "Delete", []() { resetFocused(); }));
	}
	m.push_back(menuItem("Map to MIDI controller...", "", []() { mapToMidi(); }));
	RackMenus rm;
	appendRackParamMenu(m, pq, pw, rm);
	appendModuleSubmenu(m, rm);
	showMenu(m);
}

// The Applications key, Shift+F10, or a screen reader's "show menu" command
void contextMenu() {
	auto it = S.items.find(S.focusId);
	if (it == S.items.end())
		return;
	if (it->second.kind == KIND_MODULE) {
		moduleMenu();
		return;
	}
	if (PortWidget* port = portFor(it->second)) {
		portMenu(port);
		return;
	}
	if (it->second.kind == KIND_TEXT) {
		std::vector<MenuSpec> m;
		m.push_back(menuItem("Edit text...", "Enter", []() { editText(); }));
		RackMenus rm;
		appendModuleSubmenu(m, rm);
		showMenu(m);
		return;
	}
	app::ParamWidget* pw = NULL;
	if (engine::ParamQuantity* pq = paramFor(it->second, &pw))
		paramMenu(pq, pw);
}

// --- Keys ---

bool typingInTextField() {
	return dynamic_cast<ui::TextField*>(APP->event->getSelectedWidget()) != NULL;
}

// Returns true if we used the key
bool onKey(int key, int mods) {
	// Any key ends a message shown in a module's name
	S.prefixGroup = 0;
	if (typingInTextField())
		return false;
	bool shift = mods & GLFW_MOD_SHIFT;
	// Rack's command key: Control, or Command on a Mac
	bool ctrl = mods & RACK_MOD_CTRL;
	// The Control key itself, for Control+Tab (Command+Tab switches apps on a Mac)
	bool control = mods & GLFW_MOD_CONTROL;
	bool alt = mods & GLFW_MOD_ALT;
	bool anyCtrlKey = ctrl || control;
	if (alt)
		return false;
	bool onItem = S.items.count(S.focusId) > 0;
	bool enter = key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER;
	if (ctrl && !shift && key == GLFW_KEY_B) {
		openBrowser();
		return true;
	}
	if (ctrl && !shift && (key == GLFW_KEY_PAGE_UP || key == GLFW_KEY_PAGE_DOWN)) {
		moveRow(key == GLFW_KEY_PAGE_UP ? -1 : 1);
		return true;
	}
	if (ctrl && !shift && key == GLFW_KEY_G) {
		goToPosition();
		return true;
	}
	// Selecting modules. Control+Space uses the Control key itself on a Mac
	// too, since Command+Space opens Spotlight.
	if (control && !shift && key == GLFW_KEY_SPACE) {
		toggleSelected();
		return true;
	}
	if (control && shift && key == GLFW_KEY_SPACE) {
		describeSelection();
		return true;
	}
	if (key == GLFW_KEY_F3 && !anyCtrlKey) {
		if (shift)
			return false;
		toggleCpuMeter();
		return true;
	}
	if (key == GLFW_KEY_F3 && ctrl && shift) {
		speakCpu();
		return true;
	}
	if (ctrl && shift && key == GLFW_KEY_C) {
		toggleCableColours();
		return true;
	}
	if (ctrl && key == GLFW_KEY_Z) {
		undoRedo(shift);
		return true;
	}
	if (ctrl && key == GLFW_KEY_A) {
		if (shift)
			deselectAllModules();
		else
			selectAllModules();
		return true;
	}
	// While modules are selected, Rack's module keys act on all of them
	if (ctrl && APP->scene->rack->hasSelection()) {
		switch (key) {
		case GLFW_KEY_D: selectionAction(shift ? OP_DUPLICATE_CABLES : OP_DUPLICATE); return true;
		case GLFW_KEY_I: if (shift) break; selectionAction(OP_INITIALIZE); return true;
		case GLFW_KEY_R: if (shift) break; selectionAction(OP_RANDOMIZE); return true;
		case GLFW_KEY_U: if (shift) break; selectionAction(OP_DISCONNECT); return true;
		case GLFW_KEY_E: if (shift) break; selectionAction(OP_BYPASS); return true;
		case GLFW_KEY_DELETE:
		case GLFW_KEY_BACKSPACE: if (shift) break; selectionAction(OP_DELETE); return true;
		}
	}
	// Rack's copy and paste act on the module under the mouse pointer
	if (ctrl && !shift && key == GLFW_KEY_C && (onItem || APP->scene->rack->hasSelection())) {
		copyModule();
		return true;
	}
	if (ctrl && !shift && key == GLFW_KEY_V) {
		pasteModules(false);
		return true;
	}
	// Enter with nothing focused would open Rack's own browser
	if (!onItem && !ctrl && !control && !shift && enter) {
		openBrowser();
		return true;
	}
	// F10: Rack's menus. Shift+F10 or the Menu (Applications) key: the
	// focused item's menu.
	if (key == GLFW_KEY_F10 && !ctrl && !control) {
		if (!shift) {
			mainMenu();
			return true;
		}
		if (!onItem)
			return false;
		contextMenu();
		return true;
	}
	if (key == GLFW_KEY_MENU && !ctrl && !control && !shift) {
		if (!onItem)
			return false;
		contextMenu();
		return true;
	}
	// Rack's module keys, but on the focused module rather than the one
	// under the mouse pointer
	if (ctrl && onItem) {
		switch (key) {
		case GLFW_KEY_ENTER:
		case GLFW_KEY_KP_ENTER: if (shift) return false; moduleMenu(); return true;
		case GLFW_KEY_D: moduleAction(shift ? OP_DUPLICATE_CABLES : OP_DUPLICATE); return true;
		case GLFW_KEY_I: if (shift) return false; moduleAction(OP_INITIALIZE); return true;
		case GLFW_KEY_R:
			if (shift)
				renameModule();
			else
				moduleAction(OP_RANDOMIZE);
			return true;
		case GLFW_KEY_U: if (shift) return false; moduleAction(OP_DISCONNECT); return true;
		case GLFW_KEY_E: if (shift) return false; moduleAction(OP_BYPASS); return true;
		case GLFW_KEY_F1: if (shift) return false; openManual(); return true;
		case GLFW_KEY_F4: if (shift) return false; zoomToModule(); return true;
		case GLFW_KEY_DELETE:
		case GLFW_KEY_BACKSPACE: if (shift) return false; moduleAction(OP_DELETE); return true;
		case GLFW_KEY_LEFT: if (shift) return false; shiftModule(-1); return true;
		case GLFW_KEY_RIGHT: if (shift) return false; shiftModule(1); return true;
		case GLFW_KEY_UP: if (shift) return false; shiftModuleRow(-1); return true;
		case GLFW_KEY_DOWN: if (shift) return false; shiftModuleRow(1); return true;
		}
	}
	bool anyCtrl = ctrl || control;
	switch (key) {
	case GLFW_KEY_TAB:
		if (ctrl && !control)
			return false;
		if (control)
			moveModule(shift ? -1 : 1);
		else
			moveItem(shift ? -1 : 1);
		return true;
	case GLFW_KEY_UP: return !anyCtrl && adjust(1, 0);
	case GLFW_KEY_DOWN: return !anyCtrl && adjust(-1, 0);
	case GLFW_KEY_PAGE_UP: return !anyCtrl && adjust(1, 1);
	case GLFW_KEY_PAGE_DOWN: return !anyCtrl && adjust(-1, 1);
	// Fine steps. JAWS takes Shift+arrows for text selection, and Rack's
	// QWERTY MIDI keyboard plays notes on the bracket keys, so these are on
	// F5 and F6, which neither Rack nor screen readers use.
	case GLFW_KEY_F6: return !anyCtrl && adjust(1, shift ? 4 : 3);
	case GLFW_KEY_F5: return !anyCtrl && adjust(-1, shift ? 4 : 3);
	case GLFW_KEY_HOME: return !anyCtrl && adjust(-1, 2);
	case GLFW_KEY_END: return !anyCtrl && adjust(1, 2);
	case GLFW_KEY_SPACE:
	case GLFW_KEY_ENTER:
	case GLFW_KEY_KP_ENTER:
		// Shift+Enter on a port: pick up its most recent cable to move it,
		// or while carrying one, the same as Enter
		if (shift && !anyCtrl && key != GLFW_KEY_SPACE && onItem && focusedPort()) {
			if (S.cableStart)
				activate();
			else
				takeCable(-1, false);
			return true;
		}
		if (anyCtrl || shift || !onItem)
			return false;
		activate();
		return true;
	case GLFW_KEY_F2:
		if (anyCtrl || shift || !onItem)
			return false;
		enterValue();
		return true;
	case GLFW_KEY_DELETE:
	case GLFW_KEY_BACKSPACE:
		// Always taken on our items: otherwise Rack would delete whichever
		// module is under the mouse pointer.
		if (anyCtrl || shift || !onItem)
			return false;
		resetFocused();
		return true;
	case GLFW_KEY_ESCAPE:
		if (anyCtrl || shift)
			return false;
		if (S.midiMapModule >= 0) {
			cancelMidiMap();
			return true;
		}
		if (!S.cableStart)
			return false;
		cancelCable();
		return true;
	}
	return false;
}

bool handleKey(int key, int mods) {
	bool used = false;
	if (S.attached)
		runGuarded("a key", [&]() { used = onKey(key, mods); });
	return used;
}

// --- Screen reader actions ---

std::mutex actionMutex;
std::vector<std::pair<accesskit_action, accesskit_node_id>> pendingActions;

void queueAction(accesskit_action action, accesskit_node_id target) {
	std::lock_guard<std::mutex> lock(actionMutex);
	pendingActions.push_back(std::make_pair(action, target));
}

void runActions() {
	std::vector<std::pair<accesskit_action, accesskit_node_id>> actions;
	{
		std::lock_guard<std::mutex> lock(actionMutex);
		actions.swap(pendingActions);
	}
	for (const auto& a : actions) {
		auto it = S.items.find(a.second);
		if (it == S.items.end())
			continue;
		switch (a.first) {
		case ACCESSKIT_ACTION_FOCUS:
			setFocus(it->first);
			break;
		case ACCESSKIT_ACTION_INCREMENT:
		case ACCESSKIT_ACTION_DECREMENT:
			S.focusId = it->first;
			adjust(a.first == ACCESSKIT_ACTION_INCREMENT ? 1 : -1, 0);
			break;
		case ACCESSKIT_ACTION_CLICK:
			S.focusId = it->first;
			activate();
			break;
		case ACCESSKIT_ACTION_SHOW_CONTEXT_MENU:
			S.focusId = it->first;
			refresh();
			contextMenu();
			break;
		default:
			break;
		}
	}
}

// --- Polling, turning on and off ---

// Says when a different patch has been opened or a new one started, which
// replaces every module, or when the patch was saved under a new name.
void checkPatchChange() {
	// Every module we have seen carries an invisible marker. Opening a patch
	// replaces every module, so then none has one. (Widget pointers and
	// module ids can't tell: new widgets can reuse old memory, and patches
	// can share ids.)
	bool anyModules = false, anyMarked = false;
	for (ModuleWidget* mw : APP->scene->rack->getModules()) {
		anyModules = true;
		if (hasMarker(mw))
			anyMarked = true;
	}
	bool replaced = (S.hadModules && !anyMarked) || (!S.hadModules && anyModules);
	// Deleting the last module, or adding the first, also changes every
	// module, but leaves undo history; opening a patch clears it
	if (!APP->history->actions.empty())
		replaced = false;
	markModules();
	S.hadModules = anyModules;
	std::string path = APP->patch->path;
	bool pathChanged = path != S.patchPath;
	S.patchPath = path;
	if (replaced) {
		clearCarry();
		loadNames();
		describe();
		S.focusId = S.order.empty() ? ROOT_ID : S.order[0];
		int count = (int) S.moduleLabels.size();
		std::string modules = count == 0 ? "no modules. Press Enter to add one."
			: count == 1 ? "1 module." : string::f("%d modules.", count);
		std::string message = (path.empty() ? "New patch, " : "Opened " + system::getFilename(path) + ", ") + modules;
		auto first = S.items.find(S.focusId);
		if (first != S.items.end()) {
			// When the whole tree changes at once, JAWS reads the new focus
			// and drops a message sent with it. Screen readers read a
			// module's name when focus enters it, so put the message at the
			// start of the first module's name for a moment: then it is
			// read first, followed by the module and the focused control.
			S.prefixGroup = idFor(first->second.moduleId, KIND_MODULE, 0);
			S.groupPrefix = message;
			S.prefixUntil = system::getTime() + 3.0;
			refresh();
		}
		else {
			// No modules to move to: speak it a moment later on its own
			refresh();
			S.delayedAnnouncement = message;
			S.delayedAnnouncementTime = system::getTime() + 0.5;
		}
	}
	else if (pathChanged && !path.empty()) {
		announce("Saved as " + system::getFilename(path) + ".");
	}
}

// The item for a widget the mouse pressed: a control, port or text box, or
// for anywhere else on a module's panel, its first item (or the focused
// item, if focus is already in that module). 0 if it isn't on a module.
accesskit_node_id itemForWidget(widget::Widget* w) {
	Item item;
	bool found = false;
	ModuleWidget* mw = NULL;
	for (widget::Widget* a = w; a; a = a->parent) {
		if (!found) {
			if (ParamWidget* pw = dynamic_cast<ParamWidget*>(a)) {
				if (pw->module) {
					item = {KIND_PARAM, pw->module->id, pw->paramId};
					found = true;
				}
			}
			else if (PortWidget* pw = dynamic_cast<PortWidget*>(a)) {
				if (pw->module) {
					item = {pw->type == engine::Port::INPUT ? KIND_INPUT : KIND_OUTPUT, pw->module->id, pw->portId};
					found = true;
				}
			}
		}
		if ((mw = dynamic_cast<ModuleWidget*>(a)))
			break;
	}
	if (!mw || !mw->module || isOurs(mw))
		return 0;
	if (!found) {
		std::vector<ui::TextField*> fields;
		findTextFields(mw, fields);
		for (size_t i = 0; i < fields.size(); i++) {
			for (widget::Widget* a = w; a && a != mw; a = a->parent) {
				if (a == fields[i]) {
					item = {KIND_TEXT, mw->module->id, (int) i};
					found = true;
				}
			}
		}
	}
	if (found) {
		auto it = S.ids.find(std::make_tuple(item.moduleId, (int) item.kind, item.index));
		if (it != S.ids.end() && S.items.count(it->second))
			return it->second;
	}
	// The panel itself, or something on it we don't list
	auto f = S.items.find(S.focusId);
	if (f != S.items.end() && f->second.moduleId == mw->module->id)
		return S.focusId;
	return firstItemOf(mw->module->id);
}

// A mouse button pressed on a module moves focus there. Checked every
// frame, so a quick click isn't missed.
void followMouse() {
	widget::Widget* dragged = APP->event->draggedWidget;
	if (dragged == S.lastDragged)
		return;
	S.lastDragged = dragged;
	if (!dragged) {
		// Released: refresh() now speaks the final value, if it changed
		if (S.mouseDragging) {
			S.mouseDragging = false;
			refresh();
		}
		return;
	}
	accesskit_node_id id = itemForWidget(dragged);
	if (!id)
		return;
	S.mouseDragging = true;
	if (id != S.focusId) {
		S.prefixGroup = 0;
		setFocus(id);
	}
}

void poll() {
	if (!S.attached)
		return;
	runActions();
	followMouse();
	double now = system::getTime();
	if (S.pendingRelease && now >= S.releaseTime) {
		auto it = S.items.find(S.pendingRelease);
		if (it != S.items.end())
			if (engine::ParamQuantity* pq = paramFor(it->second))
				pq->setValue(pq->getMinValue());
		S.pendingRelease = 0;
	}
	if (!S.delayedAnnouncement.empty() && now >= S.delayedAnnouncementTime) {
		std::string text = S.delayedAnnouncement;
		S.delayedAnnouncement.clear();
		announce(text);
	}
	if (now - S.lastPoll < 0.1)
		return;
	S.lastPoll = now;
	checkPatchChange();
	checkMidiMap();
	refresh();
}

// An invisible widget in Rack's scene, so polling runs every frame on Rack's
// main thread, the same way on every operating system
struct Ticker : widget::Widget {
	void step() override {
		widget::Widget::step();
		runGuarded("poll", []() { poll(); });
	}
};

Ticker* ticker = NULL;

bool attach() {
	if (S.attached)
		return true;
	S.patchPath = APP->patch->path;
	markModules();
	S.hadModules = !APP->scene->rack->getModules().empty();
	loadNames();
	describe();
	S.focusId = S.order.empty() ? ROOT_ID : S.order[0];
	S.attached = true;
	if (!platformAttach()) {
		S.attached = false;
		return false;
	}
	ticker = new Ticker;
	APP->scene->addChild(ticker);
	announce("Rack Access on. Tab moves between controls. Control+Tab moves between modules. F10 opens Rack's menus.");
	INFO("Rack Access: turned on");
	return true;
}

// Rack's window is closing: let go of it
void detach() {
	if (!S.attached)
		return;
	platformDetach();
	if (ticker && contextGet() && APP->scene)
		ticker->requestDelete();
	ticker = NULL;
	S = State();
	INFO("Rack Access: turned off");
}

bool isAttached() {
	return S.attached;
}

// Turn on once Rack's window is up and in front (not, for example, behind
// Rack's "crashed during the last session" question), if a screen reader
// is running.
void tryAutoAttach() {
	if (S.attached || !contextGet())
		return;
	if (!APP->window || !APP->window->win || !APP->scene || !APP->patch)
		return;
	GLFWwindow* win = APP->window->win;
	if (!glfwGetWindowAttrib(win, GLFW_VISIBLE) || !glfwGetWindowAttrib(win, GLFW_FOCUSED))
		return;
	static double lastCheck = -1;
	double now = system::getTime();
	if (lastCheck >= 0 && now - lastCheck < 0.5)
		return;
	lastCheck = now;
	if (!platformScreenReaderRunning())
		return;
	INFO("Rack Access: a screen reader is running, so turning on");
	attach();
}

void focusPoint(float* x, float* y) {
	*x = 0;
	*y = 0;
	for (const NodeDesc& d : S.nodes) {
		if (d.id == S.focusId && d.hasBounds) {
			*x = (float) ((d.x0 + d.x1) / 2);
			*y = (float) ((d.y0 + d.y1) / 2);
		}
	}
}

void runGuarded(const char* where, const std::function<void()>& f) {
	guarded(where, f);
}

} // namespace rackaccess

// Called from the plugin's init(), on Rack's main thread, before Rack's
// window exists
void accessInit() {
	rackaccess::runGuarded("start-up", []() { rackaccess::platformInit(); });
}

// Called when Rack saves its settings, about every 15 seconds, on its main
// thread. Linux has no earlier way to notice Rack's window is ready.
void accessSettingsTick() {
	rackaccess::runGuarded("start-up", []() { rackaccess::tryAutoAttach(); });
}

// The plugin's settings, kept by Rack in its settings file
json_t* accessSettingsToJson() {
	json_t* rootJ = json_object();
	json_object_set_new(rootJ, "speakCableColours", json_boolean(rackaccess::speakCableColours));
	return rootJ;
}

void accessSettingsFromJson(json_t* rootJ) {
	json_t* j = json_object_get(rootJ, "speakCableColours");
	if (j && json_is_boolean(j))
		rackaccess::speakCableColours = json_boolean_value(j);
}

struct AccessModule : engine::Module {
	AccessModule() {
		config(0, 0, 0, 0);
	}
};

// The Access module turns accessibility on even without a screen reader,
// for example for testing. Once on, it stays on until Rack closes.
struct AccessWidget : app::ModuleWidget {
	bool tried = false;

	AccessWidget(AccessModule* module) {
		setModule(module);
		setPanel(createPanel(asset::plugin(pluginInstance, "res/Access.svg")));
	}

	void step() override {
		ModuleWidget::step();
		// The module browser makes previews with no module: never attach for those
		if (!module || tried)
			return;
		tried = true;
		if (!rackaccess::isAttached())
			rackaccess::runGuarded("attach", []() { rackaccess::attach(); });
	}
};

Model* modelAccess = createModel<AccessModule, AccessWidget>("Access");
