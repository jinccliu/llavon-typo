add_library(typo-server STATIC
    app.cpp log.cpp model_host.cpp pipe_server.cpp settings.cpp single_instance.cpp tray.cpp)
# Only the interface header of the engine is needed here.
target_include_directories(typo-server PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../engine")
target_link_libraries(typo-server PUBLIC typo-common typo-hint PRIVATE user32 gdi32 shell32 ole32)

if(TARGET typo-engine)
    add_executable(llavon-typo WIN32 main.cpp llavon-typo.rc)
    target_link_libraries(llavon-typo PRIVATE typo-server typo-engine shell32 delayimp)
    # The resource script has the manifest. See load_libraries() for the rest.
    target_link_options(llavon-typo PRIVATE /MANIFEST:NO
        /DELAYLOAD:llama.dll /DELAYLOAD:ggml.dll /DELAYLOAD:ggml-base.dll)
    add_custom_command(TARGET llavon-typo POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/../third/llama/rt" "$<TARGET_FILE_DIR:llavon-typo>"
        VERBATIM)
endif()

add_executable(typo-server-tests
    tests/app_tests.cpp tests/host_tests.cpp tests/main.cpp tests/protocol_tests.cpp
    tests/server_tests.cpp tests/settings_tests.cpp)
target_link_libraries(typo-server-tests PRIVATE typo-server user32 gdi32)
foreach(_group IN ITEMS protocol settings host server app)
    add_test(NAME typo-server-${_group} COMMAND typo-server-tests ${_group})
    set_tests_properties(typo-server-${_group} PROPERTIES TIMEOUT 300)
endforeach()
