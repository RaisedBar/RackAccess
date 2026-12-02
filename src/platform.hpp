#pragma once
// The interface between the shared core of Rack Access (Access.cpp) and the
// code for each operating system: platform_win.cpp (Windows, UI Automation),
// platform_mac.mm (macOS, Cocoa and VoiceOver) and platform_linux.cpp
// (Linux, AT-SPI and Orca), plus platform_glfw.cpp, which macOS and Linux
// share for keys and window focus.
//
// Threads: everything here runs on Rack's main thread, except where noted.

#include <rack.hpp>

#include <functional>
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

// Called from the plugin's init(), before Rack's window exists: start
// watching for Rack's window, to turn on by itself
void platformInit();

// Connects AccessKit, keys and window focus to Rack's window. Returns false
// if it couldn't, after logging why.
bool platformAttach();
void platformDetach();

// Sends buildIncrementalTree() to AccessKit, if a screen reader is listening
void platformUpdateTree();

bool platformScreenReaderRunning();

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
