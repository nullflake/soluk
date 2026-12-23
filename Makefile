PKGS = wayland-client wayland-cursor pangocairo gio-unix-2.0 xkbcommon librsvg-2.0
XML := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
CPPFLAGS += -Isrc -Ibuild $(shell pkg-config --cflags $(PKGS))
CXXFLAGS += -std=c++23 -O2 -Wall -Wextra -Wno-missing-field-initializers -MMD -MP -pthread
LDLIBS += $(shell pkg-config --libs $(PKGS)) -ldl -pthread
COMMON = build/providers.o build/identity.o build/preferences.o build/theme.o build/traffic.o build/system.o build/model.o build/monitor.o build/gpu.o build/view.o build/paint.o
PROTOCOLS = decoration shell scale viewport cursor tablet foreign activation optional
PROTO = $(PROTOCOLS:%=build/%.o)
.PHONY: all test clean
all: build/soluk

build/soluk: $(COMMON) $(PROTO) build/main.o
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@

build:
	mkdir -p $@
build/%.o: src/%.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@
build/main.o: $(PROTOCOLS:%=build/%.h)
define protocol
build/$(1).h: $(if $(filter optional,$(1)),$(2),$(XML)/$(2)) | build
	wayland-scanner client-header $$< $$@
build/$(1).o: $(if $(filter optional,$(1)),$(2),$(XML)/$(2)) | build
	wayland-scanner private-code $$< build/$(1).c
	$$(CC) $$(CPPFLAGS) -c build/$(1).c -o $$@
endef
$(eval $(call protocol,shell,stable/xdg-shell/xdg-shell.xml))
$(eval $(call protocol,decoration,unstable/xdg-decoration/xdg-decoration-unstable-v1.xml))
$(eval $(call protocol,scale,staging/fractional-scale/fractional-scale-v1.xml))
$(eval $(call protocol,viewport,stable/viewporter/viewporter.xml))

$(eval $(call protocol,tablet,stable/tablet/tablet-v2.xml))
$(eval $(call protocol,cursor,staging/cursor-shape/cursor-shape-v1.xml))
$(eval $(call protocol,foreign,staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml))
$(eval $(call protocol,activation,staging/xdg-activation/xdg-activation-v1.xml))
$(eval $(call protocol,optional,src/optional.xml))

build/tests.o: tests/tests.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@
build/tests: build/tests.o $(COMMON)
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@
test: build/tests
	./build/tests
clean:
	rm -rf build
-include build/*.d

.PHONY: test-window
test-window: build/soluk
	python3 tests/window.py

PREFIX ?= /usr/local
.PHONY: install
install: build/soluk
	install -Dm755 $< "$(DESTDIR)$(PREFIX)/bin/soluk"
	install -Dm644 soluk.desktop "$(DESTDIR)$(PREFIX)/share/applications/soluk.desktop"
	install -Dm644 soluk.svg "$(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/soluk.svg"
	install -Dm644 LICENSE "$(DESTDIR)$(PREFIX)/share/licenses/soluk/LICENSE"
