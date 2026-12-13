#include <windows.h>
#include <cstdlib>
extern "C" __declspec(dllimport) int runHost(const wchar_t*, int);
int wmain(int argc, wchar_t** argv) { return runHost(argv[1], _wtoi(argv[2])); }
