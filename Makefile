# Needs ps5-payload-sdk with the pacbrew libraries (SDL2, SDL2_ttf, SDL2_image, curl).
ifndef PS5_PAYLOAD_SDK
$(error Set PS5_PAYLOAD_SDK, e.g. /opt/ps5-payload-sdk)
endif
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

PKG    := $(PS5_PAYLOAD_SDK)/bin/prospero-pkg-config
CFLAGS := -std=c11 -Wall -Wextra -O2 -Isrc $(shell $(PKG) --cflags sdl2 SDL2_ttf SDL2_image libcurl)
LIBS   := $(shell $(PKG) --static --libs SDL2_ttf SDL2_image sdl2 libcurl) -lSceImeDialog -lSceUserService -lpthread
VERSION ?= 1.1.1
CFLAGS += -DAPP_VERSION=\"$(VERSION)\"
SRC    := src/main.c src/qrcodegen.c
OUT    := pkg/eboot.bin

$(OUT): $(SRC) src/json.h src/ime.h src/update.h src/theme.h src/qrlogin.h
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LIBS)

clean:
	rm -f $(OUT)

.PHONY: clean
