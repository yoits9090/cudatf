cmake_minimum_required(VERSION 3.24)
project(cudatf VERSION 0.1.0 LANGUAGES C)
include(CTest)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CUDATF_TF "" CACHE PATH "Optional local tf directory for extra integration tests")
option(CUDATF_DEMO "Build the CLI and generate the small Relay test arena" ON)

find_package(Threads REQUIRED)
find_package(LibLZMA 5.4 REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
add_library(cudatf_engine
  src/core/command.c src/core/ray.c src/core/state.c src/core/random.c src/core/time.c
  src/content/bsp.c src/content/kv.c src/sim/collision.c src/sim/move.c
  src/sim/combat.c src/sim/arena.c src/bot/nav.c src/bot/bot.c src/batch/batch.c)
add_library(cudatf::engine ALIAS cudatf_engine)
target_include_directories(cudatf_engine PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(cudatf_engine PRIVATE LibLZMA::LibLZMA OpenSSL::Crypto Threads::Threads m)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(cudatf_engine PRIVATE -Wall -Wextra -Wpedantic -fno-fast-math -ffp-contract=off)
endif()
set_target_properties(cudatf_engine PROPERTIES EXPORT_NAME engine)
set(package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/cudatf")
configure_package_config_file(cmake/cudatfConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/cudatfConfig.cmake" INSTALL_DESTINATION "${package_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/cudatfConfigVersion.cmake"
  VERSION "${PROJECT_VERSION}" COMPATIBILITY SameMinorVersion)
install(TARGETS cudatf_engine EXPORT cudatfTargets)
install(EXPORT cudatfTargets NAMESPACE cudatf:: DESTINATION "${package_dir}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/cudatfConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/cudatfConfigVersion.cmake" DESTINATION "${package_dir}")
install(DIRECTORY include/ctf DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(CUDATF_DEMO)
  find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
  set(arena "${CMAKE_CURRENT_BINARY_DIR}/relay")
  add_custom_command(OUTPUT "${arena}/maps/relay.bsp" "${arena}/tf2_misc_dir.vpk"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/relay.py" "${arena}"
    DEPENDS tools/relay.py COMMENT "Building Relay test arena" VERBATIM)
  add_custom_target(relay DEPENDS "${arena}/maps/relay.bsp" "${arena}/tf2_misc_dir.vpk")
  add_executable(cudatf examples/cudatf.c)
  target_compile_definitions(cudatf PRIVATE CUDATF_ARENA="${arena}")
  target_link_libraries(cudatf PRIVATE cudatf::engine OpenSSL::Crypto)
  add_dependencies(cudatf relay)
endif()

if(BUILD_TESTING)
  foreach(name IN ITEMS core map batch)
    add_executable(${name}_test tests/${name}_test.c)
    target_link_libraries(${name}_test PRIVATE cudatf::engine)
  endforeach()
  target_link_libraries(map_test PRIVATE LibLZMA::LibLZMA)
  add_test(NAME command_state COMMAND core_test)
  add_test(NAME map_reader COMMAND map_test)
  if(CUDATF_DEMO)
    add_executable(branch_test tests/branch_test.c)
    target_link_libraries(branch_test PRIVATE cudatf::engine)
    add_test(NAME branch COMMAND branch_test "${arena}")
    add_test(NAME transaction COMMAND batch_test "${arena}" relay)
    add_test(NAME scorecards COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/verify.py" "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/m5.json")
    add_test(NAME cli COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli.py" "$<TARGET_FILE:cudatf>")
  endif()
  if(CUDATF_TF)
    foreach(name IN ITEMS physics nav match)
      add_executable(${name}_test tests/${name}_test.c)
      target_link_libraries(${name}_test PRIVATE cudatf::engine)
      add_test(NAME installed_${name} COMMAND ${name}_test "${CUDATF_TF}")
    endforeach()
    add_test(NAME installed_map COMMAND map_test "${CUDATF_TF}")
    add_test(NAME installed_batch COMMAND batch_test "${CUDATF_TF}" ctf_2fort)
  endif()
endif()
