CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra
PKG_CFG := $(shell pkg-config --cflags --libs libcurl libcjson 2>/dev/null)

TARGET  := cBot
SRC     := cbot.c

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRC)
ifeq ($(strip $(PKG_CFG)),)
	$(error pkg-config could not find libcurl and libcjson. Install dev packages and pkg-config.)
endif
	$(CC) $(CFLAGS) $(SRC) -o $(TARGET) $(PKG_CFG)

clean:
	rm -f $(TARGET)