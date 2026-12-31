// Rack Access on macOS: the macOS accessibility API (for VoiceOver) through
// AccessKit's subclassing adapter on Rack's GLFW view, keys from Rack's GLFW
// window (platform_glfw.cpp), and native Cocoa menus and dialogs.
//
// Design notes:
// - The plugin's init() runs on the main thread before Rack's window exists.
//   It adds an observer to the main run loop, which runs each time GLFW
//   polls for events, and turns accessibility on once Rack's window is ready
//   and in front, if VoiceOver is running.
// - Menus are NSMenus shown with popUpMenuPositioningItem; prompts are
//   NSAlerts with a text field, pop-up button or search field as their
//   accessory view. VoiceOver reads all of these as standard controls.
// - Rack's own menus (File, Edit, View, Engine, Library, Help) are also put
//   in the Mac's menu bar, after the application menu, so VoiceOver's VO+M
//   reaches them as in any Mac app. Each is built from Rack's menu as it
//   opens, as F10 builds them, and the chosen item runs at the next frame.
// - Written to work with or without automatic reference counting.

#if defined(__APPLE__)

#include "platform.hpp"

#import <Cocoa/Cocoa.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

#if __has_feature(objc_arc)
#define RA_AUTORELEASE(x) (x)
#else
#define RA_AUTORELEASE(x) [(x) autorelease]
#endif

using namespace rack;

// Remembers which item of our menu was chosen
@interface RackAccessMenuTarget : NSObject {
@public
	NSInteger chosen;
}
- (void)choose:(id)sender;
@end

@implementation RackAccessMenuTarget
- (void)choose:(id)sender {
	chosen = [sender tag];
}
@end

// Fills the module browser's list as the search text changes
@interface RackAccessSearchDelegate : NSObject <NSSearchFieldDelegate> {
@public
	rackaccess::ModulePrompt* prompt;
	std::vector<int> indices;
	NSSearchField* search;
	NSPopUpButton* popup;
}
- (void)refill;
@end

// In a multi-line text box in a dialog, Tab and Shift+Tab move to the
// buttons and Escape cancels, as in the Windows dialog, instead of typing a
// tab and offering completions. Return still starts a new line.
@interface RackAccessTextViewDelegate : NSObject <NSTextViewDelegate> {
@public
	NSButton* cancel;
}
@end

@implementation RackAccessTextViewDelegate
- (BOOL)textView:(NSTextView*)textView doCommandBySelector:(SEL)command {
	if (command == @selector(insertTab:)) {
		[[textView window] selectNextKeyView:nil];
		return YES;
	}
	if (command == @selector(insertBacktab:)) {
		[[textView window] selectPreviousKeyView:nil];
		return YES;
	}
	if (command == @selector(cancelOperation:) || command == @selector(complete:)) {
		// Press Cancel, so the alert closes its window as for a click
		[cancel performClick:nil];
		return YES;
	}
	return NO;
}
@end

static NSString* ns(const std::string& s) {
	NSString* str = [NSString stringWithUTF8String:s.c_str()];
	return str ? str : @"";
}

@implementation RackAccessSearchDelegate
- (void)refill {
	std::vector<std::string> texts;
	prompt->filter(std::string([[search stringValue] UTF8String]), indices, texts);
	[popup removeAllItems];
	// Through the menu, because addItemWithTitle: drops duplicate titles
	for (const std::string& t : texts)
		[[popup menu] addItemWithTitle:ns(t) action:nil keyEquivalent:@""];
	std::string found = texts.size() == 1 ? "1 " + prompt->one + " found" : string::f("%d %s found", (int) texts.size(), prompt->many.c_str());
	[popup setAccessibilityLabel:ns(found)];
	if (texts.empty()) {
		[[popup menu] addItemWithTitle:ns("No " + prompt->many + " match the search") action:nil keyEquivalent:@""];
		[popup setEnabled:NO];
	}
	else {
		[popup setEnabled:YES];
		[popup selectItemAtIndex:0];
	}
}
- (void)controlTextDidChange:(NSNotification*)notification {
	rackaccess::runGuarded("the module browser", [&]() { [self refill]; });
}
@end

