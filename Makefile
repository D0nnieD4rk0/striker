GOOSE ?= goose
PYTHON ?= python3
STRIP ?= strip
TMPROOT ?= $(or $(TMPDIR),/tmp)
export GOOSE TMPROOT DESTDIR
ifneq ($(origin PREFIX),undefined)
  export PREFIX
endif
BUILD := build
PROFILE := dev
ifeq ($(PROFILE),release)
  NATIVE_PROFILE := -g0 -DSTRIKER_RELEASE
  LINK_PROFILE := -Wl,-s
  GOOSE_PROFILE := -O2
else
  GOOSE_PROFILE := --debug
endif
scratch = mkdir -p -- "$$TMPROOT"; root=$$(cd -- "$$TMPROOT" && pwd -P); s=$$(mktemp -d "$$root/striker-$(1).XXXXXXXX"); trap 'rm -rf -- "$$s"' EXIT
PKGS := egl glesv2 freetype2 fontconfig vterm wayland-client xkbcommon libsystemd glib-2.0
PROTOCOLS := $(shell pkg-config --variable=pkgdatadir wayland-protocols)

.PHONY: all release install uninstall test test-flow test-gpu test-wayland test-close test-clipboard test-paste test-parking test-sync test-title test-decorations test-decorations-client test-config test-config-scroll test-notifications test-history demo clean
.DELETE_ON_ERROR:
BASH_CFLAGS := $(shell pkg-config --cflags bash 2>/dev/null)
BASH_HISTORY := $(if $(BASH_CFLAGS),$(BUILD)/history-bash.rc $(BUILD)/striker-history-bash.so)
all: $(BUILD)/striker

release:
	$(MAKE) BUILD=$(BUILD)/release PROFILE=release all

install: release
	@sh ./install.sh --source "$(BUILD)/release" $(if $(BASH_HISTORY),with-bash,without-bash)

uninstall:
	@sh ./install.sh --uninstall

$(BUILD):
	mkdir -p $@

$(BUILD)/xdg-shell.xml: $(PROTOCOLS)/stable/xdg-shell/xdg-shell.xml | $(BUILD)
	cp $< $@

$(BUILD)/linux-dmabuf.xml: $(PROTOCOLS)/stable/linux-dmabuf/linux-dmabuf-v1.xml | $(BUILD)
	cp $< $@

$(BUILD)/xdg-decoration.xml: $(PROTOCOLS)/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml | $(BUILD)
	cp $< $@

$(BUILD)/%-client.h: $(BUILD)/%.xml
	wayland-scanner client-header $< $@

$(BUILD)/%-server.h: $(BUILD)/%.xml
	wayland-scanner server-header $< $@

$(BUILD)/%-protocol.c: $(BUILD)/%.xml
	wayland-scanner private-code $< $@

PROTO := $(addprefix $(BUILD)/,xdg-shell-protocol.c linux-dmabuf-protocol.c)
HEADERS := $(addprefix $(BUILD)/,xdg-shell-client.h linux-dmabuf-client.h)

$(BUILD)/config.o: src/config.cc src/native.h Makefile | $(BUILD)
	$(CXX) $(CXXFLAGS) $(NATIVE_PROFILE) -O2 -Wall -Wextra -Werror -std=c++17 -fPIC $$(pkg-config --cflags tomlplusplus) -c $< -o $@

$(BUILD)/libstriker_native.so: src/pty.c src/notify.c src/gpu.c src/view.c src/parking.c src/history-link.c src/history-link.h src/native.h $(HEADERS) $(PROTO) $(BUILD)/config.o Makefile
	$(CC) $(CFLAGS) $(NATIVE_PROFILE) -O2 -Wall -Wextra -Werror -std=c11 -fPIC -shared -Wl,-z,defs $(LINK_PROFILE) -I$(BUILD) $(shell pkg-config --cflags $(PKGS)) src/pty.c src/notify.c src/gpu.c src/view.c src/parking.c src/history-link.c $(PROTO) $(BUILD)/config.o -o $@ $(shell pkg-config --libs $(PKGS)) $$(pkg-config --libs tomlplusplus) -lstdc++ -lutil -ldl

$(BUILD)/striker-history-fish: src/history-fish.c src/history-link.c src/history-link.h Makefile | $(BUILD)
	$(CC) $(CFLAGS) $(NATIVE_PROFILE) -O2 -Wall -Wextra -Werror -std=c11 $(LINK_PROFILE) src/history-fish.c src/history-link.c -o $@

$(BUILD)/history.fish: src/history.fish | $(BUILD)
	cp $< $@

$(BUILD)/history-bash.rc: src/bash/history-bash.rc | $(BUILD)
	cp $< $@

