cmake_minimum_required(VERSION 3.10)
project(powerd_core LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(POWERD_CORE_SOURCES
  src/main.cpp
  src/config.cpp
  src/games_json.cpp
  src/logger.cpp
  src/sampler.cpp
  src/aux_controller.cpp
  src/scene_like_controller.cpp
  src/thread_util.cpp
  src/foreground_watcher.cpp
  src/foreground_cpuset.cpp
  src/baseline_init.cpp
  src/adaptive_band.cpp
  src/scene_limiter.cpp
  src/fas_fps.cpp
  src/planner.cpp
  src/game_state.cpp
  src/platform_adapters.cpp
  src/gpu_control.cpp
  src/daemon.cpp
  src/soc_profile.cpp
  src/takeover.cpp
  src/wakeup.cpp
  src/smart_mode.cpp
)

add_executable(powerd-core ${POWERD_CORE_SOURCES})
target_include_directories(powerd-core PRIVATE include)
target_compile_options(powerd-core PRIVATE -Wall -Wextra -Wpedantic)

# 单元测试（核心库复用）
add_library(powerd_core_lib STATIC
  src/soc_profile.cpp
  src/config.cpp
  src/games_json.cpp
  src/logger.cpp
  src/sampler.cpp
  src/aux_controller.cpp
  src/scene_like_controller.cpp
  src/thread_util.cpp
  src/foreground_watcher.cpp
  src/foreground_cpuset.cpp
  src/baseline_init.cpp
  src/adaptive_band.cpp
  src/scene_limiter.cpp
  src/fas_fps.cpp
  src/planner.cpp
  src/game_state.cpp
  src/platform_adapters.cpp
  src/gpu_control.cpp
  src/takeover.cpp
  src/wakeup.cpp
  src/smart_mode.cpp
)
target_include_directories(powerd_core_lib PUBLIC include)
target_compile_options(powerd_core_lib PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_core tests/test_core.cpp)
target_link_libraries(test_core PRIVATE powerd_core_lib)
target_compile_options(test_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_aux tests/test_aux.cpp)
target_link_libraries(test_aux PRIVATE powerd_core_lib)
target_compile_options(test_aux PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_game_state tests/test_game_state.cpp)
target_link_libraries(test_game_state PRIVATE powerd_core_lib)
target_compile_options(test_game_state PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_planner tests/test_planner.cpp)
target_link_libraries(test_planner PRIVATE powerd_core_lib)
target_compile_options(test_planner PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_fas_backend tests/test_fas_backend.cpp)
target_link_libraries(test_fas_backend PRIVATE powerd_core_lib)
target_compile_options(test_fas_backend PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_perf_sampler tests/test_perf_sampler.cpp)
target_link_libraries(test_perf_sampler PRIVATE powerd_core_lib)
target_compile_options(test_perf_sampler PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_scene tests/test_scene.cpp)
target_link_libraries(test_scene PRIVATE powerd_core_lib)
target_compile_options(test_scene PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_integration tests/test_integration.cpp)
target_link_libraries(test_integration PRIVATE powerd_core_lib)
target_compile_options(test_integration PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_platform_adapters tests/test_platform_adapters.cpp)
target_link_libraries(test_platform_adapters PRIVATE powerd_core_lib)
target_compile_options(test_platform_adapters PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_fas_games tests/test_fas_games.cpp)
target_link_libraries(test_fas_games PRIVATE powerd_core_lib)
target_compile_options(test_fas_games PRIVATE -Wall -Wextra -Wpedantic)

# 退出恢复顺序回归测试（假 sysfs：初始 max 非硬件 max）
add_executable(test_restore_snapshot tests/test_restore_snapshot.cpp)
target_link_libraries(test_restore_snapshot PRIVATE powerd_core_lib)
target_compile_options(test_restore_snapshot PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_profiles tests/test_profiles.cpp)
target_link_libraries(test_profiles PRIVATE powerd_core_lib)
target_compile_options(test_profiles PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_baseline_init tests/test_baseline_init.cpp)
target_link_libraries(test_baseline_init PRIVATE powerd_core_lib)
target_compile_options(test_baseline_init PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_foreground tests/test_foreground.cpp)
target_link_libraries(test_foreground PRIVATE powerd_core_lib)
target_compile_options(test_foreground PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_dyn_freq tests/test_dyn_freq.cpp)
target_link_libraries(test_dyn_freq PRIVATE powerd_core_lib)
target_compile_options(test_dyn_freq PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_fas_law tests/test_fas_law.cpp)
target_link_libraries(test_fas_law PRIVATE powerd_core_lib)
target_compile_options(test_fas_law PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_takeover tests/test_takeover.cpp)
target_link_libraries(test_takeover PRIVATE powerd_core_lib)
target_compile_options(test_takeover PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_switches tests/test_switches.cpp)
target_link_libraries(test_switches PRIVATE powerd_core_lib)
target_compile_options(test_switches PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_games_json tests/test_games_json.cpp)
target_link_libraries(test_games_json PRIVATE powerd_core_lib)
target_compile_options(test_games_json PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_games_union tests/test_games_union.cpp)
target_link_libraries(test_games_union PRIVATE powerd_core_lib)
target_compile_options(test_games_union PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_thermal_trend tests/test_thermal_trend.cpp)
target_link_libraries(test_thermal_trend PRIVATE powerd_core_lib)
target_compile_options(test_thermal_trend PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_wakeup tests/test_wakeup.cpp)
target_link_libraries(test_wakeup PRIVATE powerd_core_lib)
target_compile_options(test_wakeup PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_fixes tests/test_fixes.cpp)
target_link_libraries(test_fixes PRIVATE powerd_core_lib)
target_compile_options(test_fixes PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_gpu_units tests/test_gpu_units.cpp)
target_link_libraries(test_gpu_units PRIVATE powerd_core_lib)
target_compile_options(test_gpu_units PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_mod_path tests/test_mod_path.cpp)
target_link_libraries(test_mod_path PRIVATE powerd_core_lib)
target_compile_options(test_mod_path PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_smart_mode tests/test_smart_mode.cpp)
target_link_libraries(test_smart_mode PRIVATE powerd_core_lib)
target_compile_options(test_smart_mode PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_test(NAME core_tests COMMAND test_core)
add_test(NAME aux_tests COMMAND test_aux)
add_test(NAME game_state_tests COMMAND test_game_state)
add_test(NAME planner_tests COMMAND test_planner)
add_test(NAME fas_backend_tests COMMAND test_fas_backend)
add_test(NAME perf_sampler_tests COMMAND test_perf_sampler)
add_test(NAME scene_tests COMMAND test_scene)
add_test(NAME integration_tests COMMAND test_integration)
add_test(NAME platform_adapter_tests COMMAND test_platform_adapters)
add_test(NAME fas_games_tests COMMAND test_fas_games)
add_test(NAME restore_snapshot_tests COMMAND test_restore_snapshot)
add_test(NAME switch_tests COMMAND test_switches)
add_test(NAME gpu_units_tests COMMAND test_gpu_units)
add_test(NAME mod_path_tests COMMAND test_mod_path)
add_test(NAME fas_law_tests COMMAND test_fas_law)
add_test(NAME dyn_freq_tests COMMAND test_dyn_freq)
add_test(NAME foreground_tests COMMAND test_foreground)
add_test(NAME baseline_init_tests COMMAND test_baseline_init)
add_test(NAME profiles_tests COMMAND test_profiles)
add_test(NAME takeover_tests COMMAND test_takeover)
add_test(NAME games_json_tests COMMAND test_games_json)
add_test(NAME games_union_tests COMMAND test_games_union)
add_test(NAME thermal_trend_tests COMMAND test_thermal_trend)
add_test(NAME wakeup_tests COMMAND test_wakeup)
add_test(NAME fix_regressions COMMAND test_fixes)
add_test(NAME smart_mode_tests COMMAND test_smart_mode)

# 端到端：假 sysfs 驱动真实二进制（退出恢复 / 崩溃恢复）
add_test(NAME e2e_restore COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e.sh)
set_tests_properties(e2e_restore PROPERTIES
  ENVIRONMENT "POWERD_BIN=$<TARGET_FILE:powerd-core>")
add_test(NAME fas_e2e COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fas_e2e.sh)
set_tests_properties(fas_e2e PROPERTIES
  ENVIRONMENT "POWERD_BIN=$<TARGET_FILE:powerd-core>")
add_test(NAME aux_min_e2e COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_dyn_e2e.sh)
set_tests_properties(aux_min_e2e PROPERTIES
  ENVIRONMENT "POWERD_BIN=$<TARGET_FILE:powerd-core>")
add_test(NAME crash_recovery COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/crash_recovery.sh)
set_tests_properties(crash_recovery PROPERTIES
  ENVIRONMENT "POWERD_BIN=$<TARGET_FILE:powerd-core>")
add_test(NAME takeover_reload_e2e COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_takeover_reload.sh)
set_tests_properties(takeover_reload_e2e PROPERTIES
  ENVIRONMENT "POWERD_BIN=$<TARGET_FILE:powerd-core>")

install(TARGETS powerd-core RUNTIME DESTINATION bin)
install(FILES powerd.conf DESTINATION etc)
