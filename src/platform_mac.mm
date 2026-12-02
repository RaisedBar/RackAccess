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
	std::string found = texts.size() == 1 ? "1 module found" : string::f("%d modules found", (int) texts.size());
	[popup setAccessibilityLabel:ns("Modules, " + found)];
	if (texts.empty()) {
		[[popup menu] addItemWithTitle:@"No modules match the search" action:nil keyEquivalent:@""];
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

namespace rackaccess {
namespace {

accesskit_macos_subclassing_adapter* adapter = NULL;
NSView* view = nil;
CFRunLoopObserverRef observer = NULL;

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
	if (!isAttached())
		runGuarded("start-up", []() { tryAutoAttach(); });
}

void buildMenu(NSMenu* menu, const std::vector<MenuSpec>& entries, std::vector<const MenuSpec*>& commands, RackAccessMenuTarget* target) {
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

} // namespace

void platformInit() {
	observer = CFRunLoopObserverCreate(kCFAllocatorDefault, kCFRunLoopAllActivities, true, 0, observerCallback, NULL);
	if (observer)
		CFRunLoopAddObserver(CFRunLoopGetMain(), observer, kCFRunLoopCommonModes);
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
		if (adapter)
			raise(accesskit_macos_subclassing_adapter_update_view_focus_state(adapter, focused));
	});
	raise(accesskit_macos_subclassing_adapter_update_view_focus_state(adapter, [window isKeyWindow]));
	if (observer) {
		CFRunLoopRemoveObserver(CFRunLoopGetMain(), observer, kCFRunLoopCommonModes);
		CFRelease(observer);
		observer = NULL;
	}
	return true;
}

void platformDetach() {
	unhookGlfw();
	if (adapter)
		accesskit_macos_subclassing_adapter_free(adapter);
	adapter = NULL;
	view = nil;
}

void platformUpdateTree() {
	if (adapter)
		raise(accesskit_macos_subclassing_adapter_update_if_active(adapter, buildIncrementalTree, NULL));
}

bool platformScreenReaderRunning() {
	if (@available(macOS 10.13, *))
		return [[NSWorkspace sharedWorkspace] isVoiceOverEnabled];
	return false;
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
				[scroll setDocumentView:textView];
				[alert setAccessoryView:scroll];
			}
			else if (p.choices.empty()) {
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
			NSModalResponse r;
			{
				KeepFullScreen keep;
				r = [alert runModal];
			}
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
			[alert setInformativeText:@"Type to search, then choose a module from the list."];
			[alert addButtonWithTitle:@"Add"];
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
			NSModalResponse r;
			{
				KeepFullScreen keep;
				r = [alert runModal];
			}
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
		platformShowError("No modules match the search. Change the search text, or press Escape to cancel.");
	}
}

void platformShowError(const std::string& text) {
	@autoreleasepool {
		NSAlert* alert = RA_AUTORELEASE([[NSAlert alloc] init]);
		[alert setAlertStyle:NSAlertStyleWarning];
		[alert setMessageText:@"Rack Access"];
		[alert setInformativeText:ns(text)];
		[alert addButtonWithTitle:@"OK"];
		KeepFullScreen keep;
		[alert runModal];
	}
}

} // namespace rackaccess

#endif
