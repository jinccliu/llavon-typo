# The input method's own tokenizer, unchanged and with its own warnings.
add_library(typo-ime-core STATIC "${IME_CORE_DIR}/src/engine/tokenizer.cpp")
target_include_directories(typo-ime-core SYSTEM PUBLIC "${IME_CORE_DIR}/include" "${IME_CORE_DIR}/src")
target_compile_options(typo-ime-core PRIVATE /utf-8 /permissive- /EHsc)
target_compile_definitions(typo-ime-core PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(typo-ime-core PUBLIC reflectcpp::reflectcpp utf8cpp::utf8cpp)

add_library(typo-engine STATIC
    typo_engine.hpp
    typo_engine.cpp
    llama_runner.hpp
    llama_runner.cpp
    readings.hpp
    readings.cpp)
# llama.h is C, but ggml throws through it.
set_source_files_properties(llama_runner.cpp PROPERTIES COMPILE_OPTIONS /EHc-)
target_include_directories(typo-engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(typo-engine PUBLIC typo-common PRIVATE typo-ime-core typo-llama)

# llama.dll and its friends are linked directly, so they have to lie next to
# every program that uses the engine.
set(TYPO_LLAMA_RUNTIME "${CMAKE_CURRENT_SOURCE_DIR}/../third/llama/rt" CACHE PATH "DLLs to run against")
function(typo_copy_llama_runtime target)
    file(GLOB _libraries CONFIGURE_DEPENDS "${TYPO_LLAMA_RUNTIME}/*.dll")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_libraries} "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
endfunction()

set(TYPO_TEST_MODEL "C:/ProgramData/Llavon IME/models/b82fdf6064d9897642cc852f385f68d0114600d3/llavon-ime-v2-250m-Q4_K_M.gguf"
    CACHE FILEPATH "GGUF model for the engine tests")
set(TYPO_TEST_TABLES "C:/Program Files/Llavon IME/tables" CACHE PATH "Tables that belong to the model")
add_executable(typo-engine-tests tests/engine_tests.cpp)
target_link_libraries(typo-engine-tests PRIVATE typo-engine typo-ime-core typo-llama)
target_compile_definitions(typo-engine-tests PRIVATE
    TYPO_TEST_REFERENCE=L"${CMAKE_CURRENT_SOURCE_DIR}/tests/reference.jsonl")
typo_copy_llama_runtime(typo-engine-tests)
foreach(_device IN ITEMS gpu cpu)
    add_test(NAME typo-engine-${_device} COMMAND typo-engine-tests ${_device}
        "${TYPO_TEST_MODEL}" "${TYPO_TEST_TABLES}" "${CMAKE_CURRENT_SOURCE_DIR}/../data")
endforeach()
# The first start fills the pipeline cache, the second has to profit from it.
set(_cache "${CMAKE_CURRENT_BINARY_DIR}/pipeline-cache")
add_test(NAME typo-engine-forget-cache COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_cache}")
add_test(NAME typo-engine-cold-start COMMAND typo-engine-tests start
    "${TYPO_TEST_MODEL}" "${TYPO_TEST_TABLES}" "${_cache}")
add_test(NAME typo-engine-warm-start COMMAND typo-engine-tests start
    "${TYPO_TEST_MODEL}" "${TYPO_TEST_TABLES}" "${_cache}")
set_tests_properties(typo-engine-forget-cache PROPERTIES FIXTURES_SETUP typo-no-cache)
set_tests_properties(typo-engine-cold-start PROPERTIES FIXTURES_REQUIRED typo-no-cache FIXTURES_SETUP typo-cache)
set_tests_properties(typo-engine-warm-start PROPERTIES FIXTURES_REQUIRED typo-cache)
# One after the other: they want the same cores, and they print times.
set_tests_properties(typo-engine-gpu typo-engine-cpu typo-engine-cold-start typo-engine-warm-start
    PROPERTIES TIMEOUT 600 RUN_SERIAL ON)
