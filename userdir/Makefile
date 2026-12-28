# Builds this Chisel's surface. `./bin/chisel reload` runs it; you rarely need to.
SRC  := $(wildcard surface/*.c surface/*.S)
HDR  := $(wildcard surface/*.h) chisel.h
LIBS := -framework CoreText -framework CoreGraphics -framework CoreFoundation

build/surface.dylib: $(SRC) $(HDR) Makefile
	@mkdir -p build
	clang -O2 -g -Wall -fvisibility=hidden -arch arm64 -mmacosx-version-min=14.0 \
	  -dynamiclib -I. -Isurface -o $@ $(SRC) $(LIBS)

# `make test` runs every tests/*.sh, and every tests/*.c as its own program,
# linked with the surface and tests/lib (exit 0 = pass).
PROGRAMS := $(patsubst tests/%.c,build/test-%,$(wildcard tests/*.c))
build/test-%: tests/%.c $(SRC) $(HDR) $(wildcard tests/lib/*)
	@mkdir -p build
	clang -O1 -g -Wall -fsanitize=address,undefined -Wno-unused-function -I. -Isurface -Itests/lib -o $@ $< $(wildcard tests/lib/*.c) $(SRC) $(LIBS)

test: build/surface.dylib $(PROGRAMS)
	@fail=0; for t in $(wildcard tests/*.sh) $(PROGRAMS); do \
	  if case $$t in *.sh) sh $$t;; *) ./$$t;; esac; \
	  then echo "PASS $$t"; else echo "FAIL $$t"; fail=1; fi; done; exit $$fail

.PHONY: test
