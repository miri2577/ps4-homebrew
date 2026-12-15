# PinLock-Plugin (GoldHEN). Vorher: source ~/ps4-homebrew/env.sh
# Ergebnis: ../dist/pinlock.prx

TOOLCHAIN := $(OO_PS4_TOOLCHAIN)
GH_SDK    := $(GOLDHEN_SDK)
OUT       := ../dist
INT       := build
NAME      := pinlock

SRCS := $(wildcard source/*.c) $(wildcard ../common/*.c)
OBJS := $(patsubst %.c,$(INT)/%.o,$(notdir $(SRCS)))
vpath %.c source ../common

LIBS    := -lSceLibcInternal -lGoldHEN_Hook -lkernel -lSceSysmodule
CFLAGS  := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -O2 -Wall -fcolor-diagnostics \
           -D__FINAL__=1 -D__USE_PRINTF__ -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include \
           -I$(GH_SDK)/include -Isource -I../common -I../../ps4kit/third_party -DPL_FONT=\"$(abspath ../../ps4kit/assets/Inter-SemiBold.ttf)\" -Wno-unused-function -mstackrealign
LDFLAGS := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x -e _init --eh-frame-hdr \
           -L$(TOOLCHAIN)/lib -L$(GH_SDK) $(LIBS)

all: $(OUT)/$(NAME).prx

$(GH_SDK)/libGoldHEN_Hook.a:
	$(MAKE) -C $(GH_SDK) PRINTF=1

$(OUT)/$(NAME).prx: $(GH_SDK)/libGoldHEN_Hook.a $(OBJS)
	@mkdir -p $(OUT)
	ld.lld $(GH_SDK)/build/crtprx.o $(OBJS) -o $(INT)/$(NAME).elf $(LDFLAGS)
	$(TOOLCHAIN)/bin/linux/create-fself -in=$(INT)/$(NAME).elf -out=$(INT)/$(NAME).oelf --lib=$@ --paid 0x3800000000000011

$(INT)/%.o: %.c
	@mkdir -p $(INT)
	clang $(CFLAGS) -c -o $@ $<

clean:
	rm -rf $(INT) $(OUT)/$(NAME).prx

.PHONY: all clean
