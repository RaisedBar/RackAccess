RACK_DIR ?= deps/sdk/Rack-SDK

# AccessKit's C bindings (github.com/AccessKit/accesskit-c). By default the
# build downloads AccessKit's ready-built release, checks its SHA-256 and
# unpacks it into dep/. Set AK to use another copy, such as a build from
# source: make AK=path/to/accesskit-c
AK_VERSION := 0.23.2
AK_SHA256 := c7fa84f8f34fca909f662375737a54f98b17cf9eae51fffd94ab3d9f662e3681
AK_ZIP := accesskit-c-$(AK_VERSION).zip
AK ?= dep/accesskit-c-$(AK_VERSION)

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

SOURCES += src/plugin.cpp src/Access.cpp
DISTRIBUTABLES += res LICENSE.txt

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
endif

ifdef ARCH_MAC
	SOURCES += src/platform_mac.mm src/platform_glfw.cpp
	ifeq ($(ARCH_CPU), arm64)
		AK_LIB := $(AK)/lib/macos/arm64/static/libaccesskit.a
	else
		AK_LIB := $(AK)/lib/macos/x86_64/static/libaccesskit.a
	endif
	LDFLAGS += -framework AppKit -framework Foundation -framework CoreFoundation -lobjc
endif

# The library goes first, so the system libraries above can satisfy it
LDFLAGS := $(AK_LIB) $(LDFLAGS)
DEPS += $(AK_LIB)

$(AK_LIB):
	mkdir -p dep
	cd dep && $(WGET) "https://github.com/AccessKit/accesskit-c/releases/download/$(AK_VERSION)/$(AK_ZIP)"
	cd dep && $(SHA256) $(AK_ZIP) $(AK_SHA256)
	cd dep && $(UNZIP) $(AK_ZIP)
	@test -f $@ || (echo "AccessKit's library was not found at $@ after unpacking. If you set AK, check it points to an AccessKit C bindings folder." && false)

include $(RACK_DIR)/plugin.mk

# Fetch AccessKit before compiling, since the sources include its header
$(OBJECTS): $(DEPS)
