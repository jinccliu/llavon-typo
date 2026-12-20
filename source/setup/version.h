#pragma once

#define SETUP_VERSION_NUMBER 0, 2, 0, 0
#define SETUP_VERSION_STRING "0.2.0"
#define SETUP_VERSION_TEXT L" 0.2.0"

// The tests run the same program without administrator rights, against a fake
// installation: see test.py.
#ifdef SETUP_TEST
#define PRIVATE_DIRECTORY_SDDL L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;OW)"
#define MAY_RUN_SCRIPTS true
#define SCRIPT_ARGUMENTS (std::wstring(L" ") + _wgetenv(L"LLAVON_SETUP_TEST_ARGUMENTS"))
#else
#define PRIVATE_DIRECTORY_SDDL L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
#define MAY_RUN_SCRIPTS elevated()
#define SCRIPT_ARGUMENTS std::wstring()
#endif
