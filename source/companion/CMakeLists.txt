cmake_minimum_required(VERSION 3.24)
project(llavon-typo LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
set(IME_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../dl/src_imecore" CACHE PATH "ime-core sources")
set(LLAVON_IPC_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../ime_typo/ipc/include" CACHE PATH "llavon-ipc headers")

find_package(reflectcpp CONFIG REQUIRED)
find_package(utf8cpp CONFIG REQUIRED)

add_library(typo-common INTERFACE)
target_include_directories(typo-common INTERFACE "${LLAVON_IPC_INCLUDE}")
target_compile_definitions(typo-common INTERFACE
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE WINVER=0x0A00 _WIN32_WINNT=0x0A00)
target_compile_options(typo-common INTERFACE /W4 /WX /utf-8 /permissive- /EHsc)
target_link_libraries(typo-common INTERFACE advapi32)

add_library(typo-llama INTERFACE)
target_include_directories(typo-llama SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/third/llama/inc")
target_link_libraries(typo-llama INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/third/llama/llama.lib"
    "${CMAKE_CURRENT_SOURCE_DIR}/third/llama/ggml.lib"
    "${CMAKE_CURRENT_SOURCE_DIR}/third/llama/ggml-base.lib")

enable_testing()
foreach(_part IN ITEMS engine hint server eval tests)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_part}/CMakeLists.txt")
        add_subdirectory(${_part})
    endif()
endforeach()
