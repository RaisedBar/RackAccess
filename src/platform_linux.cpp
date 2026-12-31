// Rack Access on Linux: AT-SPI (for Orca and Linda) through AccessKit's Unix
// adapter, keys from Rack's GLFW window (platform_glfw.cpp), and menus and
// dialogs shown with yad if it is installed, or zenity.
//
// Design notes:
// - Plugins on Linux have no toolkit for menus and dialogs. Rack itself shows
//   its file dialogs with zenity, so Rack users have it already, and its
//   windows are ordinary GTK ones, which Orca reads. Menus are zenity lists:
//   choosing a submenu opens another list, and Escape goes back a level.
// - zenity 4 (Ubuntu 24.04 and later) uses GTK 4, and Linda can't read a
//   GTK 4 window as it opens: the focused object isn't there yet when Linda
//   asks, Linda gives up, and says "desktop pane". yad takes nearly the same
//   arguments and uses GTK 3, which Linda reads, so it is used when installed.
// - AccessKit's Unix adapter calls its handlers on its own thread. The tree
//   factories only read the core's last description, under a lock, and
//   actions are queued for Rack's main thread.
// - Linux has no hook that runs as soon as Rack's window is ready, so
//   accessibility turns on when Rack first saves its settings, about 15
//   seconds after it starts (see settingsToJson in plugin.cpp), or straight
//   away when the patch has an Access module.

#if defined(__linux__)

#include "platform.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <fstream>

extern char** environ;

using namespace rack;

