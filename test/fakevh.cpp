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
#ifdef FAKEVH_NEW
    case 0xE2DA35F466854298ull: g_ret[0] = 1; break;                              // in a vehicle
    case 0xE5D157829F6B52FEull: g_ret[0] = 0x5678; g_ret[1] = 1; break;           // that vehicle
#endif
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
#ifdef FAKEVH_NEW
// Built with /DFAKEVH_NEW: the exports of newer ViceHook builds, with fixed answers.
VH_API int64_t moneyGet(int which) { return which == 0 ? 1500 : which == 2 ? 20000 : which == 3 ? 500 : 7; }
VH_API int hudObjectiveGet(char* out, int cap) { return snprintf(out, cap, "Go to \"the docks\""); }
VH_API int autosaveRunning() { return g_frame > 50 ? 1 : 0; }
VH_API BOOL phoneScreenOpen() { return TRUE; }
VH_API int phoneHomeStatus(uint32_t* ids, uint32_t* flags, int cap) {
    for (int i = 0; i < cap && i < 2; ++i) ids[i] = 100 + i, flags[i] = i == 1 ? 1 : 0;
    return 2;
}
VH_API int gameFieldInfo(const char* name, char* out, int cap) { snprintf(out, cap, "fake %s", name); return 1; }
VH_API BOOL gameFieldGet(Entity e, const char* name, double* v) {
    if (e.a != 0x5678) return FALSE;
    if (!strcmp(name, "vehicle.engine.speed")) *v = 400;
    else if (!strcmp(name, "vehicle.engine.redline_speed")) *v = 800;
    else if (!strcmp(name, "vehicle.gearbox.current_gear")) *v = 3;
    else if (!strcmp(name, "vehicle.gearbox.reverse_gear")) *v = 0;
    else if (!strcmp(name, "vehicle.gearbox.first_forward_gear")) *v = 1;
    else return FALSE;
    return TRUE;
}
typedef void (*VhPauseRowFn)(int, void*);
static int g_rows = 0;
static VhPauseRowFn g_pickFn = nullptr;  // the newest "Light effects" row's: FAKEVH_PICK picks it in the pause menu
static int g_pickId = 0;
VH_API int pauseRowAdd(const char* label, const char* text, VhPauseRowFn fn, void*) {
    printf("[pauserow add %d] %s: %s\n", g_rows + 1, label, text);
    if (!strncmp(label, "Light effects", 13)) g_pickFn = fn, g_pickId = g_rows + 1;
    return ++g_rows;
}
VH_API BOOL pauseRowRemove(int id) { printf("[pauserow remove %d]\n", id); return TRUE; }
VH_API int updatesState() { return 1; }
static void (*g_unload)() = nullptr;
VH_API void unloadHandlerRegister(HMODULE, void (*h)()) { g_unload = h; }
#endif
// The host: load the plugin, run its fiber for N frames, unload it.
extern "C" __declspec(dllexport) int runHost(const wchar_t* asi, int frames) {
    g_host = ConvertThreadToFiber(nullptr);
    HMODULE m = LoadLibraryW(asi);
    if (!m || !g_main) { printf("load failed %lu\n", GetLastError()); return 1; }
    if (auto onLoad = reinterpret_cast<void (*)()>(GetProcAddress(m, "ViceHookOnLoad"))) onLoad();  // as ViceHook 0.9.1+
    g_script = CreateFiber(256 * 1024, fiberMain, nullptr);
    auto key = [](DWORD k) { if (g_kb) { g_kb(k, 1, 0, 0, 0, 0, 0); g_kb(k, 1, 0, 0, 0, 1, 1); } };
    const bool longRun = getenv("FAKEVH_LONG") != nullptr;  // no debug menu: test mode would freeze the values
    for (g_frame = 0; g_frame < frames; ++g_frame) {
        if (g_frame == 30 && !longRun) key(VK_F8);
        if (g_frame == 32) key(VK_DOWN);
        if (g_frame == 33) { key(VK_RIGHT); key(VK_RIGHT); key(VK_RIGHT); }
        if (g_frame == 34) { key(VK_DOWN); key(VK_LEFT); key(VK_LEFT); }  // health 75 -> 65
        if (g_frame == 40) g_draw = fopen("menu_frame.txt", "w");
#ifdef FAKEVH_NEW
        if (g_frame == 60 && getenv("FAKEVH_PAUSE")) { const int sec = atoi(getenv("FAKEVH_PAUSE")) > 1 ? atoi(getenv("FAKEVH_PAUSE")) : 3; printf("[host] pause menu open: the script is held %d s\n", sec);
            if (getenv("FAKEVH_PICK") && g_pickFn) { Sleep(1000); printf("[host] picked row %d\n", g_pickId); g_pickFn(g_pickId, nullptr); Sleep(sec * 1000 - 1000); }
            else Sleep(sec * 1000); printf("[host] pause menu closed\n"); }
#endif
        SwitchToFiber(g_script);
        if (g_frame == 40) { fclose(g_draw); g_draw = nullptr; }
    }
#ifdef FAKEVH_NEW
    if (g_unload) { g_unload(); printf("[host] unload handler ran\n"); }
#endif
    FreeLibrary(m);
    printf("[host] unloaded\n");
    Sleep(300);
    return 0;
}