// One of Rack's menus in the Mac's menu bar: fills itself from Rack's menu
// as it opens, and remembers which item was chosen
@interface RackAccessMenuBarMenu : NSObject <NSMenuDelegate> {
@public
	int index;
	NSInteger chosen;
	std::vector<rackaccess::MenuSpec> entries;
	std::vector<const rackaccess::MenuSpec*> commands;
	std::shared_ptr<void> keep;
}
- (void)choose:(id)sender;
@end

namespace rackaccess {

const bool platformReadsTextValue = true;
const bool platformSelectorIsComboBox = false;
namespace {

accesskit_macos_subclassing_adapter* adapter = NULL;
NSView* view = nil;
CFRunLoopObserverRef observer = NULL;
// When VoiceOver last had reason to ask about Rack's window: the tree was
// sent, or focus came back to it from a dialog, menu or other window
double lastActivity = 0;
id keyMonitor = nil;

void raise(accesskit_macos_queued_events* ev) {
	if (ev)
		accesskit_macos_queued_events_raise(ev);
}

accesskit_tree_update* onActivate(void*) {
	return buildFullTree(NULL);
}

void onAction(accesskit_action_request* req, void*) {
	queueAction(req->action, req->target_node);
	accesskit_action_request_free(req);
}

// Runs each time the main run loop does, which GLFW drives as it polls
void observerCallback(CFRunLoopObserverRef, CFRunLoopActivity, void*) {
	static bool seen = false;
	if (!seen) {
		seen = true;
		INFO("Rack Access: the run loop check for VoiceOver is running");
	}
	if (!isAttached())
		runGuarded("start-up", []() { tryAutoAttach(); });
}

// target gets choose: with the chosen item's tag, its index in commands plus 1
void buildMenu(NSMenu* menu, const std::vector<MenuSpec>& entries, std::vector<const MenuSpec*>& commands, id target) {
	[menu setAutoenablesItems:NO];
	for (const MenuSpec& e : entries) {
		if (e.kind == MenuSpec::SEPARATOR) {
			[menu addItem:[NSMenuItem separatorItem]];
			continue;
		}
		// Our shortcuts are handled by the plugin, not the menu, so show them
		// as part of the title
		std::string title = e.text;
		if (!e.shortcut.empty())
			title += " (" + e.shortcut + ")";
		NSMenuItem* item = RA_AUTORELEASE([[NSMenuItem alloc] initWithTitle:ns(title) action:nil keyEquivalent:@""]);
		[item setEnabled:!e.disabled && e.kind != MenuSpec::LABEL];
		if (e.kind == MenuSpec::SUBMENU) {
			NSMenu* sub = RA_AUTORELEASE([[NSMenu alloc] initWithTitle:ns(e.text)]);
			buildMenu(sub, e.children, commands, target);
			[item setSubmenu:sub];
		}
		else if (e.kind == MenuSpec::ITEM) {
			commands.push_back(&e);
			[item setTarget:target];
			[item setAction:@selector(choose:)];
			[item setTag:(NSInteger) commands.size()];
			[item setState:e.checked ? NSControlStateValueOn : NSControlStateValueOff];
		}
		[menu addItem:item];
	}
}

// macOS sends Control+Tab through the key-equivalent and key-view-loop
// path, so it never reaches GLFW's key callback. Take it from Rack's window
// before Cocoa does, and give it to the core like any other key.
NSEvent* onKeyDown(NSEvent* event) {
	if (!view || [event window] != [view window] || [event keyCode] != 48 /* Tab */)
		return event;
	NSEventModifierFlags flags = [event modifierFlags];
	if (!(flags & NSEventModifierFlagControl))
		return event;
	int mods = GLFW_MOD_CONTROL;
	if (flags & NSEventModifierFlagShift)
		mods |= GLFW_MOD_SHIFT;
	if (flags & NSEventModifierFlagOption)
		mods |= GLFW_MOD_ALT;
	if (flags & NSEventModifierFlagCommand)
		mods |= GLFW_MOD_SUPER;
	return handleKey(GLFW_KEY_TAB, mods) ? nil : event;
}

// Runs a dialog, then makes sure it is gone and Rack's window has the keys
// again: otherwise keys can go nowhere after the dialog closes
NSModalResponse runAlert(NSAlert* alert) {
	NSModalResponse r;
	{
		KeepFullScreen keep;
		r = [alert runModal];
	}
	[[alert window] orderOut:nil];
	// Before VoiceOver reads the window again
	focusReturned();
	NSWindow* rackWindow = [view window];
	if (rackWindow) {
		[rackWindow makeKeyAndOrderFront:nil];
		[rackWindow makeFirstResponder:view];
	}
	// VoiceOver now reads Rack's window again
	lastActivity = system::getTime();
	return r;
}

// Rack's menus in the Mac's menu bar, while accessibility is on
NSMutableArray* menuBarItems = nil;
NSMutableArray* menuBarMenus = nil;
// Menus that have closed: their chosen item runs, and their Rack menus are
// let go, at the next frame, after the menu has finished closing
NSMutableArray* closedMenus = nil;

void installMenuBar() {
	NSMenu* bar = [NSApp mainMenu];
	if (!bar) {
		WARN("Rack Access: the Mac has no menu bar for this app, so Rack's menus are only on F10.");
		return;
	}
	menuBarItems = [[NSMutableArray alloc] init];
	menuBarMenus = [[NSMutableArray alloc] init];
	closedMenus = [[NSMutableArray alloc] init];
	std::vector<std::string> titles = rackMenuBarTitles();
	// After the application menu, which is always first
	NSInteger at = [bar numberOfItems] > 0 ? 1 : 0;
	for (int i = 0; i < (int) titles.size(); i++) {
		RackAccessMenuBarMenu* owner = RA_AUTORELEASE([[RackAccessMenuBarMenu alloc] init]);
		owner->index = i;
		owner->chosen = 0;
		NSMenu* menu = RA_AUTORELEASE([[NSMenu alloc] initWithTitle:ns(titles[i])]);
		[menu setAutoenablesItems:NO];
		// Filled as it opens; an empty menu might not open at all
		NSMenuItem* placeholder = RA_AUTORELEASE([[NSMenuItem alloc] initWithTitle:@"Loading" action:nil keyEquivalent:@""]);
		[placeholder setEnabled:NO];
		[menu addItem:placeholder];
		[menu setDelegate:owner];
		NSMenuItem* item = RA_AUTORELEASE([[NSMenuItem alloc] initWithTitle:ns(titles[i]) action:nil keyEquivalent:@""]);
		[item setSubmenu:menu];
		[bar insertItem:item atIndex:at + i];
		[menuBarItems addObject:item];
		// The menu holds its delegate weakly
		[menuBarMenus addObject:owner];
	}
}

// Runs the item chosen in a menu bar menu, and lets go of Rack's menus
// once closed
void serviceMenuBar() {
	if (!closedMenus || [closedMenus count] == 0)
		return;
	NSArray* closed = RA_AUTORELEASE([closedMenus copy]);
	[closedMenus removeAllObjects];
	for (RackAccessMenuBarMenu* owner in closed) {
		std::function<void()> action;
		if (owner->chosen >= 1 && owner->chosen <= (NSInteger) owner->commands.size())
			action = owner->commands[owner->chosen - 1]->action;
		owner->chosen = 0;
		focusReturned();
		if (action)
			runGuarded("a menu bar item", action);
		owner->commands.clear();
		owner->entries.clear();
		owner->keep.reset();
	}
}

void removeMenuBar() {
	if (!menuBarItems)
		return;
	NSMenu* bar = [NSApp mainMenu];
	for (NSMenuItem* item in menuBarItems) {
		[[item submenu] setDelegate:nil];
		if (bar && [bar indexOfItem:item] >= 0)
			[bar removeItem:item];
	}
	for (RackAccessMenuBarMenu* owner in menuBarMenus) {
		owner->commands.clear();
		owner->entries.clear();
		owner->keep.reset();
	}
#if !__has_feature(objc_arc)
	[menuBarItems release];
	[menuBarMenus release];
	[closedMenus release];
#endif
	menuBarItems = nil;
	menuBarMenus = nil;
	closedMenus = nil;
}

void removeObserver() {
	if (!observer)
		return;
	CFRunLoopRemoveObserver(CFRunLoopGetMain(), observer, kCFRunLoopCommonModes);
	CFRelease(observer);
	observer = NULL;
}

} // namespace

// The observer is still there if accessibility never turned on
void platformShutdown() {
	removeObserver();
}

void platformInit() {
	observer = CFRunLoopObserverCreate(kCFAllocatorDefault, kCFRunLoopAllActivities, true, 0, observerCallback, NULL);
	if (observer) {
		CFRunLoopAddObserver(CFRunLoopGetMain(), observer, kCFRunLoopCommonModes);
		INFO("Rack Access: watching the main run loop for Rack's window");
	}
	else
		WARN("Rack Access: could not watch for Rack's window. Add the Access module to turn accessibility on.");
}

bool platformAttach() {
	NSWindow* window = (NSWindow*) glfwGetCocoaWindow(APP->window->win);
	view = window ? [window contentView] : nil;
	if (!view) {
		WARN("Rack Access: could not get Rack's window view, so accessibility is off.");
		return false;
	}
	adapter = accesskit_macos_subclassing_adapter_new((__bridge void*) view, onActivate, NULL, onAction, NULL);
	if (!adapter) {
		WARN("Rack Access: could not start AccessKit's macOS adapter, so accessibility is off.");
		return false;
	}
	hookGlfw([](bool focused) {
		lastActivity = system::getTime();
		if (focused)
			focusReturned();
		if (adapter)
			raise(accesskit_macos_subclassing_adapter_update_view_focus_state(adapter, focused));
	});
	raise(accesskit_macos_subclassing_adapter_update_view_focus_state(adapter, [window isKeyWindow]));
	installMenuBar();
	keyMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:^NSEvent*(NSEvent* event) {
		return onKeyDown(event);
	}];
#if !__has_feature(objc_arc)
	[keyMonitor retain];
#endif
	removeObserver();
	return true;
}

