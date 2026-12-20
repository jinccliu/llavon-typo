add_library(typo-hint STATIC hint_server.cpp hint_window.cpp)
target_include_directories(typo-hint PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(typo-hint PUBLIC typo-common PRIVATE user32 gdi32 dwmapi shcore advapi32)

add_executable(typo-hint-tests hint_tests.cpp)
# The client half lives in the frontend.
target_include_directories(typo-hint-tests PRIVATE "${LLAVON_IPC_INCLUDE}/../../frontend/src")
target_link_libraries(typo-hint-tests PRIVATE typo-hint user32 gdi32)
add_test(NAME typo-hint COMMAND typo-hint-tests)
set_tests_properties(typo-hint PROPERTIES TIMEOUT 60)
