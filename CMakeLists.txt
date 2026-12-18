cmake_minimum_required(VERSION 3.24)

project(
  wattguard
  VERSION 0.1.0
  DESCRIPTION "Adaptive Linux laptop resource, thermal, and build governor"
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(WATTGUARD_ENABLE_SANITIZERS "Enable ASan and UBSan in Debug builds" ON)
option(WATTGUARD_BUILD_TESTS "Build unit tests" ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)

# Target-scoped compiler warnings (applied privately to our targets)
add_library(wattguard_warnings INTERFACE)
target_compile_options(
  wattguard_warnings
  INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
    -Wnon-virtual-dtor
    -Woverloaded-virtual
)

if(WATTGUARD_ENABLE_SANITIZERS AND CMAKE_BUILD_TYPE STREQUAL "Debug")
  target_compile_options(wattguard_warnings INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(wattguard_warnings INTERFACE -fsanitize=address,undefined)
endif()

# Core library (reused by both the CLI binary and unit tests)
add_library(wattguard_core STATIC
  src/cgroup_actuator.cpp
  src/cli.cpp
  src/config.cpp
  src/event_loop.cpp
  src/ipc.cpp
  src/kmod_client.cpp
  src/policy.cpp
  src/power.cpp
  src/power_profile_actuator.cpp
  src/psi.cpp
  src/thermal.cpp
  src/version.cpp
)
target_include_directories(wattguard_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(wattguard_core
  PRIVATE wattguard_warnings
  PUBLIC PkgConfig::SYSTEMD
)

# Main executables
add_executable(wattguard
  src/main.cpp
)
target_link_libraries(wattguard PRIVATE wattguard_core wattguard_warnings)

add_executable(wattguardd
  src/daemon_main.cpp
)
target_link_libraries(wattguardd PRIVATE wattguard_core wattguard_warnings)

install(TARGETS wattguard wattguardd RUNTIME DESTINATION bin)
install(FILES config/wattguard.example.toml DESTINATION share/wattguard)
install(FILES systemd/wattguard.service DESTINATION lib/systemd/system)
install(FILES udev/99-wattguard.rules DESTINATION lib/udev/rules.d)

# Tests (CTest)
if(WATTGUARD_BUILD_TESTS)
  enable_testing()

  add_executable(smoke_test
    tests/smoke_test.cpp
  )
  target_link_libraries(smoke_test PRIVATE wattguard_core wattguard_warnings)

  add_test(NAME smoke_test COMMAND smoke_test)

  add_executable(power_test
    tests/power_test.cpp
  )
  target_link_libraries(power_test PRIVATE wattguard_core wattguard_warnings)

  add_test(NAME power_test COMMAND power_test)

  add_executable(thermal_test
    tests/thermal_test.cpp
  )
  target_link_libraries(thermal_test PRIVATE wattguard_core wattguard_warnings)

  add_test(NAME thermal_test COMMAND thermal_test)

  add_executable(psi_test
    tests/psi_test.cpp
  )
  target_link_libraries(psi_test PRIVATE wattguard_core wattguard_warnings)

  add_test(NAME psi_test COMMAND psi_test)

  add_executable(cli_test
    tests/cli_test.cpp
  )
  target_link_libraries(cli_test PRIVATE wattguard_core wattguard_warnings)

  add_test(NAME cli_test COMMAND cli_test)

  add_executable(kmod_uapi_test
    tests/kmod_uapi_test.cpp
  )
  target_link_libraries(kmod_uapi_test PRIVATE wattguard_core wattguard_warnings)

  add_test(NAME kmod_uapi_test COMMAND kmod_uapi_test)

  add_executable(event_loop_test
    tests/event_loop_test.cpp
  )
  target_link_libraries(event_loop_test PRIVATE wattguard_core wattguard_warnings)

  add_test(NAME event_loop_test COMMAND event_loop_test)

  add_executable(config_test
    tests/config_test.cpp
  )
  target_link_libraries(config_test PRIVATE wattguard_core wattguard_warnings)
  add_test(NAME config_test COMMAND config_test)

  add_executable(policy_test
    tests/policy_test.cpp
  )
  target_link_libraries(policy_test PRIVATE wattguard_core wattguard_warnings)
  add_test(NAME policy_test COMMAND policy_test)

  add_executable(actuator_test
    tests/actuator_test.cpp
  )
  target_link_libraries(actuator_test PRIVATE wattguard_core wattguard_warnings)
  add_test(NAME actuator_test COMMAND actuator_test)

  add_executable(ipc_test
    tests/ipc_test.cpp
  )
  target_link_libraries(ipc_test PRIVATE wattguard_core wattguard_warnings)
  add_test(NAME ipc_test COMMAND ipc_test)

  # Executed inside KVM (make kmod-test / vng -r) rather than host CTest
  add_executable(kmod_smoke_test
    tests/kmod_smoke_test.cpp
  )
  target_link_libraries(kmod_smoke_test PRIVATE wattguard_core wattguard_warnings)
endif()
