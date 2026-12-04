# KTU —— 自适配动态限频的极简核心
CC     ?= gcc
CFLAGS := -O2 -static -Wall -Wextra -Wno-unused-parameter

TARGET := powerd
TOOL   := ktufps
SRC    := src/ktuned_powerd.c src/walt_cap.c src/device_info.c
FPS_SRC := tools/ktufps.c tools/fps_proc.c tools/fps_symbols.c tools/fps_trace.c tools/fps_bpf.c tools/fps_sample.c

all: $(TARGET) $(TOOL)

$(TARGET): $(SRC) src/walt_cap.h src/device_info.h src/version.h
	$(CC) $(CFLAGS) -o $@ $(SRC)

$(TOOL): $(FPS_SRC) tools/fps_probe.h tools/fps_sample.h src/version.h
	$(CC) $(CFLAGS) -Isrc -o $@ $(FPS_SRC)

test: $(TOOL)
	@set -eu; d=$$(mktemp -d); trap 'rm -r "$$d"' EXIT; \
	$(CC) $(CFLAGS) -Werror -o "$$d/test_ktufps" tests/test_ktufps.c tools/fps_proc.c tools/fps_symbols.c tools/fps_sample.c; \
	"$$d/test_ktufps"
	CC="$(CC)" python3 tests/test_powerd.py $(TEST_ARCHIVE)

package: all
	python3 package.py "$(BASE)" "$(OUT)"

clean:
	rm -f $(TARGET) $(TOOL)

.PHONY: all test package clean
