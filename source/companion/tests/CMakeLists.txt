# The frontend's own sources against the finished companion.
set(_frontend "${LLAVON_IPC_INCLUDE}/../../frontend/src")
add_executable(typo-e2e e2e.cpp
    "${_frontend}/core/composition_controller.cpp"
    "${_frontend}/core/sealed_text.cpp"
    "${_frontend}/engine/engine_worker.cpp"
    "${_frontend}/engine/typo_worker.cpp")
target_include_directories(typo-e2e PRIVATE "${_frontend}")
target_link_libraries(typo-e2e PRIVATE
    typo-engine reflectcpp::reflectcpp utf8cpp::utf8cpp user32 ole32 windowsapp)
typo_copy_llama_runtime(typo-e2e)
add_dependencies(typo-e2e llavon-typo)

# Built by the frontend's project, for either architecture.
set(TYPO_TEXT_SERVICE_TESTS "" CACHE STRING "frontend-text-service-tests programs to run with the companion")
set(_text_service_tests)
foreach(_program IN LISTS TYPO_TEXT_SERVICE_TESTS)
    list(APPEND _text_service_tests --text-service-tests "${_program}")
endforeach()

add_test(NAME typo-e2e COMMAND typo-e2e
    --companion "$<TARGET_FILE:llavon-typo>" --libraries "$<TARGET_FILE_DIR:llavon-typo>"
    --model "${TYPO_TEST_MODEL}" --tables "${TYPO_TEST_TABLES}" --data "${CMAKE_CURRENT_BINARY_DIR}/data"
    ${_text_service_tests})
set_tests_properties(typo-e2e PROPERTIES
    TIMEOUT 300 RUN_SERIAL ON
    ENVIRONMENT "LLAVON_IME_TABLES_DIR=${LLAVON_IPC_INCLUDE}/../../ime-core/table")
