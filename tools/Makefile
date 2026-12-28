# make -C tools test     everything below, one summary line at the end
# make -C tools bench    throughput with and without scan.S
# make -C tools fuzz SECONDS=300 CASES=20000 SEED=7

ROOT     := ..
OUT      := $(ROOT)/build/tools
CC       := clang
CFLAGS   := -std=c11 -Wall -Wextra -Wno-deprecated-declarations -I$(ROOT)/surface -I$(ROOT)/kernel -I.
SAN      := -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
CORE     := $(addprefix $(ROOT)/surface/,vt.c vt_width.c scan.S input.c)
DEPS     := $(CORE) $(ROOT)/surface/vt.h $(ROOT)/surface/input.h $(ROOT)/kernel/chisel.h common.c common.h Makefile
PROGRAMS := $(addprefix $(OUT)/,vtdump vtfuzz vtfuzz-asan unit unit-noasm scantest vtbench vtbench-noasm)
RECORDED := $(sort $(wildcard $(ROOT)/tests/vt/recordings/*.bin) $(wildcard $(ROOT)/tests/vt/regress/*.bin))
SEED     ?= 1
SECONDS  ?= 20
CASES    ?= 3000

all: $(PROGRAMS)

$(OUT)/%: %.c $(DEPS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -O2 $< common.c $(CORE) -o $@
$(OUT)/%-noasm: %.c $(DEPS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -O2 -DVT_NO_ASM $< common.c $(CORE) -o $@
$(OUT)/vtfuzz-asan: vtfuzz.c $(DEPS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SAN) $< common.c $(CORE) -o $@
$(OUT)/unit: $(ROOT)/tests/vt/unit.c $(DEPS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(SAN) $< common.c $(CORE) -o $@
$(OUT)/unit-noasm: $(ROOT)/tests/vt/unit.c $(DEPS)
	$(CC) $(CFLAGS) $(SAN) -DVT_NO_ASM $< common.c $(CORE) -o $@
$(OUT)/scantest: $(ROOT)/tests/vt/scantest.c $(DEPS)
	$(CC) $(CFLAGS) -O2 $< $(CORE) -o $@

test: all
	@SEED=$(SEED) SECONDS_TO_RUN=$(SECONDS) CASES=$(CASES) ./runtests $(OUT) $(RECORDED)

fuzz: all
	$(OUT)/vtfuzz-asan robust $(SECONDS) $(SEED) $(RECORDED)
	./difftest --fuzz $(CASES) --seed $(SEED)

bench: all
	$(OUT)/vtbench asm
	$(OUT)/vtbench-noasm c

clean:
	rm -f $(PROGRAMS)

.PHONY: all test fuzz bench clean
