# make            build dist/Chisel.app
# make install    build it and copy it to /Applications (or PREFIX=...)
# make uninstall  remove it again; ~/.chisel stays
# make doctor     check the requirements
# make check      the contracts;  make test: everything without a window
# make dist       a clean build, zipped for a release: dist/Chisel-<version>.zip
# More in AGENTS.md.
# Debug info with paths relative to here: a binary does not say where it was built.
DEBUG   := -g -ffile-compilation-dir=.
CFLAGS  := -O2 $(DEBUG) -Wall -Wextra -arch arm64 -mmacosx-version-min=14.0
FRAMEWORKS := -framework Cocoa -framework Metal -framework QuartzCore -framework ImageIO
SURFACE_LIBS := -framework CoreText -framework CoreGraphics -framework CoreFoundation
SURFACE_FLAGS := -O2 $(DEBUG) -Wall -fvisibility=hidden -arch arm64 -mmacosx-version-min=14.0 -dynamiclib

APP    := dist/Chisel.app/Contents
CHISEL := $(APP)/MacOS/chisel
KSRC   := $(wildcard kernel/*.c kernel/*.m)
KOBJ   := $(patsubst kernel/%,build/kernel/%.o,$(KSRC))
VERSION := $(shell sed -n 's/^\#define CHISEL_VERSION "\([^"]*\)".*/\1/p' kernel/kernel.h)
KERNEL_LINES := $(shell cat kernel/*.[chm] | wc -l | tr -d ' ')

# The stock surface is surface/, or the test stub until surface/surface.c exists.
ifneq ($(wildcard surface/surface.c),)
STOCK_SRC := $(wildcard surface/*.c surface/*.S)
STOCK_DEP := $(wildcard surface/*)
STOCK     := build/surface.dylib
else
STOCK_SRC := tests/stub_surface.c
STOCK_DEP := $(STOCK_SRC)
STOCK     := build/stub.dylib
endif

all: build/app.stamp

doctor:
	@sh tools/doctor.sh
# The same check, once per checkout, before the first compile.
build/doctor.ok: tools/doctor.sh
	@mkdir -p $(@D)
	@sh tools/doctor.sh
	@touch $@
$(KOBJ) build/surface.dylib build/stub.dylib build/crash.dylib: | build/doctor.ok

install: all
	@PREFIX="$(PREFIX)" sh tools/install.sh install
uninstall:
	@PREFIX="$(PREFIX)" sh tools/install.sh uninstall

build/kernel/%.c.o: kernel/%.c kernel/kernel.h kernel/chisel.h Makefile
	@mkdir -p $(@D)
	clang $(CFLAGS) -DKERNEL_LINES=$(KERNEL_LINES) -c $< -o $@
# check.c reports the size of the whole kernel.
build/kernel/check.c.o: $(KSRC)
build/kernel/%.m.o: kernel/%.m kernel/kernel.h kernel/chisel.h Makefile
	@mkdir -p $(@D)
	clang $(CFLAGS) -fobjc-arc -c $< -o $@

build/surface.dylib: $(STOCK_DEP) kernel/chisel.h Makefile
	@mkdir -p $(@D)
	clang $(SURFACE_FLAGS) -Ikernel -Isurface -o $@ $(wildcard surface/*.c surface/*.S) $(SURFACE_LIBS)
build/stub.dylib: tests/stub_surface.c kernel/chisel.h Makefile
	@mkdir -p $(@D)
	clang $(SURFACE_FLAGS) -Ikernel -o $@ $< $(SURFACE_LIBS)
build/crash.dylib: tests/stub_surface.c kernel/chisel.h Makefile
	@mkdir -p $(@D)
	clang $(SURFACE_FLAGS) -w -DSTUB_CRASH -Ikernel -o $@ $< $(SURFACE_LIBS)

# Assembled from scratch each time, so nothing stale ships.
USERDIR := $(shell find userdir -type f) tests/vt/unit.c tools/common.c tools/common.h
build/app.stamp: $(KOBJ) $(STOCK) kernel/Info.plist kernel/AppIcon.icns $(USERDIR)
	rm -rf dist/Chisel.app
	mkdir -p $(APP)/MacOS $(APP)/Resources/surface
	clang $(CFLAGS) -Wl,-oso_prefix,. -o $(CHISEL) $(KOBJ) $(FRAMEWORKS)
	cp kernel/Info.plist $(APP)/Info.plist
	cp kernel/chisel.h kernel/AppIcon.icns $(APP)/Resources/
	strip -S -o $(APP)/Resources/surface.dylib $(STOCK)
	cp -R userdir $(APP)/Resources/userdir
	cp tests/vt/unit.c $(APP)/Resources/userdir/tests/vt.c
	cp tools/common.c tools/common.h $(APP)/Resources/userdir/tests/lib/
	mkdir $(APP)/Resources/userdir/tests/data
	for r in unicode vim git-diff hand-box; do cp tests/vt/recordings/$$r.80x24.bin $(APP)/Resources/userdir/tests/data/$$r.bin; done
ifneq ($(wildcard surface/surface.c),)
	cp -R surface/. $(APP)/Resources/surface/
else
	cp tests/stub_surface.c $(APP)/Resources/surface/surface.c
endif
	codesign -s - --force dist/Chisel.app
	@touch $@

check: all
	CHISEL_HOME="$(CURDIR)" $(CHISEL) check $(STOCK)

build/test_kernel: tests/kernel/test_kernel.c $(filter-out build/kernel/main.c.o,$(KOBJ))
	clang $(CFLAGS) -Ikernel -o $@ $^ $(FRAMEWORKS)

# The tests a user's Chisel ships with, run in a fresh copy of the user's directory.
test-userdir: all
	rm -rf build/userdir && mkdir -p build/userdir/bin
	cp -R $(APP)/Resources/userdir/. $(APP)/Resources/surface $(APP)/Resources/chisel.h build/userdir/
	ln -s "$(CURDIR)/$(CHISEL)" build/userdir/bin/chisel
	$(MAKE) -C build/userdir test

test: all test-userdir build/test_kernel build/stub.dylib build/crash.dylib
	$(CHISEL) check build/stub.dylib
	$(CHISEL) check $(STOCK)
	CHISEL_RESOURCES="$(CURDIR)/$(APP)/Resources" ./build/test_kernel
	sh tests/kernel/update.sh
	@if [ -f tools/Makefile ]; then $(MAKE) -C tools test; fi

test-update: all build/test_kernel build/stub.dylib
	sh tests/kernel/update.sh

# Opens a real window (in the background) and drives it. Needs a login session.
test-gui: all build/crash.dylib
	sh tests/kernel/gui.sh

lines:
	@cat $$(find kernel surface -name '*.[chmS]') | wc -l | awk '{print $$1 " lines (limit 15000)"}'
	@echo "$(KERNEL_LINES) of them in kernel/"

# For a release: everything that ships is compiled again. Signed ad hoc, so not notarized.
dist:
	rm -rf build/kernel build/surface.dylib build/app.stamp dist/Chisel*.zip
	$(MAKE) all
	codesign --verify --strict dist/Chisel.app
	cd dist && ditto -c -k --norsrc --keepParent Chisel.app Chisel-$(VERSION).zip
	@echo "dist/Chisel-$(VERSION).zip"

clean:
	rm -rf build dist

.PHONY: all dist doctor install uninstall check test test-userdir test-update test-gui lines clean
