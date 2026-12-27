RACK_DIR ?= deps/sdk/Rack-SDK

# AccessKit's C bindings (github.com/AccessKit/accesskit-c). By default the
# build downloads AccessKit's ready-built release, checks its SHA-256 and
# unpacks it into dep/. Set AK to use another copy, such as a build from
# source: make AK=path/to/accesskit-c
AK_VERSION := 0.23.2
AK_SHA256 := c7fa84f8f34fca909f662375737a54f98b17cf9eae51fffd94ab3d9f662e3681
AK_ZIP := accesskit-c-$(AK_VERSION).zip
AK ?= dep/accesskit-c-$(AK_VERSION)

# On macOS, AccessKit's Mac adapter (accesskit_macos 0.27.2) crashes Rack
# when VoiceOver asks where an item is while Rack's view has no window. So
# for Mac builds that use AccessKit's release, the build downloads that
# crate, checks its SHA-256, fixes it with patches/accesskit_macos-no-window.patch
# and builds AccessKit's library from the release's own sources with Rust's
# cargo. Remove this once an AccessKit release has the fix.
AK_MACOS_VERSION := 0.27.2
AK_MACOS_SHA256 := 123828ceeec755b05255e3976cb0852993202de98a0626c97dd8d34246991f84
AK_MACOS_CRATE := accesskit_macos-$(AK_MACOS_VERSION).crate
AK_MACOS_DIR := dep/accesskit_macos-$(AK_MACOS_VERSION)
AK_MACOS_PATCH := patches/accesskit_macos-no-window.patch
AK_BUILD_DIR := dep/accesskit-build

FLAGS += -I$(AK)/include

# The commit the plugin is built from, logged at start-up so a problem
# report's log.txt says which build it came from
RACKACCESS_COMMIT := $(shell git rev-parse --short HEAD 2>/dev/null)
ifneq ($(RACKACCESS_COMMIT),)
	FLAGS += -DRACKACCESS_COMMIT='"$(RACKACCESS_COMMIT)"'
endif
# A log file of Rack Access's own (rack-access-log.txt in Rack's user
# folder), for test builds while Mac logging is investigated. Off by
# default, as in releases; for a test build: make RACKACCESS_FILELOG=1
RACKACCESS_FILELOG ?= 0
ifeq ($(RACKACCESS_FILELOG), 1)
	FLAGS += -DRACKACCESS_FILELOG
endif

SOURCES += src/plugin.cpp src/Access.cpp src/lights.cpp
DISTRIBUTABLES += res LICENSE.txt README.md

include $(RACK_DIR)/arch.mk

ifdef ARCH_WIN
	SOURCES += src/platform_win.cpp
	AK_LIB := $(AK)/lib/windows/x86_64/mingw/static/libaccesskit.a
	LDFLAGS += -lcomctl32 -lole32 -loleaut32 -luiautomationcore -lws2_32 -luserenv -lntdll -lbcrypt -lpropsys
endif

ifdef ARCH_LIN
	SOURCES += src/platform_linux.cpp src/platform_glfw.cpp
	ifneq ($(ARCH_CPU), x64)
		$(error AccessKit's release has no Linux library for $(ARCH_CPU). Build AccessKit's C bindings from source and set AK to that folder)
	endif
	AK_LIB := $(AK)/lib/linux/x86_64/static/libaccesskit.a
	LDFLAGS += -lpthread -ldl -lm -lrt
	# AccessKit's AT-SPI thread never ends, so the library must stay in
	# memory when Rack unloads its plugins to restart itself
	LDFLAGS += -Wl,-z,nodelete
endif

ifdef ARCH_MAC
	SOURCES += src/platform_mac.mm src/platform_glfw.cpp
	ifeq ($(ARCH_CPU), arm64)
		AK_LIB := $(AK)/lib/macos/arm64/static/libaccesskit.a
		AK_RUST_TARGET := aarch64-apple-darwin
	else
		AK_LIB := $(AK)/lib/macos/x86_64/static/libaccesskit.a
		AK_RUST_TARGET := x86_64-apple-darwin
	endif
	# Build the fixed library, unless AK was set to another copy
	ifeq ($(origin AK), file)
		AK_RELEASE_LIB := $(AK_LIB)
		AK_LIB := $(AK_BUILD_DIR)/$(AK_RUST_TARGET)/release/libaccesskit.a
	endif
	LDFLAGS += -framework AppKit -framework Foundation -framework CoreFoundation -lobjc
endif

# The library goes first, so the system libraries above can satisfy it
LDFLAGS := $(AK_LIB) $(LDFLAGS)
DEPS += $(AK_LIB)

AK_RELEASE_LIB ?= $(AK_LIB)

$(AK_RELEASE_LIB):
	mkdir -p dep
	cd dep && $(WGET) "https://github.com/AccessKit/accesskit-c/releases/download/$(AK_VERSION)/$(AK_ZIP)"
	cd dep && $(SHA256) $(AK_ZIP) $(AK_SHA256)
	cd dep && $(UNZIP) $(AK_ZIP)
	@test -f $@ || (echo "AccessKit's library was not found at $@ after unpacking. If you set AK, check it points to an AccessKit C bindings folder." && false)

ifneq ($(AK_RELEASE_LIB), $(AK_LIB))
$(AK_LIB): $(AK_RELEASE_LIB) $(AK_MACOS_PATCH)
	@command -v cargo >/dev/null || (echo "Rust's cargo was not found. Mac builds of Rack Access build a fixed copy of AccessKit's library with Rust: install Rust from rustup.rs, then run make again." && false)
	cd dep && $(WGET) "https://static.crates.io/crates/accesskit_macos/$(AK_MACOS_CRATE)"
	cd dep && $(SHA256) $(AK_MACOS_CRATE) $(AK_MACOS_SHA256)
	rm -rf $(AK_MACOS_DIR)
	cd dep && tar xzf $(AK_MACOS_CRATE)
	patch -d $(AK_MACOS_DIR) -p1 < $(AK_MACOS_PATCH)
	cargo rustc --release --lib --crate-type staticlib --manifest-path $(AK)/Cargo.toml --target $(AK_RUST_TARGET) --target-dir $(AK_BUILD_DIR) --config 'patch.crates-io.accesskit_macos.path="$(abspath $(AK_MACOS_DIR))"'
endif

include $(RACK_DIR)/plugin.mk

# Fetch AccessKit before compiling, since the sources include its header
$(OBJECTS): $(DEPS)
