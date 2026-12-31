#pragma once
// The interface between the shared core of Rack Access (Access.cpp) and the
// code for each operating system: platform_win.cpp (Windows, UI Automation),
// platform_mac.mm (macOS, Cocoa and VoiceOver) and platform_linux.cpp
// (Linux, AT-SPI and Orca), plus platform_glfw.cpp, which macOS and Linux
// share for keys and window focus.
//
// Threads: everything here runs on Rack's main thread, except where noted.

#include <rack.hpp>
#include "filelog.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "accesskit.h"

namespace rackaccess {

// --- Provided by the core, for the platform code ---

// The whole tree, for when a screen reader first connects, and the changes
// since the last update. AccessKit calls these as tree update factories.
// Safe on any thread: they only read the core's last description of the
// patch, under a lock (the Linux adapter calls them from its own thread).
accesskit_tree_update* buildFullTree(void* userdata);
accesskit_tree_update* buildIncrementalTree(void* userdata);

// A screen reader asked for an action. Any thread; it runs on the main
// thread at the next poll.
void queueAction(accesskit_action action, accesskit_node_id target);

// A key was pressed in Rack's window. key is a GLFW key code and mods are
// GLFW modifier bits; RACK_MOD_CTRL is Control on Windows and Linux and
// Command on macOS. Returns true if the plugin used the key.
bool handleKey(int key, int mods);

// Focus came back to Rack's window from a dialog, menu or another window.
// Where screen readers don't read group names, the focused control is then
// read with its module's name, as JAWS and NVDA read it on Windows.
void focusReturned();

// Turns accessibility on, or off when Rack's window is closing
bool attach();
void detach();
bool isAttached();

// Turns accessibility on if Rack's window is ready and in front, and a
// screen reader is running. Platforms call it from their start-up hooks.
void tryAutoAttach();

// Speaks text through the live region
void announce(const std::string& text);

// Where the focused item is, in physical pixels from the top left of the
// window's content, for placing menus
void focusPoint(float* x, float* y);

// Runs f, logging any C++ exception instead of letting it escape into
// AccessKit, the operating system or Rack
void runGuarded(const char* where, const std::function<void()>& f);

// --- Provided by each platform ---

// Whether screen readers get text values, such as a text box's text or a
// port's cables, from a node's value. AccessKit's AT-SPI adapter only gives
// numbers as values, so on Linux the core puts such text in the description.
extern const bool platformReadsTextValue;

// Whether a control that opens a list, and that Up and Down also change, is a
// combo box instead of a button. JAWS doesn't read descriptions on focus, so
// with a button it says only to press Enter; with a combo box it says to use
// the arrow keys. Not tried on macOS or Linux.
extern const bool platformSelectorIsComboBox;

// Called from the plugin's init(), before Rack's window exists: start
// watching for Rack's window, to turn on by itself
void platformInit();

// Called from the plugin's destroy(), after accessibility is off, just
// before Rack unloads the plugin. Rack does this not only as it closes: to
// restart after updating plugins or changing language, it unloads every
// plugin and starts again in the same process. So nothing may be left that
// could call the plugin's code.
void platformShutdown();

// Connects AccessKit, keys and window focus to Rack's window. Returns false
// if it couldn't, after logging why.
bool platformAttach();
void platformDetach();

// Sends buildIncrementalTree() to AccessKit, if a screen reader is listening
void platformUpdateTree();

// Called once a frame from Rack's thread. On macOS, answers the screen
// reader's waiting requests now, instead of one per frame; does nothing on
// the other platforms.
void platformServiceRequests();

bool platformScreenReaderRunning();

// What platformScreenReaderRunning() checked and found, in a sentence for
// the log, when it found no screen reader
std::string platformScreenReaderReport();

// Whether screen readers here read a group's name when focus moves into it
// (JAWS, NVDA and Orca do; VoiceOver doesn't). If not, the core adds the
// module's name to the control focus lands on.
bool platformReadsGroupNames();

// Whether screen readers here need a text box's text as text runs (VoiceOver
// and Orca do; on Windows the value is read, and is left as it was).
bool platformNeedsTextRuns();

// Whether screen readers here read a control's value before its name
// (VoiceOver does). If so, a port's connections go after its name.
bool platformReadsValueFirst();

// Whether the screen reader in use speaks a focused button's new state or
// value by itself. NVDA does; JAWS doesn't, so we say it.
bool platformReadsButtonChanges();

// The names of the installed ASIO drivers, from Windows' list, without
// loading any of them. Returns false if the list couldn't be read.
bool platformAsioDrivers(std::vector<std::string>& names);

// The name of the system's default audio output, or "" if not known. Only
// needed on Windows.
std::string platformDefaultAudioOutput();

// A menu, built by the core from its own items and Rack's menus
struct MenuSpec {
	enum Kind { ITEM, SEPARATOR, LABEL, SUBMENU };
	Kind kind = ITEM;
	std::string text;
	std::string shortcut;  // shown beside the text, such as "Ctrl+I"
	bool disabled = false;
	bool checked = false;
	bool mnemonic = false;  // the first letter opens it (Windows)
	std::function<void()> action;
	// Run as soon as Enter chooses it, before the menu closes, so the
	// screen reader reads the result when focus returns. Only for actions
	// that open no window of their own.
	bool runBeforeClose = false;
	std::vector<MenuSpec> children;  // for SUBMENU
};

// The titles of Rack's own menus (File, Edit, View, Engine, Library, Help),
// and one of those menus, for showing them in the system's menu bar. The
// entries' actions stay usable while keep is held; release it once the
// menu has closed and any chosen action has run. Returns false if the menu
// couldn't be built, or accessibility is off.
std::vector<std::string> rackMenuBarTitles();
bool rackMenuBarMenu(int index, std::vector<MenuSpec>& entries, std::shared_ptr<void>& keep);

// Shows a menu near (x, y), in physical pixels from the top left of the
// window's content, waits for a choice, and runs the chosen entry's action
void platformShowMenu(const std::vector<MenuSpec>& entries, float x, float y);

// A prompt for typing a value, or choosing one from a list
struct ValuePrompt {
	std::string title;
	std::string prompt;
	std::string initial;
	std::vector<std::string> choices;  // if not empty, choose one instead of typing
	int initialChoice = 0;
	// Several lines of text, where Enter starts a new line. Lines are
	// separated by \n.
	bool multiline = false;
	// Hide the typed text, as in a password box
	bool password = false;
	// Checks and applies the answer, given exactly as typed. Returns "" when
	// done, or an error message to show while the prompt stays open for
	// another try.
	std::function<std::string(const std::string& text, int choice)> apply;
};

// Returns true if the value was applied, false if cancelled
bool platformPromptValue(ValuePrompt& p);

// The module browser: search, then choose from the matches
struct ModulePrompt {
	std::string title;
	std::string search;  // the starting search; updated to the last one used
	// The matches for a search: indices into the core's module list, and
	// the text to show for each
	std::function<void(const std::string& search, std::vector<int>& indices, std::vector<std::string>& texts)> filter;
	// Control+F1 on a match: opens its user manual, or returns a message
	// saying why it can't
	std::function<std::string(int index)> openManual;
	// What is being chosen, and the button that takes it
	std::string one = "module", many = "modules", article = "a";
	std::string okText = "Add";
	int chosen = -1;
};

// Returns true if a module was chosen
bool platformChooseModule(ModulePrompt& p);

// Shows an error message on its own
void platformShowError(const std::string& text);

// Turns off GLFW's minimising of full-screen windows that lose focus, while
// a menu or dialog is open
struct KeepFullScreen {
	int old;
	KeepFullScreen();
	~KeepFullScreen();
};

std::string trim(const std::string& s);

// --- Shared by macOS and Linux (platform_glfw.cpp) ---

// Puts our key handler in front of Rack's GLFW key callback, and calls
// onFocus when Rack's window gains or loses focus
void hookGlfw(const std::function<void(bool focused)>& onFocus);
void unhookGlfw();

} // namespace rackaccess
