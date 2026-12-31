// Rack Access on Windows: UI Automation through AccessKit's Windows adapter,
// keys from a subclass of Rack's window, and native Win32 menus and dialogs.
//
// Design notes (see the report for details):
// - AccessKit's subclassing adapter refuses windows that are already
//   visible, and Rack's window always is by the time a plugin loads. So we
//   use the plain adapter and subclass the window ourselves.
// - After attaching late, JAWS only notices the new tree if AccessKit is
//   activated straight away and keyboard focus is bounced (spike 1, method 4).
// - GLFW doesn't pass key messages on to DefWindowProc, so Windows never
//   turns the Applications key or Shift+F10 into WM_CONTEXTMENU; we take
//   those keys ourselves, and F10 so the window doesn't enter menu mode.

#if defined(_WIN32)

#include "platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <mmdeviceapi.h>
#include <algorithm>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

using namespace rack;

namespace rackaccess {

const bool platformReadsTextValue = true;
const bool platformSelectorIsComboBox = true;
namespace {

// From uiautomationcoreapi.h, which does not compile on its own under MinGW.
const long UIA_ROOT_OBJECT_ID = -25;
extern "C" HRESULT WINAPI UiaDisconnectAllProviders(void);
const UINT_PTR SUBCLASS_ID = 0x4A11;

HWND hwnd = NULL;
accesskit_windows_adapter* adapter = NULL;
HHOOK startupHook = NULL;
// When a screen reader last had reason to ask about Rack's window: the tree
// was sent, the window gained or lost focus, or it asked something
double lastActivity = 0;
// Our menu is about to open (see WM_INITMENUPOPUP)
bool menuOpening = false;
// While our menu is open: its commands, the highlighted command (from
// WM_MENUSELECT), and the command already run before closing, if any
const std::vector<const MenuSpec*>* menuCommands = NULL;
UINT menuHighlight = 0;
UINT menuRanEarly = 0;
HHOOK menuFilter = NULL;

void raise(accesskit_windows_queued_events* ev) {
	if (ev)
		accesskit_windows_queued_events_raise(ev);
}

std::wstring widen(const std::string& s) {
	if (s.empty())
		return L"";
	int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), NULL, 0);
	std::wstring w(n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), &w[0], n);
	return w;
}

std::string narrow(const std::wstring& w) {
	if (w.empty())
		return "";
	int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), NULL, 0, NULL, NULL);
	std::string s(n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), &s[0], n, NULL, NULL);
	return s;
}

void onAction(accesskit_action_request* req, void*) {
	// Called on a screen reader thread: the core runs it on Rack's main thread
	queueAction(req->action, req->target_node);
	accesskit_action_request_free(req);
}

// Windows virtual key to GLFW key code, for the keys the core uses
int glfwKeyFor(WPARAM vk) {
	if (vk >= 'A' && vk <= 'Z')
		return (int) vk;  // GLFW uses the same codes for letters
	switch (vk) {
	case VK_TAB: return GLFW_KEY_TAB;
	case VK_UP: return GLFW_KEY_UP;
	case VK_DOWN: return GLFW_KEY_DOWN;
	case VK_LEFT: return GLFW_KEY_LEFT;
	case VK_RIGHT: return GLFW_KEY_RIGHT;
	case VK_PRIOR: return GLFW_KEY_PAGE_UP;
	case VK_NEXT: return GLFW_KEY_PAGE_DOWN;
	case VK_HOME: return GLFW_KEY_HOME;
	case VK_END: return GLFW_KEY_END;
	case VK_SPACE: return GLFW_KEY_SPACE;
	case VK_RETURN: return GLFW_KEY_ENTER;
	case VK_F1: return GLFW_KEY_F1;
	case VK_F2: return GLFW_KEY_F2;
	case VK_F3: return GLFW_KEY_F3;
	case VK_F4: return GLFW_KEY_F4;
	case VK_F5: return GLFW_KEY_F5;
	case VK_F6: return GLFW_KEY_F6;
	case VK_F7: return GLFW_KEY_F7;
	case VK_F8: return GLFW_KEY_F8;
	case VK_F10: return GLFW_KEY_F10;
	case VK_DELETE: return GLFW_KEY_DELETE;
	case VK_BACK: return GLFW_KEY_BACKSPACE;
	case VK_APPS: return GLFW_KEY_MENU;
	case VK_ESCAPE: return GLFW_KEY_ESCAPE;
	}
	return GLFW_KEY_UNKNOWN;
}

int currentMods() {
	int mods = 0;
	if (GetKeyState(VK_SHIFT) < 0)
		mods |= GLFW_MOD_SHIFT;
	if (GetKeyState(VK_CONTROL) < 0)
		mods |= GLFW_MOD_CONTROL;
	if (GetKeyState(VK_MENU) < 0)
		mods |= GLFW_MOD_ALT;
	return mods;
}

LRESULT CALLBACK subclassProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
	// Rack is shutting down: its context and scene may already be gone
	if (msg == WM_NCDESTROY || !contextGet() || !APP->scene) {
		if (msg == WM_NCDESTROY)
			runGuarded("detach", []() { detach(); });
		return DefSubclassProc(h, msg, wp, lp);
	}
	bool handled = false;
	LRESULT result = 0;
	runGuarded("the window procedure", [&]() {
		switch (msg) {
		case WM_GETOBJECT:
			lastActivity = system::getTime();
			if (adapter) {
				accesskit_opt_lresult r = accesskit_windows_adapter_handle_wm_getobject(adapter, wp, lp, buildFullTree, NULL);
				if (r.has_value) {
					handled = true;
					result = r.value;
				}
			}
			break;
		case WM_SETFOCUS:
		case WM_KILLFOCUS:
			lastActivity = system::getTime();
			if (adapter)
				raise(accesskit_windows_adapter_update_window_focus_state(adapter, msg == WM_SETFOCUS));
			break;
		case WM_KEYDOWN:
		case WM_SYSKEYDOWN: {
			// F10 and Shift+F10 arrive as system keys
			int key = glfwKeyFor(wp);
			if (key != GLFW_KEY_UNKNOWN && handleKey(key, currentMods()))
				handled = true;
			break;
		}
		case WM_MENUSELECT:
			if (menuCommands) {
				UINT flags = HIWORD(wp);
				bool command = flags != 0xFFFF && !(flags & (MF_POPUP | MF_SEPARATOR | MF_GRAYED | MF_DISABLED));
				menuHighlight = command ? LOWORD(wp) : 0;
			}
			break;
		case WM_INITMENUPOPUP:
			// Select the first item as soon as our menu opens, as Windows'
			// own context menus do, so screen readers read it straight away.
			// The menu's own loop takes this key, since it is now running.
			if (menuOpening) {
				menuOpening = false;
				PostMessageW(h, WM_KEYDOWN, VK_DOWN, 0);
			}
			break;
		case WM_CONTEXTMENU:
			// In case Windows does send one from the keyboard: we already
			// showed our menu on the key press
			if (adapter && lp == -1)
				handled = true;
			break;
		}
	});
	if (handled)
		return result;
	return DefSubclassProc(h, msg, wp, lp);
}

// Runs whenever Rack's main thread takes a message from its queue, from
// before Rack's window exists. Does nothing once accessibility is on.
LRESULT CALLBACK startupHookProc(int code, WPARAM wp, LPARAM lp) {
	if (code >= 0 && !isAttached())
		runGuarded("start-up", []() { tryAutoAttach(); });
	return CallNextHookEx(startupHook, code, wp, lp);
}

// --- Menus ---

// Menus treat & as a mnemonic marker, so double any in names
std::wstring menuText(const std::string& s) {
	std::wstring w = widen(s), out;
	for (wchar_t c : w) {
		out += c;
		if (c == L'&')
			out += L'&';
	}
	return out;
}

void buildMenu(HMENU h, const std::vector<MenuSpec>& entries, std::vector<const MenuSpec*>& commands) {
	for (const MenuSpec& e : entries) {
		std::wstring text = (e.mnemonic ? L"&" : L"") + menuText(e.text);
		if (!e.shortcut.empty())
			text += L"\t" + widen(e.shortcut);
		UINT flags = MF_STRING | (e.disabled ? MF_GRAYED : 0) | (e.checked ? MF_CHECKED : 0);
		switch (e.kind) {
		case MenuSpec::SEPARATOR:
			AppendMenuW(h, MF_SEPARATOR, 0, NULL);
			break;
		case MenuSpec::LABEL:
			AppendMenuW(h, MF_STRING | MF_GRAYED, 0, text.c_str());
			break;
		case MenuSpec::SUBMENU: {
			HMENU sub = CreatePopupMenu();
			buildMenu(sub, e.children, commands);
			AppendMenuW(h, MF_POPUP | flags, (UINT_PTR) sub, text.c_str());
			break;
		}
		case MenuSpec::ITEM:
			commands.push_back(&e);
			AppendMenuW(h, flags, (UINT_PTR) commands.size(), text.c_str());
			break;
		}
	}
}

// --- Dialogs, from in-memory templates so the plugin needs no resource file ---

const WORD ID_VALUE = 100;
const WORD ID_SEARCH = 101;
const WORD ID_COUNT = 102;
const WORD ID_LIST = 103;

struct TemplateWriter {
	std::vector<WORD> v;
	void word(WORD w) { v.push_back(w); }
	void dword(DWORD d) { word(LOWORD(d)); word(HIWORD(d)); }
	void str(const std::wstring& s) {
		for (wchar_t c : s)
			word((WORD) c);
		word(0);
	}
	void align() {
		if (v.size() % 2)
			word(0);
	}
	void header(WORD controls, short cx, short cy, const std::wstring& title) {
		dword(DS_MODALFRAME | DS_SETFONT | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU);
		dword(0);
		word(controls);
		word(0); word(0); word(cx); word(cy);
		word(0);  // no menu
		word(0);  // standard dialog class
		str(title);
		word(9);
		str(L"Segoe UI");
	}
	void item(DWORD style, short x, short y, short cx, short cy, WORD id, WORD cls, const std::wstring& text) {
		align();
		dword(style | WS_CHILD | WS_VISIBLE);
		dword(0);
		word(x); word(y); word(cx); word(cy);
		word(id);
		word(0xFFFF); word(cls);
		str(text);
		word(0);
	}
};

// Runs a modal dialog owned by Rack's window
INT_PTR runDialog(const std::vector<WORD>& tmpl, DLGPROC proc, LPARAM lp) {
	KeepFullScreen keep;
	INT_PTR r = DialogBoxIndirectParamW(GetModuleHandleW(NULL), (LPCDLGTEMPLATEW) tmpl.data(), hwnd, proc, lp);
	if (r == -1)
		announce(string::f("Could not open the dialog. Windows error %lu.", GetLastError()));
	return r;
}

// A field's text exactly as typed, with Windows' \r\n line breaks as \n
std::string rawFieldText(HWND field) {
	int len = GetWindowTextLengthW(field);
	std::wstring buf(len + 1, L'\0');
	GetWindowTextW(field, &buf[0], len + 1);
	buf.resize(len);
	std::string s = narrow(buf), out;
	for (char c : s)
		if (c != '\r')
			out += c;
	return out;
}

std::string fieldText(HWND field) {
	return trim(rawFieldText(field));
}

// Edit controls need \r\n line breaks
std::wstring windowsLines(const std::string& s) {
	std::string out;
	for (char c : s) {
		if (c == '\n')
			out += '\r';
		if (c != '\r')
			out += c;
	}
	return widen(out);
}

void showErrorIn(HWND owner, const std::string& text) {
	MessageBoxW(owner, widen(text).c_str(), L"Rack Access", MB_OK | MB_ICONERROR);
}

INT_PTR CALLBACK valueDialogProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
	ValuePrompt* p = (ValuePrompt*) GetWindowLongPtrW(dlg, DWLP_USER);
	INT_PTR result = FALSE;
	runGuarded("the value dialog", [&]() {
		switch (msg) {
		case WM_INITDIALOG: {
			p = (ValuePrompt*) lp;
			SetWindowLongPtrW(dlg, DWLP_USER, lp);
			HWND field = GetDlgItem(dlg, ID_VALUE);
			if (!p->choices.empty()) {
				for (const std::string& c : p->choices)
					SendMessageW(field, CB_ADDSTRING, 0, (LPARAM) widen(c).c_str());
				SendMessageW(field, CB_SETCURSEL, p->initialChoice, 0);
			}
			else {
				SetWindowTextW(field, windowsLines(p->initial).c_str());
				// Select a single line, so typing replaces it; for several
				// lines put the cursor at the start, ready to read from the top
				if (p->multiline) {
					SendMessageW(field, EM_SETSEL, 0, 0);
				}
				else {
					SendMessageW(field, EM_SETSEL, 0, -1);
				}
			}
			SetFocus(field);
			result = FALSE;  // we set the focus ourselves
			break;
		}
		case WM_COMMAND:
			if (!p)
				break;
			if (LOWORD(wp) == IDOK) {
				HWND field = GetDlgItem(dlg, ID_VALUE);
				std::string text;
				int choice = -1;
				if (!p->choices.empty()) {
					LRESULT i = SendMessageW(field, CB_GETCURSEL, 0, 0);
					choice = (i == CB_ERR) ? -1 : (int) i;
				}
				else {
					text = rawFieldText(field);
				}
				std::string error = p->apply(text, choice);
				if (error.empty()) {
					EndDialog(dlg, IDOK);
				}
				else {
					showErrorIn(dlg, error);
					SetFocus(field);
					SendMessageW(field, EM_SETSEL, 0, -1);
				}
				result = TRUE;
			}
			else if (LOWORD(wp) == IDCANCEL) {
				EndDialog(dlg, IDCANCEL);
				result = TRUE;
			}
			break;
		}
	});
	return result;
}

struct BrowserState {
	ModulePrompt* prompt;
	std::vector<int> indices;
};

void fillBrowserList(HWND dlg, BrowserState& b) {
	std::vector<std::string> texts;
	b.prompt->filter(fieldText(GetDlgItem(dlg, ID_SEARCH)), b.indices, texts);
	HWND list = GetDlgItem(dlg, ID_LIST);
	SendMessageW(list, WM_SETREDRAW, FALSE, 0);
	SendMessageW(list, LB_RESETCONTENT, 0, 0);
	for (const std::string& t : texts)
		SendMessageW(list, LB_ADDSTRING, 0, (LPARAM) widen(t).c_str());
	if (!texts.empty())
		SendMessageW(list, LB_SETCURSEL, 0, 0);
	SendMessageW(list, WM_SETREDRAW, TRUE, 0);
	InvalidateRect(list, NULL, TRUE);
	std::string count = texts.size() == 1 ? "1 found" : string::f("%d found", (int) texts.size());
	std::string many = b.prompt->many;
	many[0] = std::toupper(many[0]);
	SetDlgItemTextW(dlg, ID_COUNT, widen("&" + many + ", " + count + ":").c_str());
}

// Control+F1 in the search box or the list, as in Rack's own browser
const UINT WM_APP_MANUAL = WM_APP + 1;

bool isManualKey(UINT msg, WPARAM wp) {
	return (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp == VK_F1 && GetKeyState(VK_CONTROL) < 0
		&& GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_MENU) >= 0;
}