namespace rackaccess {

const bool platformReadsTextValue = false;
const bool platformSelectorIsComboBox = false;
namespace {

accesskit_unix_adapter* adapter = NULL;

accesskit_tree_update* onActivate(void*) {
	return buildFullTree(NULL);
}

void onAction(accesskit_action_request* req, void*) {
	queueAction(req->action, req->target_node);
	accesskit_action_request_free(req);
}

void onDeactivate(void*) {
}

// Tells AccessKit where Rack's window is on screen. Node positions are
// relative to the window's content.
void updateBounds() {
	if (!adapter)
		return;
	GLFWwindow* win = APP->window->win;
	int x = 0, y = 0, w = 0, h = 0, left = 0, top = 0, right = 0, bottom = 0;
	glfwGetWindowPos(win, &x, &y);
	glfwGetWindowSize(win, &w, &h);
	glfwGetWindowFrameSize(win, &left, &top, &right, &bottom);
	accesskit_rect inner = accesskit_rect_new(x, y, x + w, y + h);
	accesskit_rect outer = accesskit_rect_new(x - left, y - top, x + w + right, y + h + bottom);
	accesskit_unix_adapter_set_root_window_bounds(adapter, outer, inner);
}

// zenity reads Pango markup in --text, so escape the characters it uses
std::string markupEscape(const std::string& s) {
	std::string out;
	for (char c : s) {
		if (c == '&')
			out += "&amp;";
		else if (c == '<')
			out += "&lt;";
		else if (c == '>')
			out += "&gt;";
		else
			out += c;
	}
	return out;
}

// While a zenity window is open, Rack's main thread waits for it, so GLFW
// never reports that Rack's window lost focus, and AccessKit would go on
// telling the screen reader that Rack is focused: Linda then stays silent in
// the dialog. Saying so before zenity's window is there doesn't work either:
// zenity's GTK 4 windows don't mark themselves active, so Linda finds no
// window in front and settles on the desktop. So wait until zenity's window
// has really taken the keyboard focus, as it would if Rack weren't waiting,
// then tell AccessKit. Afterwards report whether Rack's window really has
// focus; GLFW's focus callback corrects it again when its events arrive.
bool rackWindowFocused() {
	// GLFW asks the X server, so this is the focus now, not GLFW's last event
	return glfwGetWindowAttrib(APP->window->win, GLFW_FOCUSED) != 0;
}

struct FocusFollowsZenity {
	bool told = false;
	// Waits up to 5 seconds for focus to leave Rack's window, or for zenity
	// to end. Returns true, with its status, if zenity has already ended.
	bool waitForFocusToLeave(pid_t pid, int& status) {
		bool ended = false;
		for (int i = 0; i < 250; i++) {
			if (waitpid(pid, &status, WNOHANG) == pid) {
				ended = true;
				break;
			}
			if (!rackWindowFocused())
				break;
			usleep(20000);
		}
		if (adapter && !ended) {
			accesskit_unix_adapter_update_window_focus_state(adapter, false);
			told = true;
		}
		return ended;
	}
	~FocusFollowsZenity() {
		if (adapter && told)
			accesskit_unix_adapter_update_window_focus_state(adapter, rackWindowFocused());
	}
};

// yad if it is on the PATH, otherwise zenity; decided once
bool onPath(const char* name) {
	const char* path = getenv("PATH");
	if (!path)
		return false;
	std::string dirs = path;
	size_t start = 0;
	while (start <= dirs.size()) {
		size_t end = dirs.find(':', start);
		if (end == std::string::npos)
			end = dirs.size();
		std::string dir = dirs.substr(start, end - start);
		if (!dir.empty() && ::access((dir + "/" + name).c_str(), X_OK) == 0)
			return true;
		start = end + 1;
	}
	return false;
}

bool useYad() {
	static int yad = -1;
	if (yad < 0) {
		yad = onPath("yad") ? 1 : 0;
		INFO("Rack Access: menus and dialogs use %s", yad ? "yad" : "zenity");
	}
	return yad == 1;
}

// Runs yad or zenity with these arguments, which both understand, and waits for it. Returns its exit code
// (0 for OK, 1 for Cancel or Escape), or -1 if it couldn't run, and puts
// what it printed in out.
int runZenity(const std::vector<std::string>& args, std::string& out) {
	const char* tool = useYad() ? "yad" : "zenity";
	out.clear();
	int fds[2];
	if (pipe(fds) != 0)
		return -1;
	std::vector<std::string> all;
	all.push_back(tool);
	all.insert(all.end(), args.begin(), args.end());
	std::vector<char*> argv;
	for (std::string& a : all)
		argv.push_back(&a[0]);
	argv.push_back(NULL);

	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, fds[1], 1);
	posix_spawn_file_actions_addclose(&actions, fds[0]);
	pid_t pid;
	int err = posix_spawnp(&pid, tool, &actions, NULL, argv.data(), environ);
	posix_spawn_file_actions_destroy(&actions);
	close(fds[1]);
	if (err != 0) {
		close(fds[0]);
		WARN("Rack Access: could not run %s: %s", tool, strerror(err));
		return -1;
	}
	FocusFollowsZenity focus;
	int status = 0;
	// yad and zenity print only when they close, so the pipe can't fill while this waits
	bool ended = focus.waitForFocusToLeave(pid, status);
	char buf[4096];
	ssize_t n;
	while ((n = read(fds[0], buf, sizeof(buf))) > 0)
		out.append(buf, n);
	close(fds[0]);
	if (!ended) {
		while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
		}
	}
	if (!WIFEXITED(status))
		return -1;
	int code = WEXITSTATUS(status);
	if (code == 127) {
		WARN("Rack Access: %s is not installed", tool);
		return -1;
	}
	out = trim(out);
	return code;
}

void zenityMissing() {
	announce("Rack Access needs the yad or zenity program for menus and dialogs. Install one with your package manager, for example: sudo apt install yad. yad works better with the Linda screen reader.");
}

// Shows a list and returns the chosen row, -1 if cancelled, or -2 if zenity
// couldn't run
int chooseFromList(const std::string& title, const std::string& text, const std::string& column, const std::vector<std::string>& rows) {
	std::vector<std::string> args = {"--list", "--title=" + title, "--text=" + markupEscape(text),
		"--width=600", "--height=450", "--column=Number", "--column=" + column, "--hide-column=1", "--print-column=1"};
	for (size_t i = 0; i < rows.size(); i++) {
		args.push_back(std::to_string(i));
		args.push_back(rows[i]);
	}
	std::string out;
	int code;
	{
		KeepFullScreen keep;
		code = runZenity(args, out);
	}
	if (code < 0)
		return -2;
	if (code != 0 || out.empty())
		return -1;
	// zenity can print the choice more than once, separated by |
	size_t bar = out.find('|');
	if (bar != std::string::npos)
		out = out.substr(0, bar);
	int i = std::atoi(out.c_str());
	return (i >= 0 && i < (int) rows.size()) ? i : -1;
}

