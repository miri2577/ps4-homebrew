# HiFlix - HiDrive-Player.  source ~/ps4-homebrew/env.sh
#   make host      PC-Testversion (build_host/hiflix, nutzt das System-FFmpeg)
#   make pkg       PS4-Paket nach ../dist/
# TMDB-Schlüssel: Datei tmdb.key (nicht im Repo), ~/StreamX/secrets.json oder TMDB_KEY=...

PK        := ../ps4kit
APP_NAME  := hiflix
APP_SRCS  := src/main.cpp src/library.cpp src/titles.cpp src/net.cpp src/images.cpp src/stream.cpp src/player.cpp src/hwdec.cpp
TMDB_KEY  ?= $(shell cat tmdb.key 2>/dev/null || python3 -c 'import json;print(json.load(open("$(HOME)/StreamX/secrets.json")).get("TMDB_API_KEY",""))' 2>/dev/null)
APP_CFLAGS := -DHIFLIX_TMDB_KEY='"$(TMDB_KEY)"'

FFMPEG_PS4 := $(PS4DEPS)/ffmpeg-ps4
HOST_EXTRA_LIBS  := $(shell pkg-config --libs libavformat libavcodec libswscale libswresample libavutil)
HOST_EXTRA_CFLAGS := $(shell pkg-config --cflags libavformat)
PS4_EXTRA_CFLAGS := -isystem $(FFMPEG_PS4)/include
PS4_EXTRA_LDFLAGS := -L$(FFMPEG_PS4)/lib
PS4_EXTRA_LIBS := -lavformat -lavcodec -lswscale -lswresample -lavutil

TITLE       := HiFlix
TITLE_ID    := HFLX00001
CONTENT_ID  := IV0000-HFLX00001_00-HIFLIXPS40000000
PKG_VERSION := 01.12
PKG_ASSETS  := $(PK)/assets/Inter-Regular.ttf $(PK)/assets/Inter-SemiBold.ttf $(PK)/assets/Inter-Bold.ttf \
               $(PK)/assets/Inter-LICENSE.txt

include $(PK)/ps4kit.mk
