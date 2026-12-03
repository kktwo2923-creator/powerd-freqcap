# KTU —— 自适配动态限频的极简核心
CC     ?= gcc
CFLAGS := -O2 -static -Wall -Wextra -Wno-unused-parameter

TARGET := powerd
SRC    := src/ktuned_powerd.c src/walt_cap.c src/device_info.c

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -f $(TARGET)

.PHONY: all clean