LRESULT CALLBACK moduleListProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
	if (isManualKey(msg, wp)) {
		PostMessageW(GetParent(h), WM_APP_MANUAL, 0, 0);
		return 0;
	}
	if (msg == WM_NCDESTROY)
		RemoveWindowSubclass(h, moduleListProc, 2);
	return DefSubclassProc(h, msg, wp, lp);
}

// Down or Up in the search box moves to the list, so you can type and then
// arrow straight into the results
LRESULT CALLBACK searchBoxProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR list) {
	if (isManualKey(msg, wp)) {
		PostMessageW(GetParent(h), WM_APP_MANUAL, 0, 0);
		return 0;
	}
	if (msg == WM_KEYDOWN && (wp == VK_DOWN || wp == VK_UP)) {
		SetFocus((HWND) list);
		return 0;
	}
	if (msg == WM_NCDESTROY)
		RemoveWindowSubclass(h, searchBoxProc, 1);
	return DefSubclassProc(h, msg, wp, lp);
}

INT_PTR CALLBACK browserDialogProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
	BrowserState* b = (BrowserState*) GetWindowLongPtrW(dlg, DWLP_USER);
	INT_PTR result = FALSE;
	runGuarded("the module browser", [&]() {
		switch (msg) {
		case WM_INITDIALOG: {
			b = (BrowserState*) lp;
			SetWindowLongPtrW(dlg, DWLP_USER, lp);
			HWND search = GetDlgItem(dlg, ID_SEARCH);
			SetWindowSubclass(search, searchBoxProc, 1, (DWORD_PTR) GetDlgItem(dlg, ID_LIST));
			SetWindowSubclass(GetDlgItem(dlg, ID_LIST), moduleListProc, 2, 0);
			SetWindowTextW(search, widen(b->prompt->search).c_str());  // fills the list through EN_CHANGE
			fillBrowserList(dlg, *b);
			SendMessageW(search, EM_SETSEL, 0, -1);
			SetFocus(search);
			result = FALSE;
			break;
		}
		case WM_APP_MANUAL: {
			if (!b || !b->prompt->openManual)
				break;
			LRESULT sel = SendMessageW(GetDlgItem(dlg, ID_LIST), LB_GETCURSEL, 0, 0);
			std::string message;
			if (sel == LB_ERR || sel >= (LRESULT) b->indices.size())
				message = "Choose a module from the list first, then press Control+F1 to open its user manual.";
			else
				message = b->prompt->openManual(b->indices[sel]);
			if (!message.empty())
				MessageBoxW(dlg, widen(message).c_str(), L"Rack Access", MB_OK | MB_ICONINFORMATION);
			result = TRUE;
			break;
		}
		case WM_COMMAND: {
			if (!b)
				break;
			WORD id = LOWORD(wp), code = HIWORD(wp);
			if (id == ID_SEARCH && code == EN_CHANGE) {
				fillBrowserList(dlg, *b);
			}
			else if (id == IDOK || (id == ID_LIST && code == LBN_DBLCLK)) {
				LRESULT sel = SendMessageW(GetDlgItem(dlg, ID_LIST), LB_GETCURSEL, 0, 0);
				if (sel == LB_ERR || sel >= (LRESULT) b->indices.size()) {
					showErrorIn(dlg, b->indices.empty()
						? "No " + b->prompt->many + " match the search. Change the search text, or press Escape to cancel."
						: "Choose " + b->prompt->article + " " + b->prompt->one + " from the list, or press Escape to cancel.");
					SetFocus(GetDlgItem(dlg, ID_SEARCH));
				}
				else {
					b->prompt->chosen = b->indices[sel];
					EndDialog(dlg, IDOK);
				}
				result = TRUE;
			}
			else if (id == IDCANCEL) {
				EndDialog(dlg, IDCANCEL);
				result = TRUE;
			}
			if (id == IDOK || id == IDCANCEL)
				b->prompt->search = fieldText(GetDlgItem(dlg, ID_SEARCH));
			break;
		}
		}
	});
	return result;
}

} // namespace