void platformDetach() {
	removeMenuBar();
	if (keyMonitor) {
		[NSEvent removeMonitor:keyMonitor];
#if !__has_feature(objc_arc)
		[keyMonitor release];
#endif
		keyMonitor = nil;
	}
	unhookGlfw();
	if (adapter)
		accesskit_macos_subclassing_adapter_free(adapter);
	adapter = NULL;
	view = nil;
}

void platformUpdateTree() {
	if (adapter) {
		raise(accesskit_macos_subclassing_adapter_update_if_active(adapter, buildIncrementalTree, NULL));
		lastActivity = system::getTime();
	}
}

// VoiceOver asks for one thing at a time, waiting for each answer, and the
// answers come from the main run loop, which Rack only runs once a frame
// (in glfwPollEvents). After a focus change VoiceOver asks dozens of
// questions, so it would hear the new control only after dozens of frames.
// For a while after anything that sets VoiceOver asking, run the run loop
// here for most of each frame, in time Rack would otherwise spend asleep
// waiting for the next frame. Keys and mouse events are only queued by
// this; GLFW still handles them in its own poll.
void platformServiceRequests() {
	serviceMenuBar();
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
		double left = end - system::getTime();
		if (left <= 0)
			break;
		CFRunLoopRunInMode(kCFRunLoopDefaultMode, left, true);
	}
}

