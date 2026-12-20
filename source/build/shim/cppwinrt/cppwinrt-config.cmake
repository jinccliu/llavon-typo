# The Windows SDK ships the same C++/WinRT release (2.0.250303) as the pinned vcpkg port.
if(NOT TARGET Microsoft::CppWinRT)
  add_library(Microsoft::CppWinRT INTERFACE IMPORTED)
  target_include_directories(Microsoft::CppWinRT SYSTEM INTERFACE "$ENV{WindowsSdkDir}Include/$ENV{WindowsSDKVersion}cppwinrt")
endif()