void platformInit() {
	startupHook = SetWindowsHookExW(WH_GETMESSAGE, startupHookProc, NULL, GetCurrentThreadId());
	if (!startupHook)
		WARN("Rack Access: could not watch for Rack's window (Windows error %lu). Add the Access module to turn accessibility on.", GetLastError());
}

void platformShutdown() {
	// Left in place, the hook would call an address that no longer holds our
	// code, and Rack would crash as it restarts
	if (startupHook)
		UnhookWindowsHookEx(startupHook);
	startupHook = NULL;
	// Screen readers can still hold parts of the tree, which are AccessKit's
	// objects in this library: have UI Automation let go of them
	UiaDisconnectAllProviders();
}

bool platformAttach() {
	HWND h = glfwGetWin32Window(APP->window->win);
	if (!h) {
		WARN("Rack Access: could not get Rack's window handle, so accessibility is off.");
		return false;
	}
	hwnd = h;
	bool foreground = GetForegroundWindow() == h;
	adapter = accesskit_windows_adapter_new(h, foreground, onAction, NULL);
	if (!SetWindowSubclass(h, subclassProc, SUBCLASS_ID, 0)) {
		WARN("Rack Access: could not subclass Rack's window, so accessibility is off.");
		accesskit_windows_adapter_free(adapter);
		adapter = NULL;
		return false;
	}
	// Activate AccessKit now and bounce keyboard focus, so screen readers
	// (JAWS in particular) notice the new tree. Skip the bounce in full
	// screen, because GLFW minimises full-screen windows that lose focus.
	SendMessageW(h, WM_GETOBJECT, 0, (LPARAM) UIA_ROOT_OBJECT_ID);
	if (foreground) {
		raise(accesskit_windows_adapter_update_window_focus_state(adapter, true));
		if (!APP->window->isFullScreen()) {
			SetFocus(NULL);
			SetFocus(h);
		}
	}
	return true;
}

void platformDetach() {
	if (!adapter)
		return;
	RemoveWindowSubclass(hwnd, subclassProc, SUBCLASS_ID);
	accesskit_windows_adapter_free(adapter);
	adapter = NULL;
	hwnd = NULL;
}

void platformUpdateTree() {
	if (adapter) {
		raise(accesskit_windows_adapter_update_if_active(adapter, buildIncrementalTree, NULL));
		lastActivity = system::getTime();
	}
}

// UI Automation answers most questions on its own threads, but some, such
// as what a module's parent is, need Rack's window to answer messages, and
// Rack only does that once a frame (in glfwPollEvents). Each such question
// takes several messages, so several frames. For a while after anything that
// sets a screen reader asking, answer here for most of each frame, in time
// Rack would otherwise spend asleep waiting for the next one, as the Mac's
// platformServiceRequests does. Only messages sent directly to the window
// are answered. Keys and mouse events stay queued for GLFW, and end the
// wait, so they are handled sooner rather than later.
void platformServiceRequests() {
	if (!adapter)
		return;
	const double ACTIVE = 2.0; // seconds after activity to keep answering
	double now = system::getTime();
	if (now - lastActivity > ACTIVE)
		return;
	// Most of a frame at Rack's frame rate, and at most 12 ms
	double frame = settings::frameRateLimit > 0 ? 1.0 / settings::frameRateLimit : 1.0 / 60;
	double end = now + std::min(0.012, frame * 0.7);
	while (true) {
		DWORD left = (DWORD) std::max(0.0, (end - system::getTime()) * 1000);
		if (left == 0)
			break;
		DWORD woke = MsgWaitForMultipleObjectsEx(0, NULL, left, QS_SENDMESSAGE | QS_INPUT, MWMO_INPUTAVAILABLE);
		if (woke != WAIT_OBJECT_0)
			break;
		// Answers waiting sent messages, and takes nothing from the queue
		MSG m;
		PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
		// Answering may have closed the window
		if (!adapter || HIWORD(GetQueueStatus(QS_INPUT)))
			break;
	}
}

bool platformReadsGroupNames() {
	return true;
}

bool platformNeedsTextRuns() {
	return false;
}

bool platformReadsValueFirst() {
	return false;
}

// With both running, say it, or JAWS would be silent
bool platformReadsButtonChanges() {
	return FindWindowW(L"wxWindowClassNR", L"NVDA") && !FindWindowW(L"JFWUI2", NULL);
}

bool platformAsioDrivers(std::vector<std::string>& names) {
	HKEY list;
	LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ, &list);
	// No list means no ASIO drivers
	if (r == ERROR_FILE_NOT_FOUND)
		return true;
	if (r != ERROR_SUCCESS)
		return false;
	for (DWORD i = 0;; i++) {
		wchar_t key[256];
		DWORD len = 256;
		r = RegEnumKeyExW(list, i, key, &len, NULL, NULL, NULL, NULL);
		if (r != ERROR_SUCCESS)
			break;
		// Rack uses the description, or the key's name if there is none
		wchar_t text[256];
		DWORD size = sizeof(text);
		if (RegGetValueW(list, key, L"Description", RRF_RT_REG_SZ, NULL, text, &size) == ERROR_SUCCESS)
			names.push_back(string::UTF16toUTF8(text));
		names.push_back(string::UTF16toUTF8(key));
	}
	RegCloseKey(list);
	return r == ERROR_NO_MORE_ITEMS;
}

std::string platformDefaultAudioOutput() {
	std::string name;
	IMMDeviceEnumerator* devices = NULL;
	if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**) &devices)))
		return name;
	IMMDevice* device = NULL;
	if (SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
		IPropertyStore* properties = NULL;
		if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties))) {
			// PKEY_Device_FriendlyName, the name Rack uses too
			const PROPERTYKEY key = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
			PROPVARIANT value;
			PropVariantInit(&value);
			if (SUCCEEDED(properties->GetValue(key, &value)) && value.vt == VT_LPWSTR && value.pwszVal)
				name = string::UTF16toUTF8(value.pwszVal);
			PropVariantClear(&value);
			properties->Release();
		}
		device->Release();
	}
	devices->Release();
	return name;
}

bool platformScreenReaderRunning() {
	BOOL on = FALSE;
	SystemParametersInfoW(SPI_GETSCREENREADER, 0, &on, 0);
	return on != FALSE;
}

std::string platformScreenReaderReport() {
	return "Windows says no screen reader is running (SPI_GETSCREENREADER is off)";
}

// Sees keys inside our menu's own loop. Enter on an item marked
// runBeforeClose runs it there, while the menu is still open.
LRESULT CALLBACK menuFilterProc(int code, WPARAM wp, LPARAM lp) {
	if (code == MSGF_MENU && menuCommands && !menuRanEarly) {
		MSG* m = (MSG*) lp;
		if (m->message == WM_KEYDOWN && m->wParam == VK_RETURN && menuHighlight >= 1 && menuHighlight <= menuCommands->size()) {
			const MenuSpec* e = (*menuCommands)[menuHighlight - 1];
			if (e->runBeforeClose && e->action && !e->disabled) {
				menuRanEarly = menuHighlight;
				runGuarded("a menu item", [&]() { e->action(); });
			}
		}
	}
	return CallNextHookEx(menuFilter, code, wp, lp);
}

void platformShowMenu(const std::vector<MenuSpec>& entries, float x, float y) {
	std::vector<const MenuSpec*> commands;
	HMENU m = CreatePopupMenu();
	buildMenu(m, entries, commands);
	POINT pt = {(LONG) x, (LONG) y};
	ClientToScreen(hwnd, &pt);
	int cmd;
	{
		KeepFullScreen keep;
		menuOpening = true;
		menuCommands = &commands;
		menuHighlight = 0;
		menuRanEarly = 0;
		menuFilter = SetWindowsHookExW(WH_MSGFILTER, menuFilterProc, NULL, GetCurrentThreadId());
		// Not TPM_NONOTIFY, so WM_MENUSELECT says which item is highlighted
		cmd = (int) TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd, NULL);
		if (menuFilter)
			UnhookWindowsHookEx(menuFilter);
		menuFilter = NULL;
		menuCommands = NULL;
		menuOpening = false;
	}
	DestroyMenu(m);
	if (cmd >= 1 && (UINT) cmd == menuRanEarly)
		return;
	if (cmd >= 1 && cmd <= (int) commands.size() && commands[cmd - 1]->action)
		commands[cmd - 1]->action();
}

bool platformPromptValue(ValuePrompt& p) {
	if (p.multiline) {
		// Enter starts a new line in the box; Tab moves to OK
		TemplateWriter t;
		t.header(4, 280, 170, widen(p.title));
		t.item(SS_LEFT | SS_NOPREFIX, 7, 7, 266, 18, 0xFFFF, 0x0082, widen(p.prompt));
		t.item(ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_BORDER | WS_TABSTOP, 7, 28, 266, 112, ID_VALUE, 0x0081, L"");
		t.item(BS_PUSHBUTTON | WS_TABSTOP, 169, 148, 50, 14, IDOK, 0x0080, L"OK");
		t.item(BS_PUSHBUTTON | WS_TABSTOP, 223, 148, 50, 14, IDCANCEL, 0x0080, L"Cancel");
		return runDialog(t.v, valueDialogProc, (LPARAM) &p) == IDOK;
	}
	TemplateWriter t;
	t.header(4, 220, 70, widen(p.title));
	// The label comes just before the field, so screen readers use it as the field's name
	t.item(SS_LEFT | SS_NOPREFIX, 7, 7, 206, 18, 0xFFFF, 0x0082, widen(p.prompt));
	if (p.choices.empty())
		t.item(ES_AUTOHSCROLL | (p.password ? ES_PASSWORD : 0) | WS_BORDER | WS_TABSTOP, 7, 28, 206, 14, ID_VALUE, 0x0081, L"");
	else
		t.item(CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 7, 28, 206, 120, ID_VALUE, 0x0085, L"");
	t.item(BS_DEFPUSHBUTTON | WS_TABSTOP, 109, 50, 50, 14, IDOK, 0x0080, L"OK");
	t.item(BS_PUSHBUTTON | WS_TABSTOP, 163, 50, 50, 14, IDCANCEL, 0x0080, L"Cancel");
	return runDialog(t.v, valueDialogProc, (LPARAM) &p) == IDOK;
}

bool platformChooseModule(ModulePrompt& p) {
	BrowserState b;
	b.prompt = &p;
	TemplateWriter t;
	t.header(6, 300, 220, widen(p.title));
	t.item(SS_LEFT, 7, 7, 286, 9, 0xFFFF, 0x0082, L"&Search:");
	t.item(ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 7, 18, 286, 14, ID_SEARCH, 0x0081, L"");
	t.item(SS_LEFT, 7, 38, 286, 9, ID_COUNT, 0x0082, L"&Modules:");
	t.item(LBS_NOTIFY | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_BORDER | WS_TABSTOP, 7, 49, 286, 142, ID_LIST, 0x0083, L"");
	t.item(BS_DEFPUSHBUTTON | WS_TABSTOP, 189, 199, 50, 14, IDOK, 0x0080, widen(p.okText).c_str());
	t.item(BS_PUSHBUTTON | WS_TABSTOP, 243, 199, 50, 14, IDCANCEL, 0x0080, L"Cancel");
	return runDialog(t.v, browserDialogProc, (LPARAM) &b) == IDOK && p.chosen >= 0;
}

void platformShowError(const std::string& text) {
	KeepFullScreen keep;
	showErrorIn(hwnd, text);
}

} // namespace rackaccess

#endif
