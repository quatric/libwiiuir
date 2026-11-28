ifeq ($(filter test irdb irdb-flipper,$(MAKECMDGOALS)),)
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitPro")
endif

export DEVKITPPC ?= $(DEVKITPRO)/devkitPPC
export WUT_ROOT  ?= $(DEVKITPRO)/wut

include $(WUT_ROOT)/share/wut_rules

# devkitPPC's own archiver: no LTO here, and a gcc-ar elsewhere on the PATH
# may not find its plugin
AR      := $(DEVKITPPC)/bin/powerpc-eabi-ar
endif

CFLAGS  := -O2 -Wall -Wextra -ffunction-sections -fdata-sections $(MACHDEP) \
           -D__WIIU__ -D__WUT__ -Iinclude -I$(WUT_ROOT)/include -I$(DEVKITPRO)/portlibs/wiiu/include -I$(DEVKITPRO)/portlibs/ppc/include

SRCS    := $(wildcard source/*.c)
OBJS    := $(patsubst source/%.c,build/%.o,$(SRCS))
LIB     := lib/libwiiuir.a

all: $(LIB)

$(LIB): $(OBJS)
	@mkdir -p lib
	@rm -f $@
	$(AR) rcs $@ $(OBJS)

build/%.o: source/%.c source/ir_platform.h include/ir_wiiu.h
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

install: $(LIB)
	@mkdir -p $(DESTDIR)$(DEVKITPRO)/portlibs/wiiu/lib $(DESTDIR)$(DEVKITPRO)/portlibs/wiiu/include
	cp $(LIB) $(DESTDIR)$(DEVKITPRO)/portlibs/wiiu/lib/
	cp include/ir_wiiu.h $(DESTDIR)$(DEVKITPRO)/portlibs/wiiu/include/

clean:
	rm -rf build lib build-test

# host test of the encoders, the .ir reader and the SIR bytes (no devkitPro needed)
test:
	@mkdir -p build-test
	cc -Wall -Wextra -fsanitize=address,undefined -Iinclude -Isource tests/ir_test.c \
	   source/ir_encode.c source/ir_file.c source/ir_db.c -lz -o build-test/ir_test
	cc -Wall -Wextra -fsanitize=address,undefined -Iinclude -Isource tests/sir_test.c \
	   source/ir_sir.c -o build-test/sir_test
	mkdir -p build && build-test/ir_test
	build-test/sir_test

# irdb.dat from a checkout of the Logitech Harmony IR archive
# (https://github.com/pickysysadmin/logitech-harmony-ir-archive):
#   make irdb HARMONY=path/to/logitech-harmony-ir-archive
HARMONY ?= logitech-harmony-ir-archive
irdb:
	python3 tools/irdb_harmony.py "$(HARMONY)" irdb.dat

# the older one, from a Flipper-IRDB checkout: make irdb-flipper IRDB=path/to/Flipper-IRDB
IRDB ?= Flipper-IRDB
irdb-flipper:
	@mkdir -p build-test
	cc -O2 -Wall -Wextra -Iinclude -Isource tools/irdb_dat.c source/ir_encode.c source/ir_file.c -lz -o build-test/irdb_dat
	build-test/irdb_dat "$(IRDB)" irdb.dat

.PHONY: all install clean test irdb irdb-flipper