$(BUILD)/striker-history-bash.so: src/bash/history-bash.c src/history-link.c src/history-link.h Makefile | $(BUILD)
	$(CC) $(CFLAGS) $(NATIVE_PROFILE) -O2 -Wall -Wextra -Werror -std=c11 -fPIC -shared $(LINK_PROFILE) $(BASH_CFLAGS) -iquote src $< src/history-link.c -o $@

$(BUILD)/striker: src/$(PROFILE).goose src/striker.goose src/jobs.goose src/history.goose $(BUILD)/libstriker_native.so Makefile | $(BUILD)/history.fish $(BUILD)/striker-history-fish $(BASH_HISTORY)
	@set -eu; $(call scratch,build); \
	goose=$$(command -v -- "$$GOOSE") || { printf 'Goose executable not found: %s\n' "$$GOOSE" >&2; exit 1; }; \
	goose=$$(realpath -e -- "$$goose"); \
	HOME="$$s" TMPDIR="$$s" GOOSE_HOME="$$s/goose" XDG_RUNTIME_DIR="$$s" XDG_CONFIG_HOME="$$s/config" \
	XDG_CACHE_HOME="$$s/cache" XDG_DATA_HOME="$$s/data" XDG_STATE_HOME="$$s/state" "$$goose" build $< --offline $(GOOSE_PROFILE) -o $@
ifeq ($(PROFILE),release)
	$(STRIP) --strip-all $@
endif

$(BUILD)/test-pointer: tests/test-pointer.c src/view.c src/native.h $(HEADERS) $(PROTO)
	$(CC) $(CFLAGS) -O2 -Wall -Wextra -Werror -std=c11 -Isrc -I$(BUILD) $(shell pkg-config --cflags wayland-client xkbcommon vterm) $< $(PROTO) -o $@ $(shell pkg-config --libs wayland-client xkbcommon) -ldl

test: $(BUILD)/test-pointer test-notifications test-flow

# Tests never inherit a live display/socket, nor use a personal cache.
test test-flow test-gpu: $(BUILD)/striker
	@set -eu; ulimit -c 0; $(call scratch,test); \
	unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET DBUS_SESSION_BUS_ADDRESS STRIKER_FONT STRIKER_TEST_FONTLESS XCOMPOSEFILE FONTCONFIG_FILE FONTCONFIG_PATH FONTCONFIG_SYSROOT ENV BASH_ENV; \
	export HOME="$$s" TMPDIR="$$s" XDG_RUNTIME_DIR="$$s" XDG_CONFIG_HOME="$$s/config" XDG_CACHE_HOME="$$s/cache" \
	XDG_DATA_HOME="$$s/data" XDG_STATE_HOME="$$s/state" MESA_SHADER_CACHE_DISABLE=true; \
	timeout 10s $(BUILD)/striker --$@; \
	if [ "$@" = test ]; then \
	    timeout 10s $(BUILD)/test-pointer && timeout 10s $(BUILD)/striker --test-scroll && \
	    timeout 10s $(BUILD)/striker --test-cursor && timeout 10s $(BUILD)/striker --test-mouse && \
	    timeout 10s $(BUILD)/striker --test-search && timeout 10s $(BUILD)/striker --test-zoom && \
	    timeout 10s $(BUILD)/striker --test-history-layout && timeout 10s $(BUILD)/striker --test-jobs-layout && \
	    env -u LANG -u LC_ALL -u LC_CTYPE timeout 10s $(BUILD)/striker --test-shell-utf8; \
	elif [ "$@" = test-gpu ]; then \
	    printf '%s\n' '<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd"><fontconfig><dir>'"$$s"'/no-fonts</dir><cachedir>'"$$s"'/font-cache</cachedir></fontconfig>' > "$$s/no-fonts.conf"; \
	    FONTCONFIG_FILE="$$s/no-fonts.conf" STRIKER_FONT="$$s/unavailable.ttf" STRIKER_TEST_FONTLESS=1 timeout 10s $(BUILD)/striker --test-gpu; \
	fi

$(BUILD)/test-close: tests/test-close.c tests/test-parking.inc tests/test-history.inc tests/test-sync.inc src/native.h $(PROTO) $(addprefix $(BUILD)/,xdg-shell-server.h linux-dmabuf-server.h xdg-decoration-server.h xdg-decoration-protocol.c)
	$(CC) $(CFLAGS) -O2 -Wall -Wextra -Werror -std=c11 -Isrc -I$(BUILD) $$(pkg-config --cflags wayland-server xkbcommon egl glesv2) $< $(PROTO) $(BUILD)/xdg-decoration-protocol.c -o $@ $$(pkg-config --libs wayland-server xkbcommon egl glesv2) -ldl

test-close test-clipboard test-paste: $(BUILD)/striker $(BUILD)/test-close
	@set -eu; ulimit -c 0; $(call scratch,close); \
	unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET DBUS_SESSION_BUS_ADDRESS DBUS_SYSTEM_BUS_ADDRESS STRIKER_FONT XCOMPOSEFILE FONTCONFIG_FILE FONTCONFIG_PATH FONTCONFIG_SYSROOT ENV BASH_ENV XKB_CONFIG_ROOT XKB_CONFIG_EXTRA_PATH XDG_CONFIG_DIRS XDG_DATA_DIRS; \
	export HOME="$$s" TMPDIR="$$s" XDG_RUNTIME_DIR="$$s" XDG_CONFIG_HOME="$$s/config" XDG_CACHE_HOME="$$s/cache" \
	XDG_DATA_HOME="$$s/data" XDG_STATE_HOME="$$s/state" MESA_SHADER_CACHE_DISABLE=true; \
	timeout 20s "$(abspath $(BUILD)/test-close)" "$(abspath $(BUILD)/striker)" "$$s" $(if $(filter test-clipboard test-paste,$@),$(patsubst test-%,%,$@))

$(BUILD)/test-park-gui: tests/test-park-gui.c $(BUILD)/xdg-shell-client.h $(BUILD)/xdg-shell-protocol.c
	$(CC) $(CFLAGS) -O2 -Wall -Wextra -Werror -std=c11 -I$(BUILD) $$(pkg-config --cflags wayland-client) $< $(BUILD)/xdg-shell-protocol.c -o $@ $$(pkg-config --libs wayland-client)

test-parking: $(BUILD)/striker $(BUILD)/test-close $(BUILD)/test-park-gui
	@set -eu; ulimit -c 0; $(call scratch,park); \
	mkdir -p "$$s/home" "$$s/config" "$$s/cache" "$$s/data" "$$s/state"; \
	env -i PATH=/usr/bin:/bin HOME="$$s/home" TMPDIR="$$s" XDG_RUNTIME_DIR="$$s" XDG_CONFIG_HOME="$$s/config" \
	XDG_CACHE_HOME="$$s/cache" XDG_DATA_HOME="$$s/data" XDG_STATE_HOME="$$s/state" \
	DBUS_SESSION_BUS_ADDRESS="unix:path=$$s/no-session-bus" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$$s/no-system-bus" \
	LC_ALL=C.UTF-8 MESA_SHADER_CACHE_DISABLE=true timeout 45s "$(abspath $(BUILD)/test-close)" "$(abspath $(BUILD)/striker)" "$$s" parking "$(abspath $(BUILD)/test-park-gui)"

test-sync test-title: $(BUILD)/striker $(BUILD)/test-close
	@set -eu; ulimit -c 0; $(call scratch,$@); \
	mkdir -p "$$s/home"; \
	env -i PATH=/usr/bin:/bin HOME="$$s/home" TMPDIR="$$s" XDG_RUNTIME_DIR="$$s" XDG_CONFIG_HOME="$$s/config" \
	XDG_CACHE_HOME="$$s/cache" XDG_DATA_HOME="$$s/data" XDG_STATE_HOME="$$s/state" \
	DBUS_SESSION_BUS_ADDRESS="unix:path=$$s/no-session-bus" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$$s/no-system-bus" \
	LC_ALL=C.UTF-8 MESA_SHADER_CACHE_DISABLE=true timeout 15s "$(abspath $(BUILD)/test-close)" "$(abspath $(BUILD)/striker)" "$$s" $(patsubst test-%,%,$@)

DECOR_TEST_PLUGIN_DIR ?= $(shell pkg-config --variable=libdir libdecor-0)/libdecor/plugins-1
test-decorations: $(BUILD)/striker $(BUILD)/test-close $(BUILD)/test-park-gui
	@set -eu; ulimit -c 0; $(call scratch,auto-test); \
	mkdir -p "$$s/home" "$$s/empty-plugins"; \
	env -i PATH=/usr/bin:/bin HOME="$$s/home" TMPDIR="$$s" XDG_RUNTIME_DIR="$$s" XDG_CONFIG_HOME="$$s/config" \
	XDG_CACHE_HOME="$$s/cache" XDG_DATA_HOME="$$s/data" XDG_STATE_HOME="$$s/state" \
	DBUS_SESSION_BUS_ADDRESS="unix:path=$$s/no-session-bus" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$$s/no-system-bus" \
	LIBDECOR_PLUGIN_DIR="$$s/empty-plugins" LC_ALL=C.UTF-8 MESA_SHADER_CACHE_DISABLE=true \
	timeout 45s "$(abspath $(BUILD)/test-close)" "$(abspath $(BUILD)/striker)" "$$s" decorations "$(abspath $(BUILD)/test-park-gui)"

