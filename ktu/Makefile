# KTU —— 自适配动态限频的极简核心
CC     ?= gcc
CFLAGS := -O2 -static -Wall -Wextra -Wno-unused-parameter

TARGET := powerd
TOOL   := ktufps
SRC    := src/ktuned_powerd.c src/walt_cap.c src/device_info.c

all: $(TARGET) $(TOOL)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $(SRC)

$(TOOL): tools/ktufps.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f $(TARGET) $(TOOL)

.PHONY: all clean
