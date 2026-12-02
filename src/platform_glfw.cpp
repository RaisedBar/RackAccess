// Rack Access on macOS and Linux: keys and window focus, taken from Rack's
// GLFW window. Our callbacks sit in front of Rack's own: a key the plugin
// uses stops there, and everything else goes on to Rack as before.
// (Windows uses a subclass of the window instead; see platform_win.cpp.)

#if !defined(_WIN32)

#include "platform.hpp"

using namespace rack;

namespace rackaccess {
namespace {

GLFWkeyfun rackKeyCallback = NULL;
GLFWwindowfocusfun rackFocusCallback = NULL;
std::function<void(bool)> focusHandler;
bool hooked = false;

void keyCallback(GLFWwindow* win, int key, int scancode, int action, int mods) {
	if ((action == GLFW_PRESS || action == GLFW_REPEAT) && handleKey(key, mods))
		return;
	if (rackKeyCallback)
		rackKeyCallback(win, key, scancode, action, mods);
}

void focusCallback(GLFWwindow* win, int focused) {
	if (focusHandler)
		runGuarded("window focus", [&]() { focusHandler(focused != 0); });
	if (rackFocusCallback)
		rackFocusCallback(win, focused);
}

} // namespace

void hookGlfw(const std::function<void(bool focused)>& onFocus) {
	if (hooked)
		return;
	GLFWwindow* win = APP->window->win;
	focusHandler = onFocus;
	rackKeyCallback = glfwSetKeyCallback(win, keyCallback);
	rackFocusCallback = glfwSetWindowFocusCallback(win, focusCallback);
	hooked = true;
}

void unhookGlfw() {
	if (!hooked)
		return;
	if (contextGet() && APP->window && APP->window->win) {
		GLFWwindow* win = APP->window->win;
		glfwSetKeyCallback(win, rackKeyCallback);
		glfwSetWindowFocusCallback(win, rackFocusCallback);
	}
	focusHandler = NULL;
	hooked = false;
}

} // namespace rackaccess

#endif
