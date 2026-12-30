CXX ?= g++
PREFIX ?= /usr/local
PKGS = vte-2.91-gtk4 gtk4 tomlplusplus json-glib-1.0 yaml-0.1 libcurl libgit2
CPPFLAGS += -Isrc $(shell pkg-config --cflags $(PKGS))
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++20 -Wall -Wextra -Wpedantic -MMD -MP
LDLIBS += $(shell pkg-config --libs $(PKGS))
OBJ := $(patsubst src/%.cpp,build/%.o,$(wildcard src/*.cpp))
TESTS := $(patsubst tests/%.cpp,build/test-%,$(wildcard tests/*.cpp))

all: build/temper
build/temper: $(OBJ)
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@
build/%.o: src/%.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@
build/test-%.o: tests/%.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@
# Link only the application modules each test uses. Recreate the archive
# after source additions/removals to avoid retaining stale members.
build/test-modules.a: $(filter-out build/main.o,$(OBJ)) src Makefile | build
	$(RM) $@
	$(AR) rcs $@ $(filter %.o,$^)
build/test-%: build/test-%.o build/test-modules.a
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@
build:
	mkdir -p $@
check: all $(TESTS)
	tests/cli.sh
	@set -e; for t in $(TESTS); do echo "Running $$t"; "$$t"; done
install: all
	install -Dm755 build/temper "$(DESTDIR)$(PREFIX)/bin/temper"
	install -Dm644 data/io.github.beamiter.Temper.desktop "$(DESTDIR)$(PREFIX)/share/applications/io.github.beamiter.Temper.desktop"
	install -Dm644 data/io.github.beamiter.Temper.svg "$(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/io.github.beamiter.Temper.svg"
	install -Dm644 data/io.github.beamiter.Temper.metainfo.xml "$(DESTDIR)$(PREFIX)/share/metainfo/io.github.beamiter.Temper.metainfo.xml"
	install -d "$(DESTDIR)$(PREFIX)/share/temper/workflows"
	install -m644 data/workflows/*.yaml "$(DESTDIR)$(PREFIX)/share/temper/workflows/"
clean:
	$(RM) -r build
-include $(wildcard build/*.d)
.SECONDARY:
.PHONY: all check install clean

check-gui: all
	xvfb-run -a tests/window.sh
.PHONY: check-gui

deb: all
	bash packaging/debian.sh
.PHONY: deb

# Optional two-host test. The daemon runs with a disposable profile.
build/test-live.o: tests/live/eva.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@
build/eva-live: build/test-live.o build/eva_link.o build/eva_channel.o build/eva_plans.o build/eva_plan_binding.o build/eva_inbox.o build/eva_plan_proofs.o build/eva_reports.o build/eva_dialogue.o build/eva_conversation.o build/eva_materials.o build/eva_materials_ui.o
	$(CXX) $(LDFLAGS) $(filter %.o,$^) $(LDLIBS) -o $@
check-eva-live: build/eva-live
	bash tests/live/eva.sh "$(JCOMPANIOND)"
check-eva-binding: build/eva-live
	python3 -B tests/live/eva_suggestion.py "$(JCOMPANIOND)"
.PHONY: check-eva-live check-eva-binding
