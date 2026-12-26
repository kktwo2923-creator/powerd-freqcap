# KTU —— 自适配动态限频的极简核心
CC     ?= gcc
STRIP  ?= strip
CFLAGS := -O2 -static -Wall -Wextra -Wno-unused-parameter

TARGET := powerd
TOOL   := ktufps
CORE_SUPPORT_SRC := src/walt_cap.c src/gpu_cap.c src/device_info.c src/app_policy.c src/smart_policy.c src/smart_sample.c src/game_presence.c src/energy_plan.c src/power_observe.c
SRC    := src/ktuned_powerd.c $(CORE_SUPPORT_SRC)
FPS_SRC := tools/ktufps.c tools/fps_proc.c tools/fps_symbols.c tools/fps_trace.c tools/fps_bpf.c tools/fps_sample.c

all: $(TARGET) $(TOOL)

$(TARGET): $(SRC) src/walt_cap.h src/gpu_cap.h src/device_info.h src/app_policy.h src/smart_policy.h src/smart_sample.h src/game_presence.h src/energy_plan.h src/power_observe.h src/version.h
	$(CC) $(CFLAGS) -o $@ $(SRC)

$(TOOL): $(FPS_SRC) tools/fps_probe.h tools/fps_sample.h src/version.h
	$(CC) $(CFLAGS) -Isrc -o $@ $(FPS_SRC)

test: $(TOOL)
	@set -eu; d=$$(mktemp -d); trap 'rm -r "$$d"' EXIT; \
	$(CC) $(CFLAGS) -Werror -o "$$d/test_ktufps" tests/test_ktufps.c tools/fps_proc.c tools/fps_symbols.c tools/fps_sample.c; \
	"$$d/test_ktufps"; \
	$(CC) $(CFLAGS) -Werror -DKTU_GPU_SYSFS_ROOT='"'"$$d"'/sys"' \
		-Wl,--wrap=write,--wrap=open -o "$$d/test_gpu_cap" tests/test_gpu_cap.c src/gpu_cap.c; \
	"$$d/test_gpu_cap"; \
	$(CC) $(CFLAGS) -Werror -o "$$d/test_smart_policy" tests/test_smart_policy.c src/smart_policy.c; \
	"$$d/test_smart_policy"; \
	mkdir "$$d/proc"; \
	$(CC) $(CFLAGS) -Werror -o "$$d/test_game_presence" tests/test_game_presence.c src/game_presence.c; \
	"$$d/test_game_presence" "$$d/proc"; \
	$(CC) $(CFLAGS) -Werror -DKTU_SMART_PROC_STAT='"'"$$d"'/stat"' -DKTU_SMART_SYSFS_ROOT='"'"$$d"'/sys"' -o "$$d/test_smart_sample" tests/test_smart_sample.c src/smart_sample.c src/smart_policy.c; \
	"$$d/test_smart_sample"; \
	$(CC) $(CFLAGS) -Werror -o "$$d/test_smart_runtime" tests/test_smart_runtime.c $(filter-out src/ktuned_powerd.c src/smart_sample.c,$(SRC)); \
	"$$d/test_smart_runtime"; \
	$(CC) $(CFLAGS) -Werror -o "$$d/test_app_caps" tests/test_app_caps.c $(filter-out src/smart_sample.c,$(CORE_SUPPORT_SRC)); \
	"$$d/test_app_caps"; \
	$(CC) $(CFLAGS) -Werror -o "$$d/test_no_interactive" tests/test_no_interactive_multiplier.c $(CORE_SUPPORT_SRC); \
	"$$d/test_no_interactive"; \
	$(CC) $(CFLAGS) -Werror -o "$$d/test_foreground" tests/test_foreground.c $(CORE_SUPPORT_SRC); \
	"$$d/test_foreground"; \
	$(CC) $(CFLAGS) -Werror -Wl,--wrap=clock_gettime -o "$$d/test_log_guard" tests/test_log_guard.c $(CORE_SUPPORT_SRC); \
	"$$d/test_log_guard"; \
	$(CC) $(CFLAGS) -Werror -Wl,--wrap=clock_gettime,--wrap=rename,--wrap=open -o "$$d/test_node_guard" tests/test_node_guard.c $(CORE_SUPPORT_SRC); \
	"$$d/test_node_guard" 300
	python3 tests/test_soc_profile.py
	python3 tests/test_app_profiles.py
	CC="$(CC)" python3 tests/test_energy.py
	CC="$(CC)" python3 tests/test_em_compat.py
	CC="$(CC)" python3 tests/test_power_observe.py
	CC="$(CC)" python3 tests/test_compat_runtime.py
	CC="$(CC)" python3 tests/test_energy_auto.py
	CC="$(CC)" python3 tests/test_auto_guards.py
	CC="$(CC)" python3 tests/test_powerd.py $(if $(TEST_ARCHIVE),"$(TEST_ARCHIVE)")
	python3 tests/test_retire_sleep.py $(if $(TEST_ARCHIVE),"$(TEST_ARCHIVE)")
	$(if $(TEST_ARCHIVE),python3 tests/test_apps_inventory.py "$(TEST_ARCHIVE)")
	$(if $(TEST_ARCHIVE),python3 tests/test_native_status.py "$(TEST_ARCHIVE)")

D8 ?= d8
ANDROID_JAR ?= $(ANDROID_HOME)/platforms/android-36/android.jar
installer/classes.dex: installer/InstallOta.java
	@set -eu; d=$$(mktemp -d); trap 'rm -rf "$$d"' EXIT; \
	javac --release 8 -encoding UTF-8 -d "$$d" "$<"; \
	$(D8) --release --min-api 30 --lib "$(ANDROID_JAR)" --output "$$d" "$$d"/top/ktwo/installer/*.class; \
	cp "$$d/classes.dex" "$@"

package: $(TARGET) $(if $(strip $(FPS_OUT)),$(TOOL)) $(if $(strip $(APP_APK)),installer/classes.dex)
	python3 package.py "$(BASE)" "$(OUT)" --strip "$(STRIP)" $(if $(strip $(FPS_OUT)),--fps-out "$(FPS_OUT)") $(if $(strip $(APP_APK)),--app-apk "$(APP_APK)" --install-dex installer/classes.dex,--no-app-apk)

clean:
	rm -f $(TARGET) $(TOOL) installer/classes.dex

.PHONY: all test package clean
