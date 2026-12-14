# Gemeinsame Build-Regeln für Apps auf ps4kit.
#
# In der App-Makefile vorher setzen:
#   PK        Pfad zu ps4kit
#   APP_SRCS  eigene .cpp/.c-Dateien
#   APP_NAME  kurzer Name (Dateien)
# und dann:  include $(PK)/ps4kit.mk
#
#   make host   -> build_host/$(APP_NAME)   (PC-Testversion)
#   make ps4    -> build/eboot.bin          (für das Paket)

PK_SRCS      := $(PK)/src/gfx.cpp $(PK)/src/gfx_soft.cpp $(PK)/src/font.cpp $(PK)/src/image.cpp $(PK)/src/json.cpp \
                $(PK)/src/http_common.cpp $(PK)/src/theme.cpp $(PK)/src/jobs.cpp $(PK)/src/osk.cpp $(PK)/src/pinpad.cpp
PK_HOST_SRCS := $(PK)/host/platform_host.cpp $(PK)/host/http_host.cpp $(PK)/host/system_host.cpp
PK_PS4_SRCS  := $(PK)/ps4/platform_ps4.cpp $(PK)/ps4/http_ps4.cpp $(PK)/ps4/system_ps4.cpp

ALL_SRCS     := $(APP_SRCS) $(PK_SRCS) $(EXTRA_SRCS)

# --- PC ---------------------------------------------------------------------------
# Objektdateien flach benennen: ../../ps4kit/src/gfx.cpp -> ps4kit_src_gfx.cpp.o
pk_obj       = $(subst /,_,$(subst ../,,$(1))).o
HOST_DIR     := build_host
HOST_CFLAGS  := -O2 -g -Wall -Wno-unused-function -I$(PK)/src $(APP_CFLAGS) $(HOST_EXTRA_CFLAGS)
HOST_LIBS    := -lSDL2 -lGLESv2 -ldl -lpthread $(HOST_EXTRA_LIBS)
HOST_OBJS    := $(foreach s,$(ALL_SRCS) $(PK_HOST_SRCS),$(HOST_DIR)/$(call pk_obj,$(s)))

host: $(HOST_DIR)/$(APP_NAME)

$(HOST_DIR)/$(APP_NAME): $(HOST_OBJS)
	clang++ -o $@ $^ $(HOST_LIBS)

define pk_host_rule
$(HOST_DIR)/$(call pk_obj,$(1)): $(1)
	@mkdir -p $(HOST_DIR)
	$(if $(filter %.c,$(1)),clang $(HOST_CFLAGS),clang++ -std=c++17 $(HOST_CFLAGS)) -c -o $$@ $$<
endef
$(foreach s,$(ALL_SRCS) $(PK_HOST_SRCS),$(eval $(call pk_host_rule,$(s))))

# --- PS4 ----------------------------------------------------------------------------
TC           := $(OO_PS4_TOOLCHAIN)
PS4_DIR      ?= build
PS4_TARGET   := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -march=btver2
PS4_CFLAGS   := $(PS4_TARGET) -O2 -Wall -Wno-unused-function -DPK_PS4 -DPK_APP_VERSION=\"$(PKG_VERSION)\" -isysroot $(TC) -isystem $(TC)/include \
                -I$(PK)/src $(APP_CFLAGS) $(PS4_EXTRA_CFLAGS)
PS4_CXXFLAGS := $(PS4_CFLAGS) -std=gnu++17 -isystem $(TC)/include/c++/v1
PS4_LIBS     := $(PS4_EXTRA_LIBS) -lc -lm -lc++ -lkernel -lclang_rt.builtins-x86_64 -lSceSysmodule \
                -lSceSystemService -lSceUserService -lScePad -lSceNet -lSceSsl -lSceHttp -lSceImeDialog \
                -lSceCommonDialog -lScePigletv2VSH -lScePrecompiledShaders -lSceAudioOut -lSceVideoOut
PS4_LDFLAGS  := -m elf_x86_64 -pie --script $(TC)/link.x --eh-frame-hdr --wrap=pthread_create \
                -L$(TC)/lib $(PS4_EXTRA_LDFLAGS) $(PS4_LIBS) $(TC)/lib/crt1.o
# Rechte für Piglet (wie im OpenOrbis-Piglet-Beispiel)
PK_RIGHTS    ?= piglet
AUTHINFO     := 000000000000000000000000001C004000FF000000000080000000000000000000000000000000000000008000400040000000000000008000000000000000080040FFFF000000F000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000

