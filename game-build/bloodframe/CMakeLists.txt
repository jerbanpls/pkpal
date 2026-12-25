# SPDX-License-Identifier: GPL-3.0-or-later
# libbloodframe.so from the pinned sources scripts/build-bloodframe.sh unpacks: Bloodframe's C API over its two Lossless Scaling back
# ends (LSFG 3.1 and 4.0), nothing else. Upstream's own android/CMakeLists.txt also builds the MAKO-FG runtime, whose model is for
# non-commercial use only; here none of it is compiled and no_mako.cpp answers for it.
cmake_minimum_required(VERSION 3.18)
project(pkpal_bloodframe LANGUAGES C CXX)
if(NOT ANDROID OR NOT EXISTS "${BLOODFRAME_SRC}/android/bb_lsfg.cpp")
    message(FATAL_ERROR "use game-build/scripts/build-bloodframe.sh")
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(BUILD_SHARED_LIBS OFF)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_compile_options(-Wno-deprecated-declarations -Wno-unused-template)
add_compile_definitions(VK_USE_PLATFORM_ANDROID_KHR)

add_subdirectory("${BLOODFRAME_SRC}/thirdparty/dxbc" dxbc EXCLUDE_FROM_ALL)
add_subdirectory("${BLOODFRAME_SRC}/thirdparty/pe-parse/pe-parser-library" pe-parse EXCLUDE_FROM_ALL)
add_subdirectory("${BLOODFRAME_SRC}/thirdparty/volk" volk EXCLUDE_FROM_ALL)
add_subdirectory("${BLOODFRAME_SRC}/framegen" framegen EXCLUDE_FROM_ALL)
target_compile_options(lsfg-vk-framegen PRIVATE -include unistd.h)   # close() before <unistd.h>, as upstream's build does it

add_library(bloodframe SHARED
    "${BLOODFRAME_SRC}/android/bb_lsfg.cpp"
    "${BLOODFRAME_SRC}/android/bb_spirv.cpp"
    "${BLOODFRAME_SRC}/src/extract/extract.cpp"
    "${BLOODFRAME_SRC}/src/extract/trans.cpp"
    no_mako.cpp)
set_target_properties(bloodframe PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_include_directories(bloodframe PRIVATE "${BLOODFRAME_SRC}/include" "${BLOODFRAME_SRC}/android")
target_link_libraries(bloodframe PRIVATE lsfg-vk-framegen pe-parse dxbc volk nativewindow log)
# only the C API leaves the library: volk's global vkCreateInstance and the rest must not take the place of the runtime's own
target_link_options(bloodframe PRIVATE "-Wl,--exclude-libs,ALL" "-Wl,--version-script=${BLOODFRAME_SRC}/android/bb_lsfg.map")
