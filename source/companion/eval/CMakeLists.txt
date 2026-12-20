add_executable(llavon-typo-eval main.cpp)
target_link_libraries(llavon-typo-eval PRIVATE typo-engine reflectcpp::reflectcpp utf8cpp::utf8cpp)
typo_copy_llama_runtime(llavon-typo-eval)

# A few cases with known answers, and input that has to be refused.
add_test(NAME typo-eval COMMAND "${CMAKE_COMMAND}"
    "-DPROGRAM=$<TARGET_FILE:llavon-typo-eval>" "-DMODEL=${TYPO_TEST_MODEL}" "-DTABLES=${TYPO_TEST_TABLES}"
    "-DLIBRARIES=$<TARGET_FILE_DIR:llavon-typo-eval>" "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/test"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test.cmake")
set_tests_properties(typo-eval PROPERTIES TIMEOUT 300 RUN_SERIAL ON)