PS4_OBJS     := $(foreach s,$(ALL_SRCS) $(PK_PS4_SRCS),$(PS4_DIR)/$(call pk_obj,$(s)))

ps4: $(PS4_DIR)/eboot.bin

$(PS4_DIR)/$(APP_NAME).elf: $(PS4_OBJS)
	ld.lld $(PS4_OBJS) -o $@ $(PS4_LDFLAGS)

$(PS4_DIR)/eboot.bin: $(PS4_DIR)/$(APP_NAME).elf
ifeq ($(PK_RIGHTS),piglet)
	$(TC)/bin/linux/create-fself -in=$< -out=$(PS4_DIR)/$(APP_NAME).oelf --eboot $@ --paid 0x3800000000000035 \
		--authinfo $(AUTHINFO)
else
	$(TC)/bin/linux/create-fself -in=$< -out=$(PS4_DIR)/$(APP_NAME).oelf --eboot $@ --paid 0x3800000000000011
endif

define pk_ps4_rule
$(PS4_DIR)/$(call pk_obj,$(1)): $(1)
	@mkdir -p $(PS4_DIR)
	$(if $(filter %.c,$(1)),clang $(PS4_CFLAGS),clang++ $(PS4_CXXFLAGS)) -c -o $$@ $$<
endef
$(foreach s,$(ALL_SRCS) $(PK_PS4_SRCS),$(eval $(call pk_ps4_rule,$(s))))

# --- Paket ----------------------------------------------------------------------------
# Vorher setzen: TITLE, TITLE_ID (9 Zeichen), CONTENT_ID, PKG_VERSION (MM.mm), PKG_ASSETS
STAGE        := $(PS4_DIR)/pkg
PKGTOOL      := $(abspath $(PK))/tools/pkgtool.sh
DIST         ?= ../dist

pkg: $(PS4_DIR)/eboot.bin
	rm -rf $(STAGE) && mkdir -p $(STAGE)/sce_sys/about $(STAGE)/sce_module $(STAGE)/assets
	cp $(PS4_DIR)/eboot.bin $(STAGE)/
	cp $(TC)/src/modules/libc.prx $(TC)/src/modules/libSceFios2.prx $(STAGE)/sce_module/
	cp $(TC)/src/modules/right.sprx $(STAGE)/sce_sys/about/
	cp sce_sys/icon0.png $(STAGE)/sce_sys/
	[ ! -f sce_sys/pic0.png ] || cp sce_sys/pic0.png $(STAGE)/sce_sys/
	[ ! -f sce_sys/pic1.png ] || cp sce_sys/pic1.png $(STAGE)/sce_sys/
	cp -r $(PKG_ASSETS) $(STAGE)/assets/
	cd $(STAGE) && \
	  $(PKGTOOL) sfo_new sce_sys/param.sfo && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo APP_TYPE --type Integer --maxsize 4 --value 1 && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo APP_VER --type Utf8 --maxsize 8 --value '$(PKG_VERSION)' && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo ATTRIBUTE --type Integer --maxsize 18 --value 0 && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo CATEGORY --type Utf8 --maxsize 4 --value 'gde' && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo FORMAT --type Utf8 --maxsize 4 --value 'obs' && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo CONTENT_ID --type Utf8 --maxsize 48 --value '$(CONTENT_ID)' && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0 && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo SYSTEM_VER --type Integer --maxsize 4 --value 1020 && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo TITLE --type Utf8 --maxsize 128 --value '$(TITLE)' && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo TITLE_ID --type Utf8 --maxsize 12 --value '$(TITLE_ID)' && \
	  $(PKGTOOL) sfo_setentry sce_sys/param.sfo VERSION --type Utf8 --maxsize 8 --value '$(PKG_VERSION)'
	cd $(STAGE) && $(TC)/bin/linux/create-gp4 -out pkg.gp4 --content-id=$(CONTENT_ID) \
	  --files "$$(find . -type f ! -name pkg.gp4 | sed 's|^\./||' | tr '\n' ' ')"
	cd $(STAGE) && $(PKGTOOL) pkg_build pkg.gp4 .
	mkdir -p $(DIST) && rm -f $(DIST)/$(TITLE)-*.pkg $(DIST)/$(CONTENT_ID).pkg && \
	  mv $(STAGE)/$(CONTENT_ID).pkg $(DIST)/$(TITLE)-$(PKG_VERSION).pkg
	@echo "Paket: $(DIST)/$(TITLE)-$(PKG_VERSION).pkg"

clean:
	rm -rf $(HOST_DIR) $(PS4_DIR)

.PHONY: host ps4 pkg clean
