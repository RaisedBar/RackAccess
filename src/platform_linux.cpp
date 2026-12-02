// Rack Access on Linux: AT-SPI (for Orca) through AccessKit's Unix adapter,
// keys from Rack's GLFW window (platform_glfw.cpp), and menus and dialogs
// shown with zenity.
//
// Design notes:
// - Plugins on Linux have no toolkit for menus and dialogs. Rack itself shows
//   its file dialogs with zenity, so Rack users have it already, and its
//   windows are ordinary GTK ones, which Orca reads. Menus are zenity lists:
//   choosing a submenu opens another list, and Escape goes back a level.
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

// Runs zenity with these arguments and waits for it. Returns its exit code
// (0 for OK, 1 for Cancel or Escape), or -1 if it couldn't run, and puts
// what it printed in out.
int runZenity(const std::vector<std::string>& args, std::string& out) {
	out.clear();
	int fds[2];
	if (pipe(fds) != 0)
		return -1;
	std::vector<std::string> all;
	all.push_back("zenity");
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
	int err = posix_spawnp(&pid, "zenity", &actions, NULL, argv.data(), environ);
	posix_spawn_file_actions_destroy(&actions);
	close(fds[1]);
	if (err != 0) {
		close(fds[0]);
		WARN("Rack Access: could not run zenity: %s", strerror(err));
		return -1;
	}
	char buf[4096];
	ssize_t n;
	while ((n = read(fds[0], buf, sizeof(buf))) > 0)
		out.append(buf, n);
	close(fds[0]);
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	if (!WIFEXITED(status))
		return -1;
	int code = WEXITSTATUS(status);
	if (code == 127) {
		WARN("Rack Access: zenity is not installed");
		return -1;
	}
	out = trim(out);
	return code;
}

void zenityMissing() {
	announce("Rack Access needs the zenity program for menus and dialogs. Install it with your package manager, for example: sudo apt install zenity.");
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

// Orca is the screen reader on Linux desktops: look for its process
bool platformScreenReaderRunning() {
	DIR* proc = opendir("/proc");
	if (!proc)
		return false;
	bool found = false;
	while (struct dirent* d = readdir(proc)) {
		if (d->d_name[0] < '0' || d->d_name[0] > '9')
			continue;
		std::ifstream comm(std::string("/proc/") + d->d_name + "/comm");
		std::string name;
		if (std::getline(comm, name) && name == "orca") {
			found = true;
			break;
		}
	}
	closedir(proc);
	return found;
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
			code = runZenity({"--entry", "--title=" + p.title, "--text=" + markupEscape(p.prompt), "--entry-text=" + text}, out);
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
			code = runZenity({"--entry", "--title=" + p.title, "--text=" + markupEscape("Search for a module, or leave this empty to list them all:"), "--entry-text=" + p.search}, out);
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
			platformShowError("No modules match \"" + p.search + "\". Try another search.");
			continue;
		}
		std::string found = indices.size() == 1 ? "1 module found." : string::f("%d modules found.", (int) indices.size());
		int i = chooseFromList(p.title, found + " Choose one to add. Escape goes back to the search.", "Module", texts);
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
	if (runZenity({"--error", "--title=Rack Access", "--text=" + markupEscape(text)}, out) < 0)
		announce(text);
}

} // namespace rackaccess

#endif
