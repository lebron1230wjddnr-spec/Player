# 코어는 안드로이드와 무관한 순수 C++ → PC에서 먼저 빌드/테스트 가능
cmake_minimum_required(VERSION 3.18)
project(ndscore CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(ndscore STATIC src/memory.cpp src/arm.cpp src/bios_hle.cpp src/vram.cpp src/card.cpp src/spi.cpp src/sound.cpp src/gpu3d.cpp src/rom.cpp src/gpu.cpp src/nds.cpp)
target_include_directories(ndscore PUBLIC src)

if(NOT ANDROID)
  enable_testing()
  add_executable(core_tests tests/test_core.cpp)
  target_link_libraries(core_tests ndscore)
  add_test(NAME core_tests COMMAND core_tests)
  # 실제 ROM을 화면 없이 돌려 보는 도구 (ROM은 각자 소유한 파일 사용)
  add_executable(run_rom tools/run_rom.cpp)
  target_link_libraries(run_rom ndscore)
endif()
