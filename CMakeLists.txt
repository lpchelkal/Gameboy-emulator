cmake_minimum_required(VERSION 3.24)
project(GameBoyColor VERSION 0.9.0 LANGUAGES C CXX)

include(FetchContent)
option(BUILD_TESTING "Build emulator tests" OFF)
include(CTest)
option(GB_DESKTOP "Build the SDL3 + Dear ImGui desktop frontend" ON)
option(GB_SANITIZERS "Enable address and undefined-behavior sanitizers" OFF)
option(GB_FETCH_TESTS "Build GoogleTest core integration tests" ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(GB_SANITIZERS)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    message(FATAL_ERROR "GB_SANITIZERS requires a Clang or GCC toolchain")
  endif()
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(gb_core src/emulator.cpp)
target_include_directories(gb_core PUBLIC include)
target_compile_features(gb_core PUBLIC cxx_std_20)
if(NOT APPLE)
  set(OPENSSL_USE_STATIC_LIBS TRUE)
  find_package(OpenSSL REQUIRED COMPONENTS Crypto)
  target_link_libraries(gb_core PRIVATE OpenSSL::Crypto)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gb_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(gb-run tools/run.cpp)
target_link_libraries(gb-run PRIVATE gb_core)
add_executable(gb-replay tools/replay.cpp)
target_link_libraries(gb-replay PRIVATE gb_core)

if(GB_DESKTOP)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(SDL3
    URL https://codeload.github.com/libsdl-org/SDL/tar.gz/refs/tags/release-3.2.28
    URL_HASH SHA256=5c908f07a93087037d3319bc5d820ba8df14ac98bdbdf24af9084ef460ce01b1
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(SDL3)
  if(APPLE AND TARGET SDL3-static)
    # SDL's Apple backends still use legacy framework APIs.
    target_compile_options(SDL3-static PRIVATE
      "$<$<COMPILE_LANG_AND_ID:OBJC,AppleClang,Clang>:-Wno-deprecated-declarations>")
  endif()
  FetchContent_Declare(imgui
    URL https://codeload.github.com/ocornut/imgui/tar.gz/refs/tags/v1.92.5
    URL_HASH SHA256=0eb50fe9aeba1a51f96b5843c7f630a32ed2e9362d693c61b87e4fa870cf826d
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(imgui)
  add_library(gb_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
  target_include_directories(gb_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
  target_link_libraries(gb_imgui PUBLIC SDL3::SDL3)
  set(gb_ui_assets
    ${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf
    ${CMAKE_CURRENT_SOURCE_DIR}/app/assets/Roboto-LICENSE.txt
    ${CMAKE_CURRENT_SOURCE_DIR}/app/assets/Roboto-NOTICE.txt)
  if(APPLE)
    add_executable(gameboy-color MACOSX_BUNDLE app/main.cpp ${gb_ui_assets})
    set_target_properties(gameboy-color PROPERTIES
      RESOURCE "${gb_ui_assets}"
      MACOSX_BUNDLE_BUNDLE_NAME "Game Boy Color"
      MACOSX_BUNDLE_GUI_IDENTIFIER "com.pchelka.gameboy-color"
      MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
      MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}")
  else()
    add_executable(gameboy-color app/main.cpp)
    foreach(asset IN LISTS gb_ui_assets)
      get_filename_component(name "${asset}" NAME)
      configure_file("${asset}" "${CMAKE_CURRENT_BINARY_DIR}/${name}" COPYONLY)
    endforeach()
    install(FILES ${gb_ui_assets} DESTINATION bin)
  endif()
  target_link_libraries(gameboy-color PRIVATE gb_core gb_imgui SDL3::SDL3)
  install(TARGETS gameboy-color BUNDLE DESTINATION . RUNTIME DESTINATION bin)
endif()

if(BUILD_TESTING)
  add_executable(gb-cartridge-checks tests/cartridge_checks.cpp)
  target_link_libraries(gb-cartridge-checks PRIVATE gb_core)
  add_test(NAME cartridge COMMAND gb-cartridge-checks)

  add_executable(gb-apu-checks tests/apu_smoke.cpp)
  target_link_libraries(gb-apu-checks PRIVATE gb_core)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gb-apu-checks PRIVATE -UNDEBUG)
  endif()
  add_test(NAME apu COMMAND gb-apu-checks)

  if(GB_FETCH_TESTS)
    FetchContent_Declare(googletest
      URL https://codeload.github.com/google/googletest/tar.gz/refs/tags/v1.17.0
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
    # Treat GoogleTest headers as external when compiling the library itself too.
    target_include_directories(gtest SYSTEM PRIVATE ${googletest_SOURCE_DIR}/googletest/include)
    add_executable(gb-core-checks tests/core_checks.cpp)
    target_link_libraries(gb-core-checks PRIVATE gb_core GTest::gtest_main)
    include(GoogleTest)
    gtest_discover_tests(gb-core-checks DISCOVERY_MODE PRE_TEST)
  endif()
endif()
install(TARGETS gb-run RUNTIME DESTINATION bin)
