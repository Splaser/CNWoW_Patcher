cmake_minimum_required(VERSION 3.24)
project(CNWoWPatcher LANGUAGES C CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "CN-WoW Patcher requires 64-bit Windows")
endif()
enable_language(RC)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "")
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "")
set(ZYDIS_BUILD_TESTS OFF CACHE BOOL "")
set(ZYDIS_FEATURE_ENCODER OFF CACHE BOOL "")
set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "")
FetchContent_Declare(Zydis
    GIT_REPOSITORY https://github.com/zyantific/zydis.git
    GIT_TAG a2278f1d254e492f6a6b39f6cb5d1f5d515659dc # v4.1.1
)
FetchContent_MakeAvailable(Zydis)

add_library(offset_scan STATIC src/offset_scan.cpp)
target_compile_features(offset_scan PUBLIC cxx_std_23)
target_compile_definitions(offset_scan PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(offset_scan PUBLIC src)
target_link_libraries(offset_scan PRIVATE Zydis)

add_executable(patcher WIN32 src/patcher.cpp src/resource.rc)
target_include_directories(patcher PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(patcher PRIVATE UNICODE _UNICODE NOMINMAX)
target_link_libraries(patcher PRIVATE offset_scan user32 advapi32 shell32 comctl32 gdi32)
set_target_properties(patcher PROPERTIES OUTPUT_NAME "CN-WoW Patcher")
add_custom_target(patcher_files ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/CN-WoW Patcher.ini" "$<TARGET_FILE_DIR:patcher>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE" "$<TARGET_FILE_DIR:patcher>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${zydis_SOURCE_DIR}/LICENSE" "$<TARGET_FILE_DIR:patcher>/LICENSE-Zydis.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${zydis_SOURCE_DIR}/dependencies/zycore/LICENSE" "$<TARGET_FILE_DIR:patcher>/LICENSE-Zycore.txt"
    DEPENDS patcher
    VERBATIM
)

if(MSVC)
    set_property(TARGET patcher offset_scan PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set_property(TARGET Zydis Zycore PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(patcher PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
else()
    target_link_options(patcher PRIVATE -municode -static)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(offset_scan_tests tests/offset_scan_tests.cpp)
    target_link_libraries(offset_scan_tests PRIVATE offset_scan)
    if(MSVC)
        set_property(TARGET offset_scan_tests PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    add_test(NAME offset_scan COMMAND offset_scan_tests)
endif()
