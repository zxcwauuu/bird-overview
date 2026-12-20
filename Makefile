CXX ?= g++

EXTRA_FLAGS =
LUA_PKG ?= $(shell pkg-config --exists 'lua5.4 >= 5.4' && echo lua5.4 || echo lua)
VERSION_HEADER = .build/PluginVersion.hpp
VERSION_SCRIPT = scripts/generate-plugin-version.sh

ifeq ($(CXX),g++)
    EXTRA_FLAGS += -fno-gnu-unique
endif

.PHONY: all clean FORCE

all: $(VERSION_HEADER)
	$(CXX) -shared -fPIC $(EXTRA_FLAGS) -I.build main.cpp Config.cpp DropIndicator.cpp FloorManager.cpp HookManager.cpp HyprlandCompat.cpp NativeDrag.cpp OverviewDrag.cpp OverviewGesture.cpp OverviewInput.cpp OverviewManager.cpp OverviewNavigation.cpp OverviewPassElement.cpp OverviewRender.cpp OverviewRenderer.cpp Window.cpp WorkspaceLabels.cpp scrollOverview.cpp -o scrolloverview.so -g `pkg-config --cflags pixman-1 libdrm hyprland pangocairo librsvg-2.0 libinput libudev wayland-server xkbcommon '$(LUA_PKG) >= 5.4'` `pkg-config --libs pangocairo librsvg-2.0` -std=c++2b -Wno-narrowing

$(VERSION_HEADER): FORCE $(VERSION_SCRIPT)
	sh $(VERSION_SCRIPT) $@ .

FORCE:

clean:
	rm -f ./scrolloverview.so $(VERSION_HEADER)
