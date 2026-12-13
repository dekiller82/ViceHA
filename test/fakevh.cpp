// Test stand-in for ViceHook.dll: the plugin's script runs as a fiber, natives answer fixed values.
#define VICEHOOK_BUILDING
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include "main.h"
static void (*g_main)() = nullptr;
static void* g_host = nullptr; static void* g_script = nullptr;
static uint64_t g_id = 0; static uint64_t g_ret[16];
static void WINAPI fiberMain(void*) { g_main(); }
VH_API void scriptRegister(HMODULE, void (*m)()) { g_main = m; }
VH_API void scriptUnregister(HMODULE) {}
VH_API void scriptWait(DWORD ms) { Sleep(ms < 16 ? 16 : ms); SwitchToFiber(g_host); }
VH_API void nativeInit(uint64_t id) { g_id = id; }
VH_API void nativePush64(uint64_t) {}
static uint32_t joaat(const char* s){uint32_t h=0;for(;*s;++s){h+=uint8_t(*s);h+=h<<10;h^=h>>6;}h+=h<<3;h^=h>>11;h+=h<<15;return h;}
extern "C" __declspec(dllexport) int g_frame = 0;
VH_API uint64_t* nativeCall() {
    memset(g_ret, 0, sizeof g_ret);
    switch (g_id) {
    case 0x6471F11FF69D8A77ull: g_ret[0] = 0x1234; g_ret[1] = 1; break;            // PLAYER_PED_ID
    case 0xF6740262543ACD06ull: g_ret[0] = g_frame < 20 ? 0 : 3; break;           // wanted: 0, then 3
    case 0x158C3F087DC97878ull: g_ret[0] = 150; break;                            // health
    case 0x92E8F3C3EA28A89Full: g_ret[0] = 200; break;                            // max
    case 0x3D4E6E6637D30DF7ull: g_ret[0] = 22; break;
    case 0x47DC2440B1E9DDCEull: {  // minute; FAKEVH_LONG=1: the clock runs, so ViceHA sends an update every few reads
        static const bool run = getenv("FAKEVH_LONG") != nullptr;
        g_ret[0] = run ? (g_frame / 5) % 60 : 5;
    } break;
    case 0x09D5557CAEFDE2C9ull: g_ret[0] = joaat("am_thunder_storm"); break;
    case 0x3ECFDDB46CE4A0B3ull: { float f = 0.5f; memcpy(g_ret, &f, 4); } break;
    case 0x5ACC207E04945AEFull: {  // speed; FAKEVH_LONG=1: changes every frame, like driving (an update each read)
        static const bool vary = getenv("FAKEVH_LONG") != nullptr;
        float f = vary ? 10.f + float(g_frame % 30) : 10.f;
        memcpy(g_ret, &f, 4);
    } break;
    }
    return g_ret;
}
VH_API BOOL nativeExists(uint64_t) { return TRUE; }
static KeyboardHandler g_kb = nullptr;
VH_API void keyboardHandlerRegister(KeyboardHandler h) { g_kb = h; }
VH_API void keyboardHandlerUnregister(KeyboardHandler) { g_kb = nullptr; }
VH_API void blockGameInput(uint32_t) {}
VH_API BOOL getPadState(VhPad*) { return FALSE; }
static FILE* g_draw = nullptr;
VH_API void drawRect(float x, float y, float w, float h, uint32_t c) { if (g_draw) fprintf(g_draw, "R %f %f %f %f %08x\n", x, y, w, h, c); }
VH_API void drawText(const char* t, float x, float y, float s, uint32_t c, int a) { if (g_draw) fprintf(g_draw, "T %f %f %f %08x %d %s\n", x, y, s, c, a, t); }
VH_API int createTexture(const char*) { return -1; }
VH_API void drawImage(int, float, float, float, float, float) {}
VH_API void showNotification(const char* s) { printf("[notify] %s\n", s); }
VH_API BOOL spawnObject(uint64_t, Vector3, Object*) { return FALSE; }
VH_API BOOL spawnVehicle(uint64_t, Vector3, float, Vehicle*) { return FALSE; }
VH_API BOOL spawnPed(uint64_t, Vector3, float, Ped*) { return FALSE; }
VH_API uint32_t getGameVersion() { return 1794606036; }
VH_API uint32_t getHookVersion() { return 0x000304; }
VH_API void logLine(const char* s) { printf("[log] %s\n", s); }
VH_API void* getGameBase() { return nullptr; }
// The host: load the plugin, run its fiber for N frames, unload it.
extern "C" __declspec(dllexport) int runHost(const wchar_t* asi, int frames) {
    g_host = ConvertThreadToFiber(nullptr);
    HMODULE m = LoadLibraryW(asi);
    if (!m || !g_main) { printf("load failed %lu\n", GetLastError()); return 1; }
    g_script = CreateFiber(256 * 1024, fiberMain, nullptr);
    auto key = [](DWORD k) { if (g_kb) { g_kb(k, 1, 0, 0, 0, 0, 0); g_kb(k, 1, 0, 0, 0, 1, 1); } };
    const bool longRun = getenv("FAKEVH_LONG") != nullptr;  // no debug menu: test mode would freeze the values
    for (g_frame = 0; g_frame < frames; ++g_frame) {
        if (g_frame == 30 && !longRun) key(VK_F8);
        if (g_frame == 32) key(VK_DOWN);
        if (g_frame == 33) { key(VK_RIGHT); key(VK_RIGHT); key(VK_RIGHT); }
        if (g_frame == 34) { key(VK_DOWN); key(VK_LEFT); key(VK_LEFT); }  // health 75 -> 65
        if (g_frame == 40) g_draw = fopen("menu_frame.txt", "w");
        SwitchToFiber(g_script);
        if (g_frame == 40) { fclose(g_draw); g_draw = nullptr; }
    }
    FreeLibrary(m);
    printf("[host] unloaded\n");
    Sleep(300);
    return 0;
}