bool platformReadsGroupNames() {
	return false;
}

bool platformNeedsTextRuns() {
	return true;
}

bool platformReadsValueFirst() {
	return true;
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

namespace {

bool workspaceSaysVoiceOver() {
	if (@available(macOS 10.13, *))
		return [[NSWorkspace sharedWorkspace] isVoiceOverEnabled];
	return false;
}

bool voiceOverProcessRunning() {
	return [[NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.VoiceOver"] count] > 0;
}

// VoiceOver's own on/off setting: 1 on, 0 off, -1 couldn't be read. Only
// logged, not trusted to turn on, since it could be left over.
int voiceOverSetting() {
	CFStringRef domain = CFSTR("com.apple.universalaccess");
	CFPreferencesAppSynchronize(domain);
	Boolean valid = false;
	Boolean on = CFPreferencesGetAppBooleanValue(CFSTR("voiceOverOnOffKey"), domain, &valid);
	return valid ? (on ? 1 : 0) : -1;
}

} // namespace

// Either check is enough: NSWorkspace's property alone was not seen to
// work on every Mac
bool platformScreenReaderRunning() {
	@autoreleasepool {
		return workspaceSaysVoiceOver() || voiceOverProcessRunning();
	}
}

std::string platformScreenReaderReport() {
	@autoreleasepool {
		int setting = voiceOverSetting();
		return std::string("NSWorkspace says VoiceOver is ") + (workspaceSaysVoiceOver() ? "on" : "off")
			+ ", VoiceOver's process is " + (voiceOverProcessRunning() ? "running" : "not running")
			+ ", and VoiceOver's setting is " + (setting == 1 ? "on" : setting == 0 ? "off" : "unreadable");
	}
}

void platformShowMenu(const std::vector<MenuSpec>& entries, float x, float y) {
	const MenuSpec* chosen = NULL;
	@autoreleasepool {
		RackAccessMenuTarget* target = RA_AUTORELEASE([[RackAccessMenuTarget alloc] init]);
		target->chosen = 0;
		NSMenu* menu = RA_AUTORELEASE([[NSMenu alloc] initWithTitle:@"Rack Access"]);
		std::vector<const MenuSpec*> commands;
		buildMenu(menu, entries, commands, target);
		// x and y are physical pixels from the top left; the view uses points,
		// usually from the bottom left
		CGFloat scale = [[view window] backingScaleFactor];
		if (scale <= 0)
			scale = 1;
		NSPoint p = NSMakePoint(x / scale, [view isFlipped] ? y / scale : [view bounds].size.height - y / scale);
		{
			KeepFullScreen keep;
			[menu popUpMenuPositioningItem:nil atLocation:p inView:view];
		}
		lastActivity = system::getTime();
		focusReturned();
		if (target->chosen >= 1 && target->chosen <= (NSInteger) commands.size())
			chosen = commands[target->chosen - 1];
	}
	if (chosen && chosen->action)
		chosen->action();
}

bool platformPromptValue(ValuePrompt& p) {
	std::string text = p.initial;
	int choice = p.initialChoice;
	while (true) {
		bool ok;
		@autoreleasepool {
			NSAlert* alert = RA_AUTORELEASE([[NSAlert alloc] init]);
			[alert setMessageText:ns(p.title)];
			[alert setInformativeText:ns(p.prompt)];
			[alert addButtonWithTitle:@"OK"];
			[alert addButtonWithTitle:@"Cancel"];
			NSTextField* field = nil;
			NSPopUpButton* popup = nil;
			NSTextView* textView = nil;
			// Held here, since the text view holds its delegate weakly
			RackAccessTextViewDelegate* textDelegate = nil;
			if (p.multiline) {
				// Return starts a new line in the box; Tab moves to the buttons
				NSScrollView* scroll = RA_AUTORELEASE([[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 400, 160)]);
				[scroll setHasVerticalScroller:YES];
				[scroll setBorderType:NSBezelBorder];
				textView = RA_AUTORELEASE([[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 400, 160)]);
				[textView setRichText:NO];
				[textView setFieldEditor:NO];
				[textView setString:ns(text)];
				// Cursor at the start, ready to read from the top
				[textView setSelectedRange:NSMakeRange(0, 0)];
				[textView setAccessibilityLabel:ns(p.prompt)];
				textDelegate = RA_AUTORELEASE([[RackAccessTextViewDelegate alloc] init]);
				textDelegate->cancel = [[alert buttons] objectAtIndex:1];
				[textView setDelegate:textDelegate];
				[scroll setDocumentView:textView];
				[alert setAccessoryView:scroll];
			}
			else if (p.choices.empty()) {
				if (p.password)
					field = RA_AUTORELEASE([[NSSecureTextField alloc] initWithFrame:NSMakeRect(0, 0, 300, 24)]);
				else
					field = RA_AUTORELEASE([[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 300, 24)]);
				[field setStringValue:ns(text)];
				[field setAccessibilityLabel:ns(p.prompt)];
				[alert setAccessoryView:field];
			}
			else {
				popup = RA_AUTORELEASE([[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 300, 26) pullsDown:NO]);
				for (const std::string& c : p.choices)
					[[popup menu] addItemWithTitle:ns(c) action:nil keyEquivalent:@""];
				[popup selectItemAtIndex:choice];
				[popup setAccessibilityLabel:ns(p.prompt)];
				[alert setAccessoryView:popup];
			}
			[alert layout];
			[[alert window] setInitialFirstResponder:textView ? (NSView*) textView : field ? (NSView*) field : (NSView*) popup];
			NSModalResponse r = runAlert(alert);
			if (textView)
				[textView setDelegate:nil];
			ok = (r == NSAlertFirstButtonReturn);
			if (ok) {
				if (textView)
					text = std::string([[textView string] UTF8String]);
				if (field)
					text = std::string([[field stringValue] UTF8String]);
				if (popup)
					choice = (int) [popup indexOfSelectedItem];
			}
		}
		if (!ok)
			return false;
		std::string error = p.apply(text, choice);
		if (error.empty())
			return true;
		platformShowError(error);
	}
}

bool platformChooseModule(ModulePrompt& p) {
	while (true) {
		bool ok;
		bool empty = false;
		@autoreleasepool {
			NSAlert* alert = RA_AUTORELEASE([[NSAlert alloc] init]);
			[alert setMessageText:ns(p.title)];
			[alert setInformativeText:ns("Type to search, then choose " + p.article + " " + p.one + " from the list.")];
			[alert addButtonWithTitle:ns(p.okText)];
			[alert addButtonWithTitle:@"Cancel"];

			NSView* box = RA_AUTORELEASE([[NSView alloc] initWithFrame:NSMakeRect(0, 0, 400, 64)]);
			NSSearchField* search = RA_AUTORELEASE([[NSSearchField alloc] initWithFrame:NSMakeRect(0, 36, 400, 24)]);
			[search setAccessibilityLabel:@"Search"];
			[search setStringValue:ns(p.search)];
			NSPopUpButton* popup = RA_AUTORELEASE([[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 400, 26) pullsDown:NO]);
			[box addSubview:search];
			[box addSubview:popup];
			[alert setAccessoryView:box];

			RackAccessSearchDelegate* delegate = RA_AUTORELEASE([[RackAccessSearchDelegate alloc] init]);
			delegate->prompt = &p;
			delegate->search = search;
			delegate->popup = popup;
			[search setDelegate:delegate];
			[delegate refill];

			[alert layout];
			[[alert window] setInitialFirstResponder:search];
			NSModalResponse r = runAlert(alert);
			[search setDelegate:nil];
			p.search = std::string([[search stringValue] UTF8String]);
			ok = (r == NSAlertFirstButtonReturn);
			if (ok) {
				NSInteger sel = [popup indexOfSelectedItem];
				if (delegate->indices.empty() || sel < 0 || sel >= (NSInteger) delegate->indices.size())
					empty = true;
				else
					p.chosen = delegate->indices[sel];
			}
		}
		if (!ok)
			return false;
		if (!empty)
			return true;
		platformShowError("No " + p.many + " match the search. Change the search text, or press Escape to cancel.");
	}
}

void platformShowError(const std::string& text) {
	@autoreleasepool {
		NSAlert* alert = RA_AUTORELEASE([[NSAlert alloc] init]);
		[alert setAlertStyle:NSAlertStyleWarning];
		[alert setMessageText:@"Rack Access"];
		[alert setInformativeText:ns(text)];
		[alert addButtonWithTitle:@"OK"];
		runAlert(alert);
	}
}

} // namespace rackaccess

@implementation RackAccessMenuBarMenu
- (void)menuNeedsUpdate:(NSMenu*)menu {
	rackaccess::runGuarded("a menu bar menu", [&]() {
		[menu removeAllItems];
		chosen = 0;
		commands.clear();
		entries.clear();
		keep.reset();
		if (rackaccess::rackMenuBarMenu(index, entries, keep)) {
			rackaccess::buildMenu(menu, entries, commands, self);
		}
		else {
			NSMenuItem* item = RA_AUTORELEASE([[NSMenuItem alloc] initWithTitle:@"Not available" action:nil keyEquivalent:@""]);
			[item setEnabled:NO];
			[menu addItem:item];
		}
	});
}
// Rack's own key handling takes its shortcuts; these menus only show
// them. Saying so stops macOS filling every menu, which clicks Rack's menu
// buttons, each time a Command key is pressed.
- (BOOL)menuHasKeyEquivalent:(NSMenu*)menu forEvent:(NSEvent*)event target:(id*)target action:(SEL*)action {
	return NO;
}
- (void)choose:(id)sender {
	chosen = [sender tag];
}
- (void)menuDidClose:(NSMenu*)menu {
	rackaccess::lastActivity = rack::system::getTime();
	if (rackaccess::closedMenus && ![rackaccess::closedMenus containsObject:self])
		[rackaccess::closedMenus addObject:self];
}
@end

#endif
