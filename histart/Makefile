# HiStart - eigener Starter (Raster/Coverflow).  source ~/ps4-homebrew/env.sh
#   make host      PC-Testversion (build_host/histart)
#   make pkg       PS4-Paket nach ../dist/

PK        := ../ps4kit
APP_NAME  := histart
APP_SRCS  := src/main.cpp ../pinlock/app/src/games.cpp ../pinlock/common/pinlock_config.c ../pinlock/common/sha256.c
EXTRA_SRCS := $(PK)/third_party/sqlite3.c
APP_CFLAGS := -I../pinlock/common -DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DEFAULT_MEMSTATUS=0 \
              -DSQLITE_OMIT_DEPRECATED -DSQLITE_DQS=0

TITLE       := HiStart
TITLE_ID    := HSTR00001
CONTENT_ID  := IV0000-HSTR00001_00-HISTARTPS4000000
PKG_VERSION := 01.01
PKG_ASSETS  := $(PK)/assets/Inter-Regular.ttf $(PK)/assets/Inter-SemiBold.ttf $(PK)/assets/Inter-Bold.ttf \
               $(PK)/assets/Inter-LICENSE.txt

include $(PK)/ps4kit.mk
