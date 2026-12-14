# PinLock-App.  source ~/ps4-homebrew/env.sh
#   make host      PC-Testversion (build_host/pinlock)
#   make pkg       PS4-Paket nach ../dist/ (baut vorher das Plugin)

PK        := ../../ps4kit
APP_NAME  := pinlock
APP_SRCS  := src/main.cpp src/games.cpp src/plugin_setup.cpp ../common/pinlock_config.c ../common/sha256.c
EXTRA_SRCS := $(PK)/third_party/sqlite3.c
APP_CFLAGS := -I../common -DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DEFAULT_MEMSTATUS=0 \
              -DSQLITE_OMIT_DEPRECATED -DSQLITE_DQS=0

TITLE       := PinLock
TITLE_ID    := PINL00001
CONTENT_ID  := IV0000-PINL00001_00-PINLOCKPS4000000
PKG_VERSION := 01.05
PKG_ASSETS  := $(PK)/assets/Inter-Regular.ttf $(PK)/assets/Inter-SemiBold.ttf $(PK)/assets/Inter-LICENSE.txt \
               ../dist/pinlock.prx

include $(PK)/ps4kit.mk

../dist/pinlock.prx:
	$(MAKE) -C ../plugin

pkg: ../dist/pinlock.prx