// One level of a menu. Returns true if an item was chosen (and run), false
// if cancelled.
bool showMenuLevel(const std::vector<MenuSpec>& entries, const std::string& title) {
	std::vector<const MenuSpec*> rows;
	std::vector<std::string> texts;
	for (const MenuSpec& e : entries) {
		if (e.kind == MenuSpec::SEPARATOR || e.kind == MenuSpec::LABEL)
			continue;
		std::string t = e.text;
		if (e.kind == MenuSpec::SUBMENU)
			t += ", submenu";
		if (e.checked)
			t += ", checked";
		if (e.disabled)
			t += ", unavailable";
		if (!e.shortcut.empty())
			t += ", " + e.shortcut;
		rows.push_back(&e);
		texts.push_back(t);
	}
	while (true) {
		int i = chooseFromList(title, "Choose an item. Escape goes back.", "Item", texts);
		if (i == -2) {
			zenityMissing();
			return false;
		}
		if (i < 0)
			return false;
		const MenuSpec* e = rows[i];
		if (e->disabled)
			continue;
		if (e->kind == MenuSpec::SUBMENU) {
			if (showMenuLevel(e->children, e->text))
				return true;
			continue;  // back from the submenu: show this level again
		}
		if (e->action)
			e->action();
		return true;
	}
}

} // namespace

void platformInit() {
	// Nothing to set up: see settingsToJson in plugin.cpp
}

void platformShutdown() {
	// AccessKit's AT-SPI thread never ends, so on Linux the Makefile links
	// the plugin to stay in memory when Rack unloads it (-z nodelete)
}

bool platformAttach() {
	adapter = accesskit_unix_adapter_new(onActivate, NULL, onAction, NULL, onDeactivate, NULL);
	if (!adapter) {
		WARN("Rack Access: could not start AccessKit's AT-SPI adapter, so accessibility is off.");
		return false;
	}
	updateBounds();
	hookGlfw([](bool focused) {
		if (adapter)
			accesskit_unix_adapter_update_window_focus_state(adapter, focused);
	});
	accesskit_unix_adapter_update_window_focus_state(adapter, glfwGetWindowAttrib(APP->window->win, GLFW_FOCUSED) != 0);
	return true;
}

void platformDetach() {
	unhookGlfw();
	if (adapter)
		accesskit_unix_adapter_free(adapter);
	adapter = NULL;
}

void platformUpdateTree() {
	if (!adapter)
		return;
	updateBounds();
	accesskit_unix_adapter_update_if_active(adapter, buildIncrementalTree, NULL);
}

void platformServiceRequests() {}

bool platformReadsGroupNames() {
	return true;
}

bool platformNeedsTextRuns() {
	return true;
}

bool platformReadsValueFirst() {
	return false;
}

bool platformReadsButtonChanges() {
	return false;
}

bool platformAsioDrivers(std::vector<std::string>& names) {
	return false;
}

std::string platformDefaultAudioOutput() {
	return "";
}

// Linda (github.com/getlinda/linda) runs as Python with linda.py as its
// script, and its process keeps Python's name. "linda say" runs the same
// script to speak one sentence and exit, so it doesn't count.
static bool isLindaCommandLine(const std::string& dir) {
	std::ifstream cmdline(dir + "/cmdline", std::ios::binary);
	std::string arg;
	bool script = false;
	while (std::getline(cmdline, arg, '\0')) {
		if (script)
			return arg != "say";
		size_t slash = arg.rfind('/');
		if (arg.compare(slash == std::string::npos ? 0 : slash + 1, std::string::npos, "linda.py") == 0)
			script = true;
	}
	return script;
}

