cmake_minimum_required(VERSION 3.22.1)
project(ndsemu CXX)
# 공용 C++ 코어(nds-emu/core)를 그대로 가져와 사용 → PC 테스트와 같은 코드
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../../core ${CMAKE_CURRENT_BINARY_DIR}/core)
add_library(ndsemu SHARED jni_bridge.cpp)
target_link_libraries(ndsemu ndscore log)