test-decorations-client: $(BUILD)/striker
	@set -eu; $(call scratch,csd-test); \
	if [ ! -f "$(DECOR_TEST_PLUGIN_DIR)/libdecor-cairo.so" ]; then printf '%s\n' 'Decorations: skipped (Cairo plugin unavailable)'; exit 0; fi; \
	mkdir -p "$$s/plugins"; ln -s "$(DECOR_TEST_PLUGIN_DIR)/libdecor-cairo.so" "$$s/plugins/"; \
	printf '%s\n' '[window]' 'decorations = "auto"' > "$$s/auto.toml"; \
	LIBDECOR_PLUGIN_DIR="$$s/plugins" WAYLAND_DEBUG=client sh tests/test-wayland.sh "$(abspath $(BUILD)/striker)" "$$s" 'STRIKER_CSD_OK' \
	  "$(abspath $(BUILD)/striker)" --config-file "$$s/auto.toml" -e /bin/sh -c 'sleep .25; printf "\\033]2;STRIKER_CSD_OK\\007"; sleep .25'; \
	if grep -q 'zxdg_toplevel_decoration_v1.*configure(2)' "$$s/wayland.log"; then \
	  printf '%s\n' 'Decorations: compositor selected server-side; client drawing not exercised'; \
	else grep -qm1 'wl_subcompositor.*get_subsurface' "$$s/wayland.log"; \
	  printf '%s\n' 'Decorations: Cairo created client-side subsurfaces on private Mutter'; fi

test-wayland: $(BUILD)/striker test-close test-clipboard test-paste test-parking test-sync test-title
	@set -eu; $(call scratch,wayland); \
	sh tests/test-wayland.sh "$(abspath $(BUILD)/striker)" "$$s"

test-config-scroll: $(BUILD)/striker
	@set -eu; $(call scratch,config-scroll); \
	sh "$(abspath tests/test-config.sh)" --scroll-only "$(abspath $(BUILD)/striker)" "$$s" "$(abspath examples/striker.toml)"

test-config: $(BUILD)/striker test-config-scroll
	@set -eu; $(call scratch,config); \
	sh "$(abspath tests/test-config.sh)" "$(abspath $(BUILD)/striker)" "$$s" "$(abspath examples/striker.toml)" "$(abspath tests/test-wayland.sh)"

test-notifications: $(BUILD)/striker
	@set -eu; ulimit -c 0; $(call scratch,notifications); \
	mkdir -p "$$s/home" "$$s/config" "$$s/cache" "$$s/data" "$$s/state"; \
	env -i PATH="$$PATH" HOME="$$s/home" TMPDIR="$$s" XDG_RUNTIME_DIR="$$s" XDG_CONFIG_HOME="$$s/config" \
	XDG_CACHE_HOME="$$s/cache" XDG_DATA_HOME="$$s/data" XDG_STATE_HOME="$$s/state" \
	DBUS_SESSION_BUS_ADDRESS="unix:path=$$s/no-session-bus" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$$s/no-system-bus" \
	LC_ALL=C.UTF-8 timeout 15s $(PYTHON) "$(abspath tests/test-notifications.py)" "$(abspath $(BUILD)/striker)" "$$s"

test-history: $(BUILD)/striker $(BUILD)/test-close $(BUILD)/history-bash.rc $(BUILD)/striker-history-bash.so
	@set -eu; ulimit -c 0; $(call scratch,history); \
	mkdir -p "$$s/home" "$$s/config/fish" "$$s/cache" "$$s/data" "$$s/state"; \
	printf '%s\n' 'PS1="bash> "' 'PROMPT_COMMAND="unset PROMPT_COMMAND; : >bash-prompt"' > "$$s/home/.bashrc"; \
	printf '%s\n' 'function fish_prompt; if not test -e fish-prompt; builtin printf "" >fish-prompt; end; printf "fish> "; end' 'function fish_greeting; end' > "$$s/config/fish/config.fish"; \
	ln -s "$(abspath $(BUILD)/striker)" "$$s/striker-link"; \
	env -i PATH=/usr/bin:/bin HOME="$$s/home" TMPDIR="$$s" XDG_RUNTIME_DIR="$$s" XDG_CONFIG_HOME="$$s/config" \
	XDG_CACHE_HOME="$$s/cache" XDG_DATA_HOME="$$s/data" XDG_STATE_HOME="$$s/state" \
	DBUS_SESSION_BUS_ADDRESS="unix:path=$$s/no-session-bus" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$$s/no-system-bus" \
	XDG_CONFIG_DIRS="$$s/config" XDG_DATA_DIRS="$$s/data" LC_ALL=C.UTF-8 MESA_SHADER_CACHE_DISABLE=true timeout 50s "$(abspath $(BUILD)/test-close)" "$$s/striker-link" "$$s" history

demo: $(BUILD)/striker
	MESA_SHADER_CACHE_DISABLE=true $(BUILD)/striker --demo

clean:
	rm -rf -- $(BUILD)