// Orca is the usual screen reader on Linux desktops, and Linda reads through
// AT-SPI too: look for either one's process
bool platformScreenReaderRunning() {
	DIR* proc = opendir("/proc");
	if (!proc)
		return false;
	bool found = false;
	while (struct dirent* d = readdir(proc)) {
		if (d->d_name[0] < '0' || d->d_name[0] > '9')
			continue;
		std::string dir = std::string("/proc/") + d->d_name;
		std::ifstream comm(dir + "/comm");
		std::string name;
		if (!std::getline(comm, name))
			continue;
		if (name == "orca" || (name.compare(0, 6, "python") == 0 && isLindaCommandLine(dir))) {
			found = true;
			break;
		}
	}
	closedir(proc);
	return found;
}

std::string platformScreenReaderReport() {
	return "no Orca or Linda process was found";
}

void platformShowMenu(const std::vector<MenuSpec>& entries, float, float) {
	showMenuLevel(entries, "Rack Access menu");
}

bool platformPromptValue(ValuePrompt& p) {
	std::string text = p.initial;
	int choice = p.initialChoice;
	while (true) {
		std::string out;
		int code;
		if (!p.choices.empty()) {
			int i = chooseFromList(p.title, p.prompt, "Position", p.choices);
			if (i == -2) {
				zenityMissing();
				return false;
			}
			if (i < 0)
				return false;
			choice = i;
			code = 0;
		}
		else if (p.multiline) {
			// zenity edits several lines of text from a file
			char path[] = "/tmp/rack-access-XXXXXX";
			int fd = mkstemp(path);
			if (fd < 0) {
				announce("Could not make a temporary file for editing the text.");
				return false;
			}
			if (write(fd, text.data(), text.size()) < 0) {
			}
			close(fd);
			{
				KeepFullScreen keep;
				code = runZenity({"--text-info", "--editable", "--title=" + p.title + " (" + p.prompt + ")",
					"--width=600", "--height=400", std::string("--filename=") + path}, out);
			}
			unlink(path);
			if (code < 0) {
				zenityMissing();
				return false;
			}
			if (code != 0)
				return false;
			text = out;
		}
		else {
			KeepFullScreen keep;
			std::vector<std::string> args = {"--entry", "--title=" + p.title, "--text=" + markupEscape(p.prompt), "--entry-text=" + text};
			if (p.password)
				args.push_back("--hide-text");
			code = runZenity(args, out);
			if (code < 0) {
				zenityMissing();
				return false;
			}
			if (code != 0)
				return false;
			text = out;
		}
		std::string error = p.apply(text, choice);
		if (error.empty())
			return true;
		platformShowError(error);
	}
}

bool platformChooseModule(ModulePrompt& p) {
	while (true) {
		std::string out;
		int code;
		{
			KeepFullScreen keep;
			code = runZenity({"--entry", "--title=" + p.title, "--text=" + markupEscape("Search the " + p.many + ", or leave this empty to list them all:"), "--entry-text=" + p.search}, out);
		}
		if (code < 0) {
			zenityMissing();
			return false;
		}
		if (code != 0)
			return false;
		p.search = out;
		std::vector<int> indices;
		std::vector<std::string> texts;
		p.filter(p.search, indices, texts);
		if (indices.empty()) {
			platformShowError("No " + p.many + " match \"" + p.search + "\". Try another search.");
			continue;
		}
		std::string found = indices.size() == 1 ? "1 " + p.one + " found." : string::f("%d %s found.", (int) indices.size(), p.many.c_str());
		int i = chooseFromList(p.title, found + " Choose one. Escape goes back to the search.", p.one == "module" ? "Module" : "Effect", texts);
		if (i == -2) {
			zenityMissing();
			return false;
		}
		if (i < 0)
			continue;
		p.chosen = indices[i];
		return true;
	}
}

void platformShowError(const std::string& text) {
	std::string out;
	KeepFullScreen keep;
	// yad has no --error: a message with an error icon and an OK button
	std::vector<std::string> args;
	if (useYad())
		args = {"--title=Rack Access", "--image=dialog-error", "--text=" + markupEscape(text), "--button=OK:0"};
	else
		args = {"--error", "--title=Rack Access", "--text=" + markupEscape(text)};
	if (runZenity(args, out) < 0)
		announce(text);
}

} // namespace rackaccess

#endif
