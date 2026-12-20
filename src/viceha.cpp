// ViceHA: GTA VI's game state to Home Assistant over MQTT, as a ViceHook plugin (.asi).
//
// The plugin reads a few things from the game a few times a second (wanted level, health, vehicle, clock, weather...)
// and publishes them to an MQTT broker as one JSON state. With Home Assistant's MQTT discovery, a "GTA VI" device
// with one entity per value appears on its own; what happens with them (lights, music, anything) is set up in Home
// Assistant, for example with the blueprints in blueprints\. Nothing about your home is in here.
//
// Everything runs on ViceHook's script fiber: the network is non-blocking (see mqtt.h), so the game never waits.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "mqtt.h"  // winsock2.h before windows.h

#include <windows.h>

#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <cstdio>
#include <string>
#include <vector>

#include "natives.h"  // ViceHook SDK

// ViceHA Setup reads the installed version from this text in ViceHA.asi (exported, so the linker keeps it).
extern "C" __declspec(dllexport) const char ViceHA_version[] = "ViceHA-version:0.4.1";

namespace {

constexpr const char* kVersion = "0.4.1";

// ---- settings (ViceHA.ini beside ViceHA.asi) ------------------------------------------------------------------
struct Config {
    std::string host, username, password;
    int port = 1883;
    std::string discoveryPrefix = "homeassistant";
    std::string topic = "viceha";
    std::string deviceName = "GTA VI";
    int updateMs = 100;
    bool experimental = false;
    bool notifications = true;
    bool checkUpdates = true;
    int debugKey = VK_F8;  // opens the debug menu
};

HMODULE g_module = nullptr;
Config g_cfg;
std::wstring g_iniPath;
mqtt::Client* g_client = nullptr;  // never deleted: an unload must not run Winsock clean-up inside DllMain

void log(const std::string& s) { logLine(("ViceHA: " + s).c_str()); }
void notify(const std::string& s) {
    if (g_cfg.notifications) showNotification(("ViceHA: " + s).c_str());
}

// ---- newer ViceHook functions, looked up at start ------------------------------------------------------------------
// ViceHA links only what ViceHook 0.9.0 has. These came later: each one is looked up in the ViceHook.dll that runs, and
// a value or feature whose function is missing is left out (so ViceHA still loads on an older ViceHook).
struct VhPauseRowInfo_ {
    int ready, inList, focused, opened, pageOpen;
};
typedef void (*PauseRowFn)(int id, void* ctx);
struct Optional {
    int64_t (*moneyGet)(int which) = nullptr;                                     // 0.14.0
    int (*hudObjectiveGet)(char* out, int cap) = nullptr;                         // 0.14.0
    int (*autosaveRunning)() = nullptr;                                           // 0.9.1
    BOOL (*phoneScreenOpen)() = nullptr;                                          // 0.23.0
    int (*phoneHomeStatus)(uint32_t* ids, uint32_t* flags, int cap) = nullptr;    // 0.26.0
    int (*gameFieldInfo)(const char* name, char* out, int cap) = nullptr;         // 0.20.0
    BOOL (*gameFieldGet)(Entity e, const char* name, double* value) = nullptr;    // 0.20.0
    int (*pauseRowAdd)(const char* label, const char* text, PauseRowFn fn, void* ctx) = nullptr;  // 0.28.1
    BOOL (*pauseRowRemove)(int id) = nullptr;                                     // 0.28.1
    int (*updatesState)() = nullptr;                                              // 0.21.0
    void (*unloadHandlerRegister)(HMODULE module, void (*handler)()) = nullptr;   // 0.10.0
    bool engine = false, gears = false;  // the vehicle fields this build has (gameFieldInfo said 1)
};
Optional g_opt;
std::atomic<bool> g_optLoaded{false};

template <class F>
void lookUp(HMODULE vh, F& f, const char* name) {
    f = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(vh, name)));
}
// Any thread, more than once (the first call wins).
void loadOptional() {
    static std::once_flag once;
    std::call_once(once, [] {
        HMODULE vh = GetModuleHandleW(L"ViceHook.dll");
        if (!vh) return;
        lookUp(vh, g_opt.moneyGet, "moneyGet");
        lookUp(vh, g_opt.hudObjectiveGet, "hudObjectiveGet");
        lookUp(vh, g_opt.autosaveRunning, "autosaveRunning");
        lookUp(vh, g_opt.phoneScreenOpen, "phoneScreenOpen");
        lookUp(vh, g_opt.phoneHomeStatus, "phoneHomeStatus");
        lookUp(vh, g_opt.gameFieldInfo, "gameFieldInfo");
        lookUp(vh, g_opt.gameFieldGet, "gameFieldGet");
        lookUp(vh, g_opt.pauseRowAdd, "pauseRowAdd");
        lookUp(vh, g_opt.pauseRowRemove, "pauseRowRemove");
        lookUp(vh, g_opt.updatesState, "updatesState");
        lookUp(vh, g_opt.unloadHandlerRegister, "unloadHandlerRegister");
        g_optLoaded = true;
    });
}

std::wstring besideModule(const wchar_t* name) {
    wchar_t path[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(g_module, path, DWORD(std::size(path)));
    std::wstring p(path, n);
    const size_t slash = p.find_last_of(L"\\/");
    return (slash == std::wstring::npos ? std::wstring() : p.substr(0, slash + 1)) + name;
}

std::string iniString(const char* section, const char* key, const char* def) {
    wchar_t ws[512], wk[64], wd[256], out[512];
    MultiByteToWideChar(CP_UTF8, 0, section, -1, ws, 512);
    MultiByteToWideChar(CP_UTF8, 0, key, -1, wk, 64);
    MultiByteToWideChar(CP_UTF8, 0, def, -1, wd, 256);
    GetPrivateProfileStringW(ws, wk, wd, out, DWORD(std::size(out)), g_iniPath.c_str());
    char u8[1024];
    WideCharToMultiByte(CP_UTF8, 0, out, -1, u8, sizeof u8, nullptr, nullptr);
    std::string s = u8;
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(0, 1);
    return s;
}
int iniInt(const char* section, const char* key, int def) {
    const std::string s = iniString(section, key, std::to_string(def).c_str());
    return s.empty() ? def : atoi(s.c_str());
}

const char* kTemplate =
    "; ViceHA settings. Change them, then restart the game (or press ViceHook's reload key, Insert).\r\n"
    ";\r\n"
    "; The MQTT broker Home Assistant uses. With the Mosquitto broker app (add-on): host is your Home Assistant's\r\n"
    "; address (homeassistant.local or its IP address), port 1883, and the user name and password of a Home Assistant\r\n"
    "; user. A user only for this is best (Settings > People > Users > Add user).\r\n"
    "[mqtt]\r\n"
    "host=homeassistant.local\r\n"
    "port=1883\r\n"
    "username=\r\n"
    "password=\r\n"
    "\r\n"
    "[homeassistant]\r\n"
    "; Leave these unless you changed MQTT discovery in Home Assistant, or run two copies on one broker.\r\n"
    "discovery_prefix=homeassistant\r\n"
    "topic=viceha\r\n"
    "device_name=GTA VI\r\n"
    "\r\n"
    "[game]\r\n"
    "; How often the game is read, in milliseconds (50 to 2000).\r\n"
    "update_ms=100\r\n"
    "; 1: also the experimental values: siren, on a bike, busted, at a red light, car alarm and crouching. Their game\r\n"
    "; functions are less well known: tell us which ones work.\r\n"
    "experimental=0\r\n"
    "; 0: no messages in the corner of the screen.\r\n"
    "notifications=1\r\n"
    "; 1: once per game start, ask GitHub whether a newer ViceHA is out, and say so. Nothing is downloaded.\r\n"
    "check_updates=1\r\n"
    "; The key that opens ViceHA's debug menu (F1 to F12), where you can see the values and test your automations.\r\n"
    "debug_key=F8\r\n";

// Light effects on or off: the pause menu's second row and the "Light effects" switch in Home Assistant turn it over,
// and the Light effects blueprint (version 3) leaves the lights alone while it's off. Kept in ViceHA.ini.
std::atomic<bool> g_effectsOn{true};
std::atomic<bool> g_effectsDirty{false};  // changed while the script is held (the pause menu): the watch thread sends it
void readEffects() { g_effectsOn = iniInt("game", "light_effects", 1) != 0; }

bool loadConfig() {
    g_iniPath = besideModule(L"ViceHA.ini");
    if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        HANDLE f = CreateFileW(g_iniPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            WriteFile(f, kTemplate, DWORD(strlen(kTemplate)), &w, nullptr);
            CloseHandle(f);
        }
        log("wrote a new ViceHA.ini: fill in the MQTT login");
    }
    g_cfg.host = iniString("mqtt", "host", "");
    g_cfg.port = std::clamp(iniInt("mqtt", "port", 1883), 1, 65535);
    g_cfg.username = iniString("mqtt", "username", "");
    g_cfg.password = iniString("mqtt", "password", "");
    g_cfg.discoveryPrefix = iniString("homeassistant", "discovery_prefix", "homeassistant");
    g_cfg.topic = iniString("homeassistant", "topic", "viceha");
    g_cfg.deviceName = iniString("homeassistant", "device_name", "GTA VI");
    g_cfg.updateMs = std::clamp(iniInt("game", "update_ms", 100), 50, 2000);
    g_cfg.experimental = iniInt("game", "experimental", 0) != 0;
    g_cfg.notifications = iniInt("game", "notifications", 1) != 0;
    g_cfg.checkUpdates = iniInt("game", "check_updates", 1) != 0;
    readEffects();
    {
        const std::string k = iniString("game", "debug_key", "F8");
        const int n = (k.size() >= 2 && (k[0] == 'F' || k[0] == 'f')) ? atoi(k.c_str() + 1) : 0;
        g_cfg.debugKey = (n >= 1 && n <= 12) ? VK_F1 + n - 1 : VK_F8;
    }
    // A topic is used in ids too: keep it to safe characters.
    std::string t;
    for (char c : g_cfg.topic)
        if (isalnum(uint8_t(c)) || c == '_' || c == '-') t += c;
    g_cfg.topic = t.empty() ? "viceha" : t;
    if (g_cfg.discoveryPrefix.empty()) g_cfg.discoveryPrefix = "homeassistant";
    if (g_cfg.deviceName.empty()) g_cfg.deviceName = "GTA VI";
    return !g_cfg.host.empty();
}

// ---- weather names --------------------------------------------------------------------------------------------------
struct WeatherName {
    const char* id;
    const char* label;
    const char* kind;
};
#include "weather_names.inc"

uint32_t joaat(const char* s) {
    uint32_t h = 0;
    for (; *s; ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
        h += uint8_t(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

const WeatherName* weatherByHash(uint32_t h) {
    static std::vector<uint32_t> hashes;
    if (hashes.empty())
        for (const auto& w : kWeatherNames) hashes.push_back(joaat(w.id));
    for (size_t i = 0; i < hashes.size(); ++i)
        if (hashes[i] == h) return &kWeatherNames[i];
    return nullptr;
}

// ---- the game -------------------------------------------------------------------------------------------------------
struct GameState {
    bool inGame = false;
    int wanted = 0;
    int health = 0;  // percent of the character's maximum
    bool dead = false;
    bool inVehicle = false, onBike = false, siren = false, inWater = false;
    int speedKmh = 0;
    int hour = 0, minute = 0;
    std::string weather = "unknown", weatherKind = "unknown";
    int rain = 0;  // percent
    bool testMode = false;  // values from the debug menu, not the game

    // The newer values. A game function this game lacks, or an experimental one with experimental=0, leaves its value
    // at "nothing" (off, 0, none).
    // Fighting and danger.
    bool fighting = false, explosionNear = false, busted = false, onFire = false, knockedDown = false, reloading = false;
    int enemies = 0, firesNear = 0;
    // Driving (the vehicle you are in; 0 / off on foot).
    int engineHealth = 0, bodyHealth = 0;  // percent
    bool airborne = false, burnout = false, upsideDown = false, atRedLight = false, carAlarm = false;
    std::string vehicleType = "none";  // none, car, bike, boat, train
    // The character.
    bool sprinting = false, jumping = false, climbing = false, falling = false, crouching = false, swimming = false,
         underwater = false, parachuting = false, specialAbility = false;
    int heightM = 0;  // above the ground (of what you're in, when in a vehicle)
    // World and screen.
    bool indoors = false, cinematicCam = false, screenBlack = false;
    int windKmh = 0, snow = 0;  // snow in percent
    int day = 0, month = 0;     // 1-31, 1-12 (0: unknown)
    std::string weekday = "unknown";
    // From newer ViceHook functions (see Optional): left at "nothing" on a ViceHook without them.
    int rpm = 0, revs = 0;     // engine revolutions a minute, and percent of the redline
    std::string gear = "none";  // R, N, 1, 2, ... (none on foot)
    long long cash = 0, bank = 0;  // the wallet, and BuckMe checking plus Family Savings
    bool phoneOpen = false, phoneNotification = false, saving = false;
    std::string objective;  // the objective line at the bottom of the screen ("" when none)
};

// Natives this plugin calls, checked once: one that this game or ViceHook doesn't have is left out.
struct Need {
    uint64_t id;
    const char* name;
    bool experimental;
};
const Need kNeeds[] = {
    {0x6471F11FF69D8A77ull, "PLAYER_PED_ID", false},
    {0xF6740262543ACD06ull, "GET_PLAYER_WANTED_LEVEL", false},
    {0x158C3F087DC97878ull, "GET_ENTITY_HEALTH", false},
    {0x92E8F3C3EA28A89Full, "GET_ENTITY_MAX_HEALTH", false},
    {0x18AFB44582A4E077ull, "IS_ENTITY_DEAD", false},
    {0xE2DA35F466854298ull, "IS_PED_IN_ANY_VEHICLE", false},
    {0xE5D157829F6B52FEull, "GET_VEHICLE_PED_IS_USING", false},
    {0x5ACC207E04945AEFull, "GET_ENTITY_SPEED", false},
    {0x53BB98DC221A3EDAull, "IS_ENTITY_IN_WATER", false},
    {0x3D4E6E6637D30DF7ull, "GET_CLOCK_HOURS", false},
    {0x47DC2440B1E9DDCEull, "GET_CLOCK_MINUTES", false},
    {0x09D5557CAEFDE2C9ull, "GET_NEXT_WEATHER_TYPE_HASH_NAME", false},
    {0x3ECFDDB46CE4A0B3ull, "GET_RAIN_LEVEL", false},
    {0x6F9A64F38E2B40A7ull, "GET_IS_LOADING_SCREEN_ACTIVE", false},
    {0x94C74948338D2A83ull, "IS_PED_ON_ANY_BIKE", true},
    {0x2BD8340A7E0612F6ull, "IS_VEHICLE_SIREN_ON", true},
    // The newer values. The SDK marks each name verified or corroborated (it fits the game's code), except the four
    // left experimental: their names are guesses (inferred) or may belong to a neighbouring function (guide).
    {0x6C660BB25792A0F9ull, "GET_ENTITY_COORDS", false},
    {0x32F80E5ECB9E97D7ull, "IS_PED_SHOOTING", false},
    {0xB41E31626C906982ull, "IS_PLAYER_FREE_AIMING", false},
    {0xE152AEA6B1DF64D3ull, "IS_PED_IN_MELEE_COMBAT", false},
    {0x27D3446F29D227B9ull, "IS_EXPLOSION_IN_SPHERE", false},
    {0xF54FF834CC94C2DFull, "COUNT_PEDS_IN_COMBAT_WITH_TARGET_WITHIN_RADIUS", false},
    {0x0519E1F7069E8439ull, "GET_NUMBER_OF_FIRES_IN_RANGE", false},
    {0x9C3A7C8B37E7C516ull, "IS_PLAYER_BEING_ARRESTED", true},
    {0x31DA83C1E4283C8Eull, "IS_ENTITY_ON_FIRE", false},
    {0xA7E3A4AAB81B1688ull, "IS_PED_RAGDOLL", false},
    {0x4BEC7117B045331Cull, "IS_PED_BEING_STUNNED", false},
    {0x739BA6AEDB4EFF39ull, "IS_PED_RELOADING", false},
    {0xBC4DDF7E6F240053ull, "GET_VEHICLE_ENGINE_HEALTH", false},
    {0x81CC3E91BDEEC47Aull, "GET_VEHICLE_BODY_HEALTH", false},
    {0xB68DFF497791C813ull, "IS_ENTITY_IN_AIR", false},
    {0x03F9F3B7C0AFD657ull, "IS_VEHICLE_IN_BURNOUT", false},
    {0xBE5526B5EF621C25ull, "IS_ENTITY_UPSIDEDOWN", false},
    {0xA6F8F9EADD35F464ull, "IS_VEHICLE_STOPPED_AT_TRAFFIC_LIGHTS", true},
    {0xBADBA0A62170658Bull, "IS_VEHICLE_ALARM_ACTIVATED", true},
    {0x6DEF2C9A2589560Cull, "GET_ENTITY_MODEL", false},
    {0xA48BC4EA86630383ull, "IS_THIS_MODEL_A_BOAT", false},
    {0x3E120E8B03F73707ull, "IS_THIS_MODEL_A_TRAIN", false},
    {0xD3F03E97A81BA832ull, "IS_PED_SPRINTING", false},
    {0xFF5F4068312543A6ull, "IS_PED_JUMPING", false},
    {0xB74019DCAC1734B0ull, "IS_PED_CLIMBING", false},
    {0x0E3B205C046D5EFDull, "IS_PED_FALLING", false},
    {0x4A3A181499F79EF6ull, "IS_PED_DUCKING", true},
    {0xED6A4B3D621CD89Cull, "IS_PED_SWIMMING", false},
    {0xAC66D0CB3FDB7965ull, "IS_PED_SWIMMING_UNDER_WATER", false},
    {0x833686498630267Dull, "GET_PED_PARACHUTE_STATE", false},
    {0xF0E3EDFF82317425ull, "IS_PED_IN_PARACHUTE_FREE_FALL", false},
    {0x5F709C16F2C4A451ull, "GET_ENTITY_HEIGHT_ABOVE_GROUND", false},
    {0x82569A0F4E9DDC34ull, "IS_SPECIAL_ABILITY_ACTIVE", false},
    {0xA89B909E4BE89767ull, "GET_INTERIOR_FROM_ENTITY", false},
    {0xFBEEAF5B004818B1ull, "GET_WIND_SPEED", false},
    {0xBE41E8F6E1A28D8Full, "GET_SNOW_LEVEL", false},
    {0x804CFF89B22FD2B3ull, "GET_CLOCK_DAY_OF_WEEK", false},
    {0x3ABB7F5A20D02869ull, "GET_CLOCK_DAY_OF_MONTH", false},
    {0x86154E53D2BB1703ull, "GET_CLOCK_MONTH", false},
    {0xCE552407408387F8ull, "IS_CINEMATIC_CAM_RENDERING", false},
    {0x20D007B80AB8D37Full, "IS_SCREEN_FADED_OUT", false},
    {0xAD6886E212DF34E0ull, "IS_PLAYER_SWITCH_IN_PROGRESS", false},
};
bool g_have[std::size(kNeeds)];
bool have(const char* name) {
    for (size_t i = 0; i < std::size(kNeeds); ++i)
        if (!strcmp(kNeeds[i].name, name)) return g_have[i];
    return false;
}

void checkNatives() {
    std::string missing;
    for (size_t i = 0; i < std::size(kNeeds); ++i) {
        g_have[i] = (!kNeeds[i].experimental || g_cfg.experimental) && nativeExists(kNeeds[i].id);
        if (!g_have[i] && (!kNeeds[i].experimental || g_cfg.experimental)) missing += std::string(" ") + kNeeds[i].name;
    }
    if (!missing.empty()) log("not in this game, left out:" + missing);
}

int percent(float v, float full) { return (v == v && full > 0.f) ? std::clamp(int(v * 100.f / full + 0.5f), 0, 100) : 0; }

const char* kWeekdays[] = {"sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"};

// The values only newer ViceHook builds can read (no natives read them). Script thread.
void readViceHookExtras(GameState& s, Entity car) {
    if (car.valid() && g_opt.gameFieldGet) {
        double v = 0, redline = 0;
        // radians a second
        if (g_opt.engine && g_opt.gameFieldGet(car, "vehicle.engine.speed", &v) && v > 0 && v < 10000) {
            s.rpm = int(v * 60.0 / (2.0 * 3.14159265358979) + 0.5);
            if (g_opt.gameFieldGet(car, "vehicle.engine.redline_speed", &redline) && redline > 1)
                s.revs = std::clamp(int(v * 100.0 / redline + 0.5), 0, 100);
        }
        double gear = 0, reverse = 0, first = 0;
        if (g_opt.gears && g_opt.gameFieldGet(car, "vehicle.gearbox.current_gear", &gear) &&
            g_opt.gameFieldGet(car, "vehicle.gearbox.reverse_gear", &reverse) &&
            g_opt.gameFieldGet(car, "vehicle.gearbox.first_forward_gear", &first)) {
            const int g = int(std::lround(gear)), r = int(std::lround(reverse)), f = int(std::lround(first));
            if (g == r && g != f) s.gear = "R";
            else if (g >= f && g - f < 20) s.gear = std::to_string(g - f + 1);
            else s.gear = "N";
        }
    }
    if (g_opt.moneyGet) {
        const long long wallet = g_opt.moneyGet(0), checking = g_opt.moneyGet(2), savings = g_opt.moneyGet(3);
        s.cash = wallet > 0 ? wallet : 0;
        s.bank = (checking > 0 ? checking : 0) + (savings > 0 ? savings : 0);
    }
    if (g_opt.phoneScreenOpen) s.phoneOpen = g_opt.phoneScreenOpen() != FALSE;
    if (g_opt.phoneHomeStatus) {
        // The game's own tiles with their flags; bit 0 is the red notification badge. Known once the phone was opened.
        uint32_t ids[64], flags[64];
        const int n = std::min(g_opt.phoneHomeStatus(ids, flags, 64), 64);
        for (int i = 0; i < n; ++i)
            if (flags[i] & 1) s.phoneNotification = true;
    }
    if (g_opt.autosaveRunning) s.saving = g_opt.autosaveRunning() == 1;
    if (g_opt.hudObjectiveGet) {
        char o[256] = "";
        const int n = g_opt.hudObjectiveGet(o, sizeof o);
        if (n > 0) s.objective.assign(o, std::min<size_t>(size_t(n), sizeof o - 1));
    }
}

// The newer values. `car` is the vehicle the character is in (not valid on foot).
void readExtras(GameState& s, Ped me, Entity car) {
    Vector3 at;
    const bool where = have("GET_ENTITY_COORDS");
    if (where) at = ENTITY::GET_ENTITY_COORDS(me, FALSE);
    // Fighting and danger. Single player is player 0.
    s.fighting = (have("IS_PED_SHOOTING") && PED::IS_PED_SHOOTING(me)) ||
                 (have("IS_PLAYER_FREE_AIMING") && PLAYER::IS_PLAYER_FREE_AIMING(0)) ||
                 (have("IS_PED_IN_MELEE_COMBAT") && PED::IS_PED_IN_MELEE_COMBAT(me));
    s.explosionNear = where && have("IS_EXPLOSION_IN_SPHERE") && FIRE::IS_EXPLOSION_IN_SPHERE(-1, at, 40.f);
    if (where && have("COUNT_PEDS_IN_COMBAT_WITH_TARGET_WITHIN_RADIUS"))
        s.enemies = std::clamp(PED::COUNT_PEDS_IN_COMBAT_WITH_TARGET_WITHIN_RADIUS(me, at, 100.f, 0), 0, 99);
    if (where && have("GET_NUMBER_OF_FIRES_IN_RANGE"))
        s.firesNear = std::clamp(FIRE::GET_NUMBER_OF_FIRES_IN_RANGE(at, 40.f), 0, 99);
    s.busted = have("IS_PLAYER_BEING_ARRESTED") && PLAYER::IS_PLAYER_BEING_ARRESTED(me, TRUE);
    s.onFire = have("IS_ENTITY_ON_FIRE") && FIRE::IS_ENTITY_ON_FIRE(me);
    s.knockedDown = (have("IS_PED_RAGDOLL") && PED::IS_PED_RAGDOLL(me)) ||
                    (have("IS_PED_BEING_STUNNED") && PED::IS_PED_BEING_STUNNED(me, 0));
    s.reloading = have("IS_PED_RELOADING") && PED::IS_PED_RELOADING(me);
    // Driving.
    if (car.valid()) {
        // Engine health goes from 1000 (new) down to below 0 (on fire); body health from 1000 to 0.
        if (have("GET_VEHICLE_ENGINE_HEALTH")) s.engineHealth = percent(VEHICLE::GET_VEHICLE_ENGINE_HEALTH(car), 1000.f);
        if (have("GET_VEHICLE_BODY_HEALTH")) s.bodyHealth = percent(VEHICLE::GET_VEHICLE_BODY_HEALTH(car), 1000.f);
        s.airborne = have("IS_ENTITY_IN_AIR") && ENTITY::IS_ENTITY_IN_AIR(car);
        s.burnout = have("IS_VEHICLE_IN_BURNOUT") && VEHICLE::IS_VEHICLE_IN_BURNOUT(car);
        s.upsideDown = have("IS_ENTITY_UPSIDEDOWN") && ENTITY::IS_ENTITY_UPSIDEDOWN(car);
        s.atRedLight = have("IS_VEHICLE_STOPPED_AT_TRAFFIC_LIGHTS") && VEHICLE::IS_VEHICLE_STOPPED_AT_TRAFFIC_LIGHTS(car);
        s.carAlarm = have("IS_VEHICLE_ALARM_ACTIVATED") && VEHICLE::IS_VEHICLE_ALARM_ACTIVATED(car);
        s.vehicleType = s.onBike ? "bike" : "car";  // "bike" needs experimental=1 (IS_PED_ON_ANY_BIKE)
        if (have("GET_ENTITY_MODEL")) {
            const Hash model = ENTITY::GET_ENTITY_MODEL(car);
            if (have("IS_THIS_MODEL_A_BOAT") && VEHICLE::IS_THIS_MODEL_A_BOAT(model)) s.vehicleType = "boat";
            else if (have("IS_THIS_MODEL_A_TRAIN") && VEHICLE::IS_THIS_MODEL_A_TRAIN(model)) s.vehicleType = "train";
        }
    }
    // The character.
    s.sprinting = have("IS_PED_SPRINTING") && TASK::IS_PED_SPRINTING(me);
    s.jumping = have("IS_PED_JUMPING") && PED::IS_PED_JUMPING(me);
    s.climbing = have("IS_PED_CLIMBING") && PED::IS_PED_CLIMBING(me);
    s.falling = have("IS_PED_FALLING") && PED::IS_PED_FALLING(me);
    s.crouching = have("IS_PED_DUCKING") && PED::IS_PED_DUCKING(me);
    s.swimming = have("IS_PED_SWIMMING") && PED::IS_PED_SWIMMING(me);
    s.underwater = have("IS_PED_SWIMMING_UNDER_WATER") && PED::IS_PED_SWIMMING_UNDER_WATER(me);
    if (have("GET_PED_PARACHUTE_STATE")) {
        const int p = PED::GET_PED_PARACHUTE_STATE(me);  // 1 opening, 2 open (-1 none, 0 not pulled)
        s.parachuting = p == 1 || p == 2;
    }
    s.parachuting = s.parachuting || (have("IS_PED_IN_PARACHUTE_FREE_FALL") && PED::IS_PED_IN_PARACHUTE_FREE_FALL(me));
    if (have("GET_ENTITY_HEIGHT_ABOVE_GROUND")) {
        const float h = ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND(car.valid() ? car : Entity(me), FALSE);
        s.heightM = (h > 0.f && h < 10000.f) ? int(h + 0.5f) : 0;
    }
    s.specialAbility = have("IS_SPECIAL_ABILITY_ACTIVE") && PLAYER::IS_SPECIAL_ABILITY_ACTIVE(me, 0);
    // World and screen.
    s.indoors = have("GET_INTERIOR_FROM_ENTITY") && INTERIOR::GET_INTERIOR_FROM_ENTITY(me) != 0;
    if (have("GET_WIND_SPEED")) {
        const float w = MISC::GET_WIND_SPEED();  // metres a second
        s.windKmh = (w > 0.f && w < 200.f) ? int(w * 3.6f + 0.5f) : 0;
    }
    if (have("GET_SNOW_LEVEL")) {
        const float v = MISC::GET_SNOW_LEVEL();
        s.snow = (v > 0.f && v <= 1.f) ? int(v * 100.f + 0.5f) : 0;
    }
    if (have("GET_CLOCK_DAY_OF_WEEK")) {
        const int d = CLOCK::GET_CLOCK_DAY_OF_WEEK();  // 0 is Sunday
        if (d >= 0 && d < 7) s.weekday = kWeekdays[d];
    }
    if (have("GET_CLOCK_DAY_OF_MONTH")) {
        const int d = CLOCK::GET_CLOCK_DAY_OF_MONTH();
        s.day = (d >= 1 && d <= 31) ? d : 0;
    }
    if (have("GET_CLOCK_MONTH")) {
        const int m = CLOCK::GET_CLOCK_MONTH();  // 0 is January
        s.month = (m >= 0 && m < 12) ? m + 1 : 0;
    }
    s.cinematicCam = have("IS_CINEMATIC_CAM_RENDERING") && CAM::IS_CINEMATIC_CAM_RENDERING();
    s.screenBlack = (have("IS_SCREEN_FADED_OUT") && CAM::IS_SCREEN_FADED_OUT()) ||
                    (have("IS_PLAYER_SWITCH_IN_PROGRESS") && STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS());
    readViceHookExtras(s, car);
}

GameState readGame() {
    GameState s;
    if (!have("PLAYER_PED_ID")) return s;
    if (have("GET_IS_LOADING_SCREEN_ACTIVE") && DLC::GET_IS_LOADING_SCREEN_ACTIVE()) return s;
    const Ped me = PLAYER::PLAYER_PED_ID();
    if (!me.valid()) return s;
    s.inGame = true;
    if (have("GET_PLAYER_WANTED_LEVEL")) s.wanted = std::clamp(PLAYER::GET_PLAYER_WANTED_LEVEL(me), 0, 6);
    if (have("GET_ENTITY_HEALTH") && have("GET_ENTITY_MAX_HEALTH")) {
        const int hp = ENTITY::GET_ENTITY_HEALTH(me), max = ENTITY::GET_ENTITY_MAX_HEALTH(me, FALSE);
        s.health = max > 0 ? std::clamp(hp * 100 / max, 0, 100) : 0;
    }
    s.dead = have("IS_ENTITY_DEAD") && ENTITY::IS_ENTITY_DEAD(me);
    if (s.dead) s.health = 0;
    s.inVehicle = have("IS_PED_IN_ANY_VEHICLE") && PED::IS_PED_IN_ANY_VEHICLE(me, FALSE, FALSE, FALSE);
    Entity mover = me, car{};
    if (s.inVehicle && have("GET_VEHICLE_PED_IS_USING")) {
        const Vehicle v = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
        if (v.valid()) {
            mover = car = v;
            if (have("IS_VEHICLE_SIREN_ON")) s.siren = VEHICLE::IS_VEHICLE_SIREN_ON(v);
        }
    }
    if (s.inVehicle && have("IS_PED_ON_ANY_BIKE")) s.onBike = PED::IS_PED_ON_ANY_BIKE(me);
    if (have("GET_ENTITY_SPEED")) {
        const float mps = ENTITY::GET_ENTITY_SPEED(mover);
        s.speedKmh = (mps > 0.f && mps < 1000.f) ? int(mps * 3.6f + 0.5f) : 0;
    }
    s.inWater = have("IS_ENTITY_IN_WATER") && ENTITY::IS_ENTITY_IN_WATER(me);
    if (have("GET_CLOCK_HOURS")) s.hour = std::clamp(CLOCK::GET_CLOCK_HOURS(), 0, 23);
    if (have("GET_CLOCK_MINUTES")) s.minute = std::clamp(CLOCK::GET_CLOCK_MINUTES(), 0, 59);
    if (have("GET_NEXT_WEATHER_TYPE_HASH_NAME")) {
        if (const WeatherName* w = weatherByHash(MISC::GET_NEXT_WEATHER_TYPE_HASH_NAME())) {
            s.weather = w->label;
            s.weatherKind = w->kind;
        }
    }
    if (have("GET_RAIN_LEVEL")) {
        const float r = MISC::GET_RAIN_LEVEL();
        s.rain = (r > 0.f && r <= 1.f) ? int(r * 100.f + 0.5f) : 0;
    }
    readExtras(s, me, car);
    return s;
}

// ---- Home Assistant -------------------------------------------------------------------------------------------------
std::string jsonEscape(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (uint8_t(c) >= 0x20) o += c;
    }
    return o;
}
const char* onOff(bool b) { return b ? "ON" : "OFF"; }

std::string stateJson(const GameState& s) {
    char b[1024];
    snprintf(b, sizeof b,
             "{\"in_game\":\"%s\",\"wanted_level\":%d,\"wanted\":\"%s\",\"health\":%d,\"dead\":\"%s\","
             "\"in_vehicle\":\"%s\",\"on_bike\":\"%s\",\"siren\":\"%s\",\"speed\":%d,\"in_water\":\"%s\","
             "\"game_time\":\"%02d:%02d\",\"game_hour\":%d,\"weather\":\"%s\",\"weather_kind\":\"%s\",\"rain\":%d,\"test_mode\":\"%s\"}",
             onOff(s.inGame), s.wanted, onOff(s.wanted > 0), s.health, onOff(s.dead), onOff(s.inVehicle), onOff(s.onBike),
             onOff(s.siren), s.speedKmh, onOff(s.inWater), s.hour, s.minute, s.hour, jsonEscape(s.weather).c_str(),
             s.weatherKind.c_str(), s.rain, onOff(s.testMode));
    std::string j = b;
    {
        char e[1536];
        snprintf(e, sizeof e,
                 ",\"fighting\":\"%s\",\"explosion_near\":\"%s\",\"enemies\":%d,\"fires_near\":%d,\"busted\":\"%s\","
                 "\"on_fire\":\"%s\",\"knocked_down\":\"%s\",\"reloading\":\"%s\","
                 "\"engine_health\":%d,\"body_health\":%d,\"airborne\":\"%s\",\"burnout\":\"%s\",\"upside_down\":\"%s\","
                 "\"at_red_light\":\"%s\",\"car_alarm\":\"%s\",\"vehicle_type\":\"%s\","
                 "\"sprinting\":\"%s\",\"jumping\":\"%s\",\"climbing\":\"%s\",\"falling\":\"%s\",\"crouching\":\"%s\","
                 "\"swimming\":\"%s\",\"underwater\":\"%s\",\"parachuting\":\"%s\",\"height\":%d,\"special_ability\":\"%s\","
                 "\"indoors\":\"%s\",\"wind\":%d,\"snow\":%d,\"game_weekday\":\"%s\",\"game_day\":%d,\"game_month\":%d,"
                 "\"cinematic_cam\":\"%s\",\"screen_black\":\"%s\"}",
                 onOff(s.fighting), onOff(s.explosionNear), s.enemies, s.firesNear, onOff(s.busted), onOff(s.onFire),
                 onOff(s.knockedDown), onOff(s.reloading), s.engineHealth, s.bodyHealth, onOff(s.airborne), onOff(s.burnout),
                 onOff(s.upsideDown), onOff(s.atRedLight), onOff(s.carAlarm), s.vehicleType.c_str(), onOff(s.sprinting),
                 onOff(s.jumping), onOff(s.climbing), onOff(s.falling), onOff(s.crouching), onOff(s.swimming),
                 onOff(s.underwater), onOff(s.parachuting), s.heightM, onOff(s.specialAbility), onOff(s.indoors), s.windKmh,
                 s.snow, s.weekday.c_str(), s.day, s.month, onOff(s.cinematicCam), onOff(s.screenBlack));
        j.pop_back();  // the closing brace
        j += e;
    }
    {
        char e[512];
        snprintf(e, sizeof e,
                 ",\"rpm\":%d,\"revs\":%d,\"gear\":\"%s\",\"cash\":%lld,\"bank\":%lld,\"phone_open\":\"%s\","
                 "\"phone_notification\":\"%s\",\"saving\":\"%s\",\"light_effects\":\"%s\",\"paused\":\"OFF\",\"objective\":\"",
                 s.rpm, s.revs, s.gear.c_str(), s.cash, s.bank, onOff(s.phoneOpen), onOff(s.phoneNotification),
                 onOff(s.saving), onOff(g_effectsOn));
        j.pop_back();
        j += e;
        j += jsonEscape(s.objective) + "\"}";
    }
    return j;
}

struct Entity_ {
    const char* component;  // sensor, binary_sensor
    const char* key;        // in the state JSON, and the entity id's end
    const char* name;
    const char* icon;
    const char* extra;      // more discovery fields, or ""
    bool experimental;
    bool (*available)() = nullptr;  // for values of newer ViceHook functions: false leaves the entity out
};
bool haveEngine() { return g_opt.gameFieldGet && g_opt.engine; }
bool haveGears() { return g_opt.gameFieldGet && g_opt.gears; }
bool haveMoney() { return g_opt.moneyGet != nullptr; }
bool havePhoneOpen() { return g_opt.phoneScreenOpen != nullptr; }
bool havePhoneBadge() { return g_opt.phoneHomeStatus != nullptr; }
bool haveSaving() { return g_opt.autosaveRunning != nullptr; }
bool haveObjective() { return g_opt.hudObjectiveGet != nullptr; }
bool havePaused() { return g_opt.unloadHandlerRegister != nullptr; }  // the pause watch needs it (see watchThread)
const Entity_ kEntities[] = {
    {"binary_sensor", "in_game", "In game", "mdi:gamepad-variant", "", false},
    {"sensor", "wanted_level", "Wanted level", "mdi:star", ",\"state_class\":\"measurement\"", false},
    {"binary_sensor", "wanted", "Wanted", "mdi:police-badge", "", false},
    {"sensor", "health", "Health", "mdi:heart", ",\"unit_of_measurement\":\"%\",\"state_class\":\"measurement\"", false},
    {"binary_sensor", "dead", "Wasted", "mdi:skull", "", false},
    {"binary_sensor", "in_vehicle", "In vehicle", "mdi:car", "", false},
    {"sensor", "speed", "Speed", "mdi:speedometer",
     ",\"unit_of_measurement\":\"km/h\",\"device_class\":\"speed\",\"state_class\":\"measurement\"", false},
    {"binary_sensor", "in_water", "In water", "mdi:waves", "", false},
    {"sensor", "game_time", "Game time", "mdi:clock-outline", "", false},
    {"sensor", "game_hour", "Game hour", "mdi:weather-sunset", ",\"state_class\":\"measurement\"", false},
    {"sensor", "weather", "Weather", "mdi:weather-partly-cloudy", "", false},
    {"sensor", "weather_kind", "Weather type", "mdi:weather-cloudy-clock",
     ",\"device_class\":\"enum\",\"options\":[\"clear\",\"cloudy\",\"fog\",\"rain\",\"storm\",\"unknown\"]", false},
    {"sensor", "rain", "Rain", "mdi:weather-rainy", ",\"unit_of_measurement\":\"%\",\"state_class\":\"measurement\"", false},
    {"binary_sensor", "test_mode", "Test mode", "mdi:test-tube", ",\"entity_category\":\"diagnostic\"", false},
    {"binary_sensor", "on_bike", "On a bike", "mdi:motorbike", "", true},
    {"binary_sensor", "siren", "Siren on", "mdi:car-emergency", "", true},
    // Fighting and danger.
    {"binary_sensor", "fighting", "In a fight", "mdi:sword-cross", "", false},
    {"binary_sensor", "explosion_near", "Explosion nearby", "mdi:bomb", "", false},
    {"sensor", "enemies", "Enemies fighting you", "mdi:account-group", ",\"state_class\":\"measurement\"", false},
    {"sensor", "fires_near", "Fires nearby", "mdi:fire", ",\"state_class\":\"measurement\"", false},
    {"binary_sensor", "busted", "Busted", "mdi:handcuffs", "", true},
    {"binary_sensor", "on_fire", "On fire", "mdi:fire-alert", "", false},
    {"binary_sensor", "knocked_down", "Knocked down", "mdi:human-handsdown", "", false},
    {"binary_sensor", "reloading", "Reloading", "mdi:reload", "", false},
    // Driving.
    {"sensor", "engine_health", "Engine health", "mdi:engine", ",\"unit_of_measurement\":\"%\",\"state_class\":\"measurement\"", false},
    {"sensor", "body_health", "Body health", "mdi:car-wrench", ",\"unit_of_measurement\":\"%\",\"state_class\":\"measurement\"", false},
    {"binary_sensor", "airborne", "Vehicle in the air", "mdi:car-lifted-pickup", "", false},
    {"binary_sensor", "burnout", "Burnout", "mdi:tire", "", false},
    {"binary_sensor", "upside_down", "Upside down", "mdi:rotate-3d-variant", "", false},
    {"binary_sensor", "at_red_light", "At a red light", "mdi:traffic-light", "", true},
    {"binary_sensor", "car_alarm", "Car alarm", "mdi:car-key", "", true},
    {"sensor", "vehicle_type", "Vehicle type", "mdi:car-info",
     ",\"device_class\":\"enum\",\"options\":[\"none\",\"car\",\"bike\",\"boat\",\"train\"]", false},
    // The character.
    {"binary_sensor", "sprinting", "Sprinting", "mdi:run-fast", "", false},
    {"binary_sensor", "jumping", "Jumping", "mdi:human-handsup", "", false},
    {"binary_sensor", "climbing", "Climbing", "mdi:stairs-up", "", false},
    {"binary_sensor", "falling", "Falling", "mdi:arrow-down-bold", "", false},
    {"binary_sensor", "crouching", "Crouching", "mdi:human-male-height-variant", "", true},
    {"binary_sensor", "swimming", "Swimming", "mdi:swim", "", false},
    {"binary_sensor", "underwater", "Underwater", "mdi:diving-scuba", "", false},
    {"binary_sensor", "parachuting", "Parachuting", "mdi:parachute", "", false},
    {"sensor", "height", "Height above ground", "mdi:arrow-expand-vertical",
     ",\"unit_of_measurement\":\"m\",\"device_class\":\"distance\",\"state_class\":\"measurement\"", false},
    {"binary_sensor", "special_ability", "Special ability", "mdi:lightning-bolt", "", false},
    // World and screen.
    {"binary_sensor", "indoors", "Indoors", "mdi:home", "", false},
    {"sensor", "wind", "Wind", "mdi:weather-windy",
     ",\"unit_of_measurement\":\"km/h\",\"device_class\":\"wind_speed\",\"state_class\":\"measurement\"", false},
    {"sensor", "snow", "Snow", "mdi:snowflake", ",\"unit_of_measurement\":\"%\",\"state_class\":\"measurement\"", false},
    {"sensor", "game_weekday", "Game weekday", "mdi:calendar-week",
     ",\"device_class\":\"enum\",\"options\":[\"monday\",\"tuesday\",\"wednesday\",\"thursday\",\"friday\",\"saturday\",\"sunday\",\"unknown\"]", false},
    {"sensor", "game_day", "Game day of the month", "mdi:calendar", "", false},
    {"sensor", "game_month", "Game month", "mdi:calendar-month", "", false},
    {"binary_sensor", "cinematic_cam", "Cinematic camera", "mdi:movie-open", "", false},
    {"binary_sensor", "screen_black", "Screen black or switching", "mdi:television-off", "", false},
    // From newer ViceHook builds (left out on older ones).
    {"sensor", "rpm", "Engine RPM", "mdi:gauge", ",\"unit_of_measurement\":\"rpm\",\"state_class\":\"measurement\"", false, haveEngine},
    {"sensor", "revs", "Revs", "mdi:gauge-full", ",\"unit_of_measurement\":\"%\",\"state_class\":\"measurement\"", false, haveEngine},
    {"sensor", "gear", "Gear", "mdi:car-shift-pattern", "", false, haveGears},
    {"sensor", "cash", "Cash", "mdi:cash", ",\"unit_of_measurement\":\"$\",\"state_class\":\"measurement\"", false, haveMoney},
    {"sensor", "bank", "Bank", "mdi:bank", ",\"unit_of_measurement\":\"$\",\"state_class\":\"measurement\"", false, haveMoney},
    {"binary_sensor", "phone_open", "Phone open", "mdi:cellphone", "", false, havePhoneOpen},
    {"binary_sensor", "phone_notification", "Phone notification", "mdi:message-badge", "", false, havePhoneBadge},
    {"binary_sensor", "saving", "Saving", "mdi:content-save", "", false, haveSaving},
    {"sensor", "objective", "Objective", "mdi:flag-checkered", "", false, haveObjective},
    {"binary_sensor", "paused", "Paused", "mdi:pause-circle", "", false, havePaused},
    {"switch", "light_effects", "Light effects", "mdi:lightbulb-auto", "", false},
};

std::string stateTopic() { return g_cfg.topic + "/state"; }
std::string statusTopic() { return g_cfg.topic + "/status"; }
std::string commandTopic(const char* key) { return g_cfg.topic + "/" + key + "/set"; }  // a switch's: Home Assistant sends ON/OFF

void publishDiscovery() {
    const std::string dev = "{\"identifiers\":[\"" + g_cfg.topic + "\"],\"name\":\"" + jsonEscape(g_cfg.deviceName) +
                            "\",\"manufacturer\":\"ViceHA\",\"model\":\"GTA VI game state\",\"sw_version\":\"" +
                            kVersion + "\"}";
    for (const auto& e : kEntities) {
        const std::string topic =
            g_cfg.discoveryPrefix + "/" + e.component + "/" + g_cfg.topic + "/" + e.key + "/config";
        if ((e.experimental && !g_cfg.experimental) || (e.available && !e.available())) {
            g_client->publish(topic, "", true);  // an empty retained config removes the entity
            continue;
        }
        std::string j = "{\"name\":\"" + std::string(e.name) + "\",\"unique_id\":\"" + g_cfg.topic + "_" + e.key +
                        "\",\"default_entity_id\":\"" + e.component + "." + g_cfg.topic + "_" + e.key +
                        "\",\"state_topic\":\"" + stateTopic() + "\",\"value_template\":\"{{ value_json." + e.key +
                        " }}\",\"availability_topic\":\"" + statusTopic() + "\",\"icon\":\"" + e.icon + "\"" + e.extra +
                        (std::string(e.component) == "switch" ? ",\"command_topic\":\"" + commandTopic(e.key) + "\"" : "") +
                        ",\"device\":" + dev + "}";
        g_client->publish(topic, j, true);
    }
}

// ---- is a newer ViceHA out? ------------------------------------------------------------------------------------------
// Once per game start (unless check_updates=0) a thread asks GitHub for the newest release's version number, and the
// blueprints' newest versions (below). Nothing is downloaded or installed: the game shows a note, the debug menu and Home Assistant (an update entity) show it, and
// ViceHA Setup does the updating.
std::atomic<bool> g_checkDone{false};
char g_latest[24] = "";  // written by the thread before g_checkDone

int versionCompare(const char* a, const char* b) {
    int x[3] = {}, y[3] = {};
    sscanf(a, "%d.%d.%d", &x[0], &x[1], &x[2]);
    sscanf(b, "%d.%d.%d", &y[0], &y[1], &y[2]);
    for (int i = 0; i < 3; ++i)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
bool newerOut() { return g_checkDone && g_latest[0] && versionCompare(g_latest, kVersion) > 0; }

// GET https://<host><path>: the body on 200, else "". Up to 512 KB.
std::string httpsGet(const wchar_t* host, const wchar_t* path, const wchar_t* headers) {
    std::string body;
    if (HINTERNET s = WinHttpOpen(L"ViceHA-plugin", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                  WINHTTP_NO_PROXY_BYPASS, 0)) {
        WinHttpSetTimeouts(s, 5000, 5000, 5000, 10000);
        if (HINTERNET c = WinHttpConnect(s, host, INTERNET_DEFAULT_HTTPS_PORT, 0)) {
            if (HINTERNET r = WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                 WINHTTP_FLAG_SECURE)) {
                if (WinHttpSendRequest(r, headers, headers ? DWORD(-1) : 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(r, nullptr)) {
                    DWORD code = 0, len = sizeof code;
                    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                        &code, &len, WINHTTP_NO_HEADER_INDEX);
                    char buf[8192];
                    DWORD got = 0;
                    while (code == 200 && body.size() < 512 * 1024 && WinHttpReadData(r, buf, sizeof buf, &got) && got)
                        body.append(buf, got);
                }
                WinHttpCloseHandle(r);
            }
            WinHttpCloseHandle(c);
        }
        WinHttpCloseHandle(s);
    }
    return body;
}

// ---- are the blueprints in use up to date? ---------------------------------------------------------------------------
// Once per game start ViceHA sends "hello" on viceha/blueprints/hello. Every switched-on automation made from a ViceHA
// blueprint (version 2 or newer) answers on viceha/blueprints/version with its blueprint's name and version. The newest
// versions are in blueprints/versions.txt on GitHub (read with the update check). A blueprint in use that is older is
// named in a note in game and in the debug menu; re-importing it in Home Assistant is the update.
constexpr const char* kBlueprintHello = "viceha/blueprints/hello";
constexpr const char* kBlueprintVersion = "viceha/blueprints/version";
constexpr uint64_t kBlueprintWaitMs = 20000;  // how long answers are collected after the hello

struct Blueprint {
    std::string key, name;
    int latest = 0;  // from GitHub; 0: not in the list
    int used = 0;    // the highest version an automation answered with; 0: no answer
};
std::vector<Blueprint> g_blueprints;  // the list from GitHub: written by the thread before g_checkDone
uint64_t g_helloAt = 0;               // when the hello went out (0: not yet)
bool g_blueprintsSaid = false;

// versions.txt: "<file name> <version> <name>" a line; # starts a comment.
std::vector<Blueprint> parseBlueprintList(const std::string& text) {
    std::vector<Blueprint> list;
    size_t at = 0;
    while (at < text.size() && list.size() < 64) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        char key[48] = "";
        int version = 0, used = 0;
        if (sscanf(line.c_str(), "%47[a-z0-9_] %d %n", key, &version, &used) < 2 || version <= 0 || !used) continue;
        list.push_back({key, line.substr(size_t(used)).substr(0, 60), version, 0});
    }
    return list;
}

// An automation's answer: {"blueprint": "lights", "version": 2}. Only known names count.
void onBlueprintAnswer(const std::string& payload) {
    const size_t b = payload.find("\"blueprint\""), v = payload.find("\"version\"");
    if (b == std::string::npos || v == std::string::npos) return;
    const size_t q1 = payload.find('"', payload.find(':', b) + 1), q2 = payload.find('"', q1 + 1);
    if (q1 == std::string::npos || q2 == std::string::npos) return;
    const std::string key = payload.substr(q1 + 1, q2 - q1 - 1);
    const int version = atoi(payload.c_str() + payload.find(':', v) + 1);
    if (!g_checkDone || version <= 0) return;  // the list is read before the hello goes out
    for (auto& bp : g_blueprints)
        if (bp.key == key) bp.used = std::max(bp.used, version);
}

std::string outdatedBlueprints() {
    std::string names;
    for (const auto& bp : g_blueprints)
        if (bp.used && bp.used < bp.latest) names += (names.empty() ? "" : ", ") + bp.name;
    return names;
}

DWORD WINAPI checkThread(void* self) {
#ifdef VICEHA_OFFLINE_TEST  // offline test builds only: no network, the blueprint list from a local file
    {
        std::string text;
        if (FILE* f = fopen(getenv("VICEHA_TEST_BLUEPRINTS") ? getenv("VICEHA_TEST_BLUEPRINTS") : "", "rb")) {
            char buf[4096];
            for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
            fclose(f);
        }
        g_blueprints = parseBlueprintList(text);
        if (const char* v = getenv("VICEHA_TEST_LATEST")) snprintf(g_latest, sizeof g_latest, "%s", v);
        g_checkDone = true;
        FreeLibraryAndExitThread(HMODULE(self), 0);
    }
#endif
    const std::string body =
        httpsGet(L"api.github.com", L"/repos/dekiller82/ViceHA/releases/latest", L"Accept: application/vnd.github+json");
    // "tag_name": "v1.2.3": only digits and dots are taken.
    const size_t k = body.find("\"tag_name\"");
    if (k != std::string::npos) {
        size_t q = body.find('"', body.find(':', k) + 1);
        if (q != std::string::npos && body.compare(q + 1, 1, "v") == 0) ++q;
        std::string v;
        for (size_t i = q + 1; q != std::string::npos && i < body.size() && v.size() < 20; ++i) {
            if (!isdigit(uint8_t(body[i])) && body[i] != '.') break;
            v += body[i];
        }
        if (std::count(v.begin(), v.end(), '.') == 2) memcpy(g_latest, v.c_str(), v.size() + 1);
    }
    g_blueprints = parseBlueprintList(
        httpsGet(L"raw.githubusercontent.com", L"/dekiller82/ViceHA/main/blueprints/versions.txt", nullptr));
    g_checkDone = true;
    FreeLibraryAndExitThread(HMODULE(self), 0);  // the reference taken in startCheck: a plugin reload waits for us
}

void startCheck() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&checkThread), &self)) return;
    if (HANDLE t = CreateThread(nullptr, 0, checkThread, self, 0, nullptr)) CloseHandle(t);
    else FreeLibrary(self);
}

std::string updateTopic() { return g_cfg.topic + "/update"; }

// The update entity: Home Assistant lists it under Settings > Updates when a newer ViceHA is out.
void publishUpdate() {
    if (!g_client || !g_client->connected()) return;
    const std::string topic = g_cfg.discoveryPrefix + "/update/" + g_cfg.topic + "/viceha/config";
    if (!g_cfg.checkUpdates) {
        g_client->publish(topic, "", true);
        return;
    }
    const std::string dev = "{\"identifiers\":[\"" + g_cfg.topic + "\"],\"name\":\"" + jsonEscape(g_cfg.deviceName) + "\"}";
    g_client->publish(topic,
                      "{\"name\":\"ViceHA\",\"unique_id\":\"" + g_cfg.topic + "_viceha_update\",\"default_entity_id\":\"update." +
                          g_cfg.topic + "_viceha\",\"state_topic\":\"" + updateTopic() +
                          "\",\"title\":\"ViceHA\",\"release_url\":\"https://github.com/dekiller82/ViceHA/releases/latest\","
                          "\"entity_picture\":\"https://brands.home-assistant.io/_/mqtt/icon.png\",\"device\":" + dev + "}",
                      true);
    if (g_checkDone && g_latest[0])
        g_client->publish(updateTopic(),
                          std::string("{\"installed_version\":\"") + kVersion + "\",\"latest_version\":\"" + g_latest + "\"}", true);
}

std::string g_lastSent;
uint64_t g_lastPublish = 0;
bool g_everConnected = false, g_failShown = false;
uint64_t g_failingSince = 0;

// ---- the debug menu (F8 unless changed) --------------------------------------------------------------------------
// Shows what the game reads and what Home Assistant gets, and lets you send made-up values ("test mode") so an
// automation can be tried without playing for it: set 3 stars here and the police lights should start.
struct Debug {
    bool open = false;
    int sel = 0;
    bool test = false;      // send the values below instead of the game's
    GameState fake;
    std::vector<DWORD> keys;  // pressed since the last frame (the handler runs on the script thread too)
    uint64_t sentCount = 0;
    std::string lastNote;
    uint64_t noteUntil = 0;
};
Debug g_dbg;

const char* kKinds[] = {"clear", "cloudy", "fog", "rain", "storm"};
const char* kKindLabels[] = {"Clear", "Cloudy", "Fog", "Rain", "Thunderstorm"};
int kindIndex(const std::string& k) {
    for (int i = 0; i < 5; ++i)
        if (k == kKinds[i]) return i;
    return 0;
}

enum RowKind { Toggle, Number, Choice, Action };
struct Row {
    const char* label;
    RowKind kind;
    int min, max, step;
};
enum RowId { RTest, RWanted, RHealth, RDead, RVehicle, RSpeed, RWater, RHour, RWeather, RRain, RCopy, RDiscovery, RReconnect, RCount };
const Row kRows[RCount] = {
    {"Test mode", Toggle, 0, 1, 1},
    {"Wanted level", Number, 0, 6, 1},
    {"Health", Number, 0, 100, 5},
    {"Wasted", Toggle, 0, 1, 1},
    {"In vehicle", Toggle, 0, 1, 1},
    {"Speed", Number, 0, 300, 10},
    {"In water", Toggle, 0, 1, 1},
    {"Game hour", Number, 0, 23, 1},
    {"Weather type", Choice, 0, 4, 1},
    {"Rain", Number, 0, 100, 10},
    {"Copy the game's values here", Action, 0, 0, 0},
    {"Send the device to Home Assistant again", Action, 0, 0, 0},
    {"Reconnect to MQTT", Action, 0, 0, 0},
};

void note(const std::string& s) {
    g_dbg.lastNote = s;
    g_dbg.noteUntil = GetTickCount64() + 2500;
}

int* intField(GameState& f, int row) {
    switch (row) {
    case RWanted: return &f.wanted;
    case RHealth: return &f.health;
    case RSpeed: return &f.speedKmh;
    case RHour: return &f.hour;
    case RRain: return &f.rain;
    default: return nullptr;
    }
}
bool* boolField(GameState& f, int row) {
    switch (row) {
    case RDead: return &f.dead;
    case RVehicle: return &f.inVehicle;
    case RWater: return &f.inWater;
    default: return nullptr;
    }
}

void setKind(GameState& f, int k) {
    f.weatherKind = kKinds[k];
    f.weather = std::string("Test: ") + kKindLabels[k];
}

void changeRow(int row, int dir, const GameState& live) {
    GameState& f = g_dbg.fake;
    // The first time test values are used, they start as the game's.
    if (!f.inGame && row < RCopy) {
        f = live;
        f.inGame = true;
        setKind(f, kindIndex(live.weatherKind));
    }
    switch (row) {
    case RTest:
        g_dbg.test = !g_dbg.test;
        note(g_dbg.test ? "Test mode on: Home Assistant now gets the values below" : "Test mode off: back to the game's values");
        return;
    case RWeather: setKind(f, (kindIndex(f.weatherKind) + 5 + dir) % 5); break;
    case RCopy:
        f = live;
        f.inGame = true;
        setKind(f, kindIndex(live.weatherKind));
        note("Copied the game's values");
        return;
    case RDiscovery:
        if (g_client->connected()) {
            publishDiscovery();
            g_lastSent.clear();
            note("Sent the device again");
        } else {
            note("Not connected to MQTT");
        }
        return;
    case RReconnect:
        g_client->reconnect();
        note("Reconnecting...");
        return;
    default:
        if (int* v = intField(f, row)) {
            const Row& r = kRows[row];
            *v = std::clamp(*v + dir * r.step, r.min, r.max);
        } else if (bool* b = boolField(f, row)) {
            *b = !*b;
        }
    }
    if (!g_dbg.test) {  // changing a value switches test mode on, so it does something
        g_dbg.test = true;
        note("Test mode on: Home Assistant now gets the values below");
    }
    if (f.dead) f.health = 0;
}

void onKey(DWORD key, WORD, BYTE, BOOL, BOOL alt, BOOL wasDown, BOOL isUp) {
    if (isUp || alt) return;
    if (key == DWORD(g_cfg.debugKey)) {
        if (!wasDown) g_dbg.open = !g_dbg.open;
        return;
    }
    if (g_dbg.open) g_dbg.keys.push_back(key);
}

void runDebugKeys(const GameState& live) {
    std::vector<DWORD> keys;
    keys.swap(g_dbg.keys);
    for (DWORD k : keys) {
        switch (k) {
        case VK_UP:
        case VK_GAMEPAD_DPAD_UP: g_dbg.sel = (g_dbg.sel + RCount - 1) % RCount; break;
        case VK_DOWN:
        case VK_GAMEPAD_DPAD_DOWN: g_dbg.sel = (g_dbg.sel + 1) % RCount; break;
        case VK_LEFT:
        case VK_GAMEPAD_DPAD_LEFT:
            if (kRows[g_dbg.sel].kind != Action) changeRow(g_dbg.sel, -1, live);
            break;
        case VK_RIGHT:
        case VK_GAMEPAD_DPAD_RIGHT:
            if (kRows[g_dbg.sel].kind != Action) changeRow(g_dbg.sel, +1, live);
            break;
        case VK_RETURN:
        case VK_SPACE:
        case VK_GAMEPAD_A: changeRow(g_dbg.sel, +1, live); break;
        case VK_ESCAPE:
        case VK_BACK:
        case VK_GAMEPAD_B: g_dbg.open = false; break;
        }
    }
}

std::string rowValue(int row) {
    GameState& f = g_dbg.fake;
    char b[64];
    switch (row) {
    case RTest: return g_dbg.test ? "ON" : "off";
    case RHealth: snprintf(b, sizeof b, "%d %%", f.health); return b;
    case RSpeed: snprintf(b, sizeof b, "%d km/h", f.speedKmh); return b;
    case RHour: snprintf(b, sizeof b, "%02d:00", f.hour); return b;
    case RRain: snprintf(b, sizeof b, "%d %%", f.rain); return b;
    case RWeather: return kKindLabels[kindIndex(f.weatherKind)];
    case RWanted: {
        std::string st;
        for (int i = 0; i < 6; ++i) st += i < f.wanted ? "*" : ".";
        return st + "  " + std::to_string(f.wanted);
    }
    default:
        if (bool* v = boolField(f, row)) return *v ? "yes" : "no";
        return "";
    }
}

void drawDebug(const GameState& live, const GameState& sent) {
    blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV);
    const float x = 0.70f, w = 0.28f, top = 0.12f, rowH = 0.030f, text = 0.020f;
    const uint32_t bg = 0x0E1116E6, accent = 0x18BCF2FF, dim = 0x9AA4B2FF, white = 0xF2F5F8FF, warn = 0xFFB020FF;
    const float h = 0.075f + rowH * RCount + 0.135f + 0.088f;
    drawRect(x, top, w, h, bg);
    drawRect(x, top, w, 0.045f, accent);
    drawText("ViceHA debug", x + 0.012f, top + 0.010f, 0.024f, 0x0E1116FF, 0);
    char ver[64];
    if (newerOut()) snprintf(ver, sizeof ver, "v%s  -  %s is out: run ViceHA Setup", kVersion, g_latest);
    else snprintf(ver, sizeof ver, "v%s", kVersion);
    drawText(ver, x + w - 0.012f, top + 0.014f, 0.016f, newerOut() ? 0x7A1E00FF : 0x0E1116FF, 2);
    // MQTT line.
    std::string mq = g_client->connected() ? "MQTT: connected to " + g_cfg.host
                                           : "MQTT: " + std::string(mqtt::statusName(g_client->status())) +
                                                 (g_client->lastError().empty() ? "" : " - " + g_client->lastError());
    drawText(mq.c_str(), x + 0.012f, top + 0.052f, 0.016f, g_client->connected() ? 0x5BD68AFF : warn, 0);
    float y = top + 0.075f;
    for (int i = 0; i < RCount; ++i) {
        const bool on = i == g_dbg.sel;
        if (i == RCopy) drawRect(x + 0.012f, y - 0.002f, w - 0.024f, 0.0015f, 0x2A313BFF);
        if (on) drawRect(x + 0.006f, y, w - 0.012f, rowH, 0x18BCF240);
        const bool greyed = i > RTest && i < RCopy && !g_dbg.test;
        const uint32_t c = greyed ? dim : white;
        drawText(kRows[i].label, x + 0.014f, y + 0.005f, text, i == RTest && g_dbg.test ? accent : c, 0);
        std::string v = rowValue(i);
        if (!v.empty()) {
            if (on && kRows[i].kind != Action) v = "< " + v + " >";
            drawText(v.c_str(), x + w - 0.014f, y + 0.005f, text, i == RTest && g_dbg.test ? warn : c, 2);
        }
        y += rowH;
    }
    // What the game says, and what was sent.
    y += 0.010f;
    char line[256];
    snprintf(line, sizeof line, "Game: %s, %d star%s, health %d%%, %s, %d km/h", live.inGame ? "in game" : "not in game",
             live.wanted, live.wanted == 1 ? "" : "s", live.health, live.dead ? "WASTED" : (live.inVehicle ? "in a vehicle" : "on foot"),
             live.speedKmh);
    drawText(line, x + 0.012f, y, 0.015f, dim, 0);
    y += 0.022f;
    snprintf(line, sizeof line, "Game: %02d:%02d, %s (%s), rain %d%%%s", live.hour, live.minute, live.weather.c_str(),
             live.weatherKind.c_str(), live.rain, live.inWater ? ", in water" : "");
    drawText(line, x + 0.012f, y, 0.015f, dim, 0);
    y += 0.022f;
    {  // which of the newer values are on now: to see which ones this game answers
        std::string on;
        const std::pair<bool, const char*> flags[] = {
            {live.fighting, "fight"}, {live.explosionNear, "explosion"}, {live.busted, "busted"}, {live.onFire, "on fire"},
            {live.knockedDown, "down"}, {live.reloading, "reload"}, {live.airborne, "air"}, {live.burnout, "burnout"},
            {live.upsideDown, "upside down"}, {live.atRedLight, "red light"}, {live.carAlarm, "alarm"},
            {live.sprinting, "sprint"}, {live.jumping, "jump"}, {live.climbing, "climb"}, {live.falling, "fall"},
            {live.crouching, "crouch"}, {live.swimming, "swim"}, {live.underwater, "underwater"},
            {live.parachuting, "parachute"}, {live.specialAbility, "ability"}, {live.indoors, "indoors"},
            {live.cinematicCam, "cinematic"}, {live.screenBlack, "black screen"}};
        for (const auto& f : flags)
            if (f.first) on += std::string(on.empty() ? "" : ", ") + f.second;
        snprintf(line, sizeof line, "Extra: %s", on.empty() ? "nothing on" : on.c_str());
        drawText(line, x + 0.012f, y, 0.015f, dim, 0);
        y += 0.022f;
        snprintf(line, sizeof line, "Extra: %s, engine %d%%, body %d%%, %d m up", live.vehicleType.c_str(),
                 live.engineHealth, live.bodyHealth, live.heightM);
        drawText(line, x + 0.012f, y, 0.015f, dim, 0);
        y += 0.022f;
        snprintf(line, sizeof line, "Extra: %d enemies, %d fires, wind %d km/h, %s %d/%d", live.enemies, live.firesNear,
                 live.windKmh, live.weekday.c_str(), live.day, live.month);
        drawText(line, x + 0.012f, y, 0.015f, dim, 0);
        y += 0.022f;
    }
    {
        std::string bp;
        if (!g_cfg.checkUpdates) bp = "Blueprints: not checked (check_updates=0)";
        else if (!g_helloAt) bp = "Blueprints: not asked yet";
        else if (!g_blueprintsSaid) bp = "Blueprints: waiting for answers...";
        else if (const std::string old = outdatedBlueprints(); !old.empty()) bp = "Blueprints: update " + old;
        else {
            int n = 0;
            for (const auto& b : g_blueprints) n += b.used ? 1 : 0;
            bp = n ? "Blueprints: " + std::to_string(n) + " in use, all up to date" : "Blueprints: none answered";
        }
        if (bp.size() > 70) bp = bp.substr(0, 67) + "...";
        drawText(bp.c_str(), x + 0.012f, y, 0.015f, bp.find("update ") != std::string::npos ? warn : dim, 0);
        y += 0.022f;
    }
    snprintf(line, sizeof line, "Sent to Home Assistant: %llu update%s, now %s values", (unsigned long long)g_dbg.sentCount,
             g_dbg.sentCount == 1 ? "" : "s", sent.testMode ? "TEST" : "game");
    drawText(line, x + 0.012f, y, 0.015f, sent.testMode ? warn : dim, 0);
    y += 0.026f;
    const char* help = "Up/Down choose   Left/Right change   Enter do   Esc close";
    if (GetTickCount64() < g_dbg.noteUntil) drawText(g_dbg.lastNote.c_str(), x + 0.012f, y, 0.016f, accent, 0);
    else drawText(help, x + 0.012f, y, 0.014f, dim, 0);
}

// ---- ViceHA's rows in the game's pause menu (ViceHook 0.28.1 or newer) ----------------------------------------------
// Picking a row opens the game's own page: the row's label as its heading and one paragraph of plain text (no line
// breaks, colours or pictures: that's all ViceHook's pause rows give). Row 1, "ViceHA", is the status and what to do
// about a problem; its label says a problem too, so it shows in the list without opening it. Row 2 turns the light
// effects off and on. A page's text is set when the row is put in, so a change puts the row in again (it keeps its
// place: ViceHook gives a row the first free one).
struct MenuRow {
    int id = 0;
    std::string label, text;
};
std::mutex g_rowLock;
MenuRow g_rows[2];
std::string oneLine(std::string t, size_t max) {
    for (char& c : t)
        if (uint8_t(c) < 0x20) c = ' ';  // no control characters
    if (t.size() > max) t.resize(max);
    return t;
}
void setRow(int i, const std::string& label, const std::string& text, PauseRowFn fn) {
    if (!g_opt.pauseRowAdd || !g_opt.pauseRowRemove) return;
    const std::string l = oneLine(label, 100), t = oneLine(text, 500);
    std::lock_guard<std::mutex> lock(g_rowLock);
    MenuRow& r = g_rows[i];
    if (r.id && l == r.label && t == r.text) return;
    if (r.id) g_opt.pauseRowRemove(r.id);
    r.id = g_opt.pauseRowAdd(l.c_str(), t.c_str(), fn, nullptr);
    r.label = l, r.text = t;
}
void statusPicked(int, void*) {}  // the page is all it does

std::string hostPort() { return g_cfg.host + ":" + std::to_string(g_cfg.port); }
bool connectedNow() { return g_client && g_client->connected(); }

// The Light effects blueprint listens to the switch from this version on.
constexpr int kLightsSwitchSince = 3;
bool lightsBlueprintOld() {
    for (const auto& bp : g_blueprints)
        if (bp.key == "lights" && bp.used && bp.used < kLightsSwitchSince) return true;
    return false;
}

// Row 2. Its page is what picking it just did, so the text is written for the state after the pick.
std::string effectsLabel() { return g_effectsOn ? "Light effects: on" : "Light effects: off"; }
std::string effectsText(bool on) {
    std::string t = on ? "Light effects are on again. Your lights follow the game as soon as you close the pause menu."
                                : "Light effects are off. Your lights go back to how they were before the game, and the game "
                                  "leaves them alone until you pick this again.";
    t += " Home Assistant has this switch too: Light effects, on your " + g_cfg.deviceName + " device.";
    if (!connectedNow()) t += " Home Assistant isn't connected right now: it gets this when ViceHA connects.";
    if (g_blueprintsSaid && lightsBlueprintOld())
        t += " Your Light effects blueprint is too old to listen: re-import it in Home Assistant (Settings > Automations > Blueprints).";
    return t;
}
void setEffects(bool on);
void effectsPicked(int, void*) { setEffects(!g_effectsOn); }  // on the game's UI thread, the pause menu open
void effectsRow() {
    // The text is for after the next pick, so it's written for the other state.
    setRow(1, effectsLabel(), effectsText(!g_effectsOn), effectsPicked);
}
void setEffects(bool on) {
    if (g_effectsOn == on) return;
    g_effectsOn = on;
    g_effectsDirty = true;
    WritePrivateProfileStringW(L"game", L"light_effects", on ? L"1" : L"0", g_iniPath.c_str());
    log(std::string("light effects ") + (on ? "on" : "off"));
    effectsRow();
}

// Row 1.
std::string statusLabel() {
    if (g_cfg.host.empty() || (!connectedNow() && g_failingSince)) return "ViceHA: not connected";
    if (newerOut()) return "ViceHA: update out";
    return "ViceHA";
}
std::string statusText() {
    std::string t;
    if (g_cfg.host.empty()) {
        t = "No Home Assistant set up yet, so your lights don't follow the game. Run ViceHA Setup and fill in your MQTT login.";
    } else if (connectedNow()) {
        t = "Connected to Home Assistant (" + hostPort() + "): your lights follow the game.";
        t += g_effectsOn ? " Light effects are on." : " Light effects are off: the row below turns them back on.";
    } else if (g_failingSince) {
        std::string why = g_client ? g_client->lastError() : std::string();
        t = "Can't reach Home Assistant at " + hostPort() + (why.empty() ? "" : " (" + why + ")") +
            ", so your lights don't follow the game. ViceHA keeps trying. Check that Home Assistant and its Mosquitto broker "
            "app are running, or fix the address and login in ViceHA Setup.";
    } else {
        t = "Connecting to Home Assistant at " + hostPort() + "...";
    }
    if (newerOut()) t += std::string(" ViceHA ") + g_latest + " is out (you have " + kVersion + "): run ViceHA Setup to update.";
    if (g_blueprintsSaid) {
        const std::string old = outdatedBlueprints();
        std::string used;
        for (const auto& bp : g_blueprints)
            if (bp.used) used += (used.empty() ? "" : ", ") + bp.name;
        if (!old.empty()) t += " New version of your blueprint: " + old + ". Re-import it in Home Assistant (Settings > Automations > Blueprints).";
        else if (!used.empty()) t += " Blueprints up to date: " + used + ".";
    }
    if (g_cfg.experimental) t += " Experimental values are on.";
    t += " Press F" + std::to_string(g_cfg.debugKey - VK_F1 + 1) + " in game for ViceHA's debug menu: try any value on your lights without playing.";
    if (!newerOut()) t += std::string(" ViceHA ") + kVersion + ".";
    return t;
}
void updateRows() {
    setRow(0, statusLabel(), statusText(), statusPicked);
    effectsRow();
}

// Puts KEY's text value in a state JSON (for the watch thread, which sends the last state again).
void setField(std::string& j, const char* key, const char* value) {
    const std::string k = std::string("\"") + key + "\":\"";
    const size_t at = j.find(k);
    if (at == std::string::npos) return;
    const size_t from = at + k.size(), to = j.find('"', from);
    if (to != std::string::npos) j.replace(from, to - from, value);
}

// ---- the pause watch -------------------------------------------------------------------------------------------------
// The game's pause menu holds every plugin script, ViceHA's too, so while it is open nothing above runs: no values, and
// no MQTT pings (after about 45 s the broker would take the game for closed). A thread of its own notices that the
// script stopped ticking, says "paused" once, and keeps the connection alive until the script runs again. g_net keeps the
// thread and the script off the MQTT client at the same time. Needs unloadHandlerRegister (ViceHook 0.10.0): the thread
// must end before a plugin reload unloads ViceHA.
std::recursive_mutex g_net;
std::atomic<uint64_t> g_lastTick{0};
std::atomic<bool> g_stopWatch{false};
bool g_pausedSent = false;  // under g_net
std::string g_lastJson;     // the last state the script made, under g_net
constexpr uint64_t kPauseAfterMs = 1500;

DWORD WINAPI watchThread(void* self) {
    while (!g_stopWatch) {
        Sleep(250);
        const uint64_t t = g_lastTick;
        if (!t || GetTickCount64() - t < kPauseAfterMs || g_stopWatch) continue;
        std::lock_guard<std::recursive_mutex> lock(g_net);
        const uint64_t now = GetTickCount64();
        if (now - g_lastTick < kPauseAfterMs) continue;  // the script ran again meanwhile
        g_client->poll(now);
        const bool dirty = g_effectsDirty;
        if ((!g_pausedSent || dirty) && g_client->connected() && !g_lastJson.empty()) {
            setField(g_lastJson, "light_effects", onOff(g_effectsOn));
            std::string j = g_lastJson;
            setField(j, "paused", "ON");
            if (g_client->publish(stateTopic(), j, true)) {
                g_pausedSent = true;
                g_lastSent = j;
                if (dirty) g_effectsDirty = false;
            }
        }
    }
    FreeLibraryAndExitThread(HMODULE(self), 0);
}
void stopWatch() { g_stopWatch = true; }  // before a reload; the thread ends within 250 ms, then lets the DLL go
void startWatch() {
    if (!g_opt.unloadHandlerRegister) return;
    HMODULE self = nullptr;  // the thread keeps ViceHA loaded until it has ended
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&watchThread), &self)) return;
    g_opt.unloadHandlerRegister(g_module, stopWatch);
    if (HANDLE t = CreateThread(nullptr, 0, watchThread, self, 0, nullptr)) CloseHandle(t);
    else FreeLibrary(self);
}

// ---- the script -----------------------------------------------------------------------------------------------------

void setupClient() {
    if (!g_client) g_client = new mqtt::Client();
    char pc[64] = "pc";
    DWORD n = sizeof pc;
    GetComputerNameA(pc, &n);
    mqtt::Options o;
    o.host = g_cfg.host;
    o.port = uint16_t(g_cfg.port);
    o.username = g_cfg.username;
    o.password = g_cfg.password;
    o.clientId = g_cfg.topic + "-" + pc;
    o.willTopic = statusTopic();
    o.willPayload = "offline";
    g_client->onConnected = [] {
        log("connected to " + g_cfg.host + ":" + std::to_string(g_cfg.port));
        if (!g_everConnected) notify("connected to Home Assistant");
        g_everConnected = true;
        g_failShown = false;
        g_failingSince = 0;
        publishDiscovery();
        publishUpdate();
        g_client->publish(statusTopic(), "online", true);
        g_lastSent.clear();  // send the state again
    };
    g_client->onLost = [](const std::string& why) {
        log(why);
        if (!g_failingSince) g_failingSince = GetTickCount64();
    };
    g_client->onMessage = [](const std::string& topic, const std::string& payload) {
        // Home Assistant restarted: it asks every device to say itself again.
        if (topic == kBlueprintVersion) {
            onBlueprintAnswer(payload);
            return;
        }
        if (topic == commandTopic("light_effects")) {
            if (payload == "ON" || payload == "OFF") setEffects(payload == "ON");
            return;
        }
        if (topic == g_cfg.discoveryPrefix + "/status" && payload == "online") {
            publishDiscovery();
            g_client->publish(statusTopic(), "online", true);
            g_lastSent.clear();
        }
    };
    g_client->subscribe(g_cfg.discoveryPrefix + "/status");
    g_client->subscribe(commandTopic("light_effects"));
    if (g_cfg.checkUpdates) g_client->subscribe(kBlueprintVersion);
    g_client->configure(o);
}

void scriptMain() {
    const bool configured = loadConfig();
    checkNatives();
    loadOptional();
    if (g_opt.gameFieldInfo) {
        // The vehicle fields are found in the game's code the first time they're asked for: say once what this build has.
        char why[256];
        g_opt.engine = g_opt.gameFieldInfo("vehicle.engine.speed", why, sizeof why) == 1 &&
                       g_opt.gameFieldInfo("vehicle.engine.redline_speed", why, sizeof why) == 1;
        g_opt.gears = g_opt.gameFieldInfo("vehicle.gearbox.current_gear", why, sizeof why) == 1 &&
                      g_opt.gameFieldInfo("vehicle.gearbox.reverse_gear", why, sizeof why) == 1 &&
                      g_opt.gameFieldInfo("vehicle.gearbox.first_forward_gear", why, sizeof why) == 1;
    }
    {
        std::string have, lack;
        auto say = [&](bool ok, const char* what) {
            std::string& list = ok ? have : lack;
            list += (list.empty() ? "" : ", ") + std::string(what);
        };
        say(haveEngine(), "RPM");
        say(haveGears(), "gear");
        say(haveMoney(), "money");
        say(havePhoneOpen(), "phone open");
        say(havePhoneBadge(), "phone notification");
        say(haveSaving(), "saving");
        say(haveObjective(), "objective");
        say(g_opt.pauseRowAdd != nullptr, "pause menu row");
        say(havePaused(), "paused");
        log("from this ViceHook: " + (have.empty() ? std::string("none") : have) +
            (lack.empty() ? "" : "; needs a newer ViceHook: " + lack));
    }
    log(std::string("version ") + kVersion + (configured ? ", broker " + g_cfg.host + ":" + std::to_string(g_cfg.port) : ", no broker set"));
    if (!configured) notify("no MQTT broker set: run the ViceHA installer, or fill in ViceHA.ini next to ViceHA.asi");
    setupClient();  // with no host it stays idle, and the debug menu still works
    if (g_cfg.checkUpdates) startCheck();
    startWatch();
    bool checkSeen = false;
    uint64_t nextRead = 0;
    GameState state;
    for (;;) {
        std::unique_lock<std::recursive_mutex> net(g_net);
        const uint64_t now = GetTickCount64();
        g_lastTick = now;
        if (g_pausedSent) {  // back from the pause menu: the next state (paused OFF) goes out at once
            g_pausedSent = false;
            g_lastSent.clear();
            g_lastPublish = 0;
        }
        if (now >= nextRead) {
            state = readGame();
            nextRead = now + uint64_t(g_cfg.updateMs);
        }
        g_client->poll(now);
        if (!checkSeen && g_checkDone) {
            checkSeen = true;
            if (newerOut()) {
                log(std::string("ViceHA ") + g_latest + " is out (this is " + kVersion + ")");
                // ViceHook's own update check (when it's on) names ViceHA too, through ViceHA.manifest.ini: say it once.
                const bool viceHookSays = g_opt.updatesState && g_opt.updatesState() == 1 &&
                                          GetFileAttributesW(besideModule(L"ViceHA.manifest.ini").c_str()) != INVALID_FILE_ATTRIBUTES;
                if (!viceHookSays) notify(std::string(g_latest) + " is out. Run ViceHA Setup to update.");
            }
            publishUpdate();
        }
        // The blueprints: ask once (connected, and GitHub's list read), then name the old ones once.
        if (g_cfg.checkUpdates && checkSeen && !g_helloAt && g_client->connected() && !g_blueprints.empty()) {
            if (g_client->publish(kBlueprintHello, "{\"plugin\":\"" + std::string(kVersion) + "\"}", false)) g_helloAt = now;
        }
        if (g_helloAt && !g_blueprintsSaid && now - g_helloAt >= kBlueprintWaitMs) {
            g_blueprintsSaid = true;
            const std::string old = outdatedBlueprints();
            std::string used;
            for (const auto& bp : g_blueprints)
                if (bp.used) used += (used.empty() ? "" : ", ") + bp.key + " v" + std::to_string(bp.used);
            log("blueprints in use: " + (used.empty() ? std::string("none answered") : used));
            if (!old.empty()) notify("newer blueprint" + std::string(old.find(',') == std::string::npos ? "" : "s") + ": " + old +
                                     ". Re-import in Home Assistant (Settings > Automations > Blueprints).");
        }
        static uint64_t nextRow = 0;
        if (now >= nextRow) {
            updateRows();
            nextRow = now + 2000;
        }
        GameState sent = state;
        if (g_dbg.test) {
            sent = g_dbg.fake;
            sent.inGame = true;
            sent.testMode = true;
        }
        if (g_dbg.open) {
            runDebugKeys(state);
            drawDebug(state, sent);
        } else {
            g_dbg.keys.clear();
        }
        if (g_client->connected()) {
            g_effectsDirty = false;  // this state has the switch as it is
            const std::string j = stateJson(sent);
            g_lastJson = j;
            if (j != g_lastSent && now - g_lastPublish >= 100) {
                if (g_client->publish(stateTopic(), j, true)) {
                    g_lastSent = j;
                    g_lastPublish = now;
                    ++g_dbg.sentCount;
                }
            }
        } else if (g_failingSince && !g_failShown && now - g_failingSince > 8000) {
            notify("can't connect to MQTT: " + g_client->lastError() + " (see ViceHook.log)");
            g_failShown = true;
        }
        net.unlock();  // never held across a wait: the watch thread takes it while the script is held
        WAIT(g_dbg.open ? 0 : std::min(50, g_cfg.updateMs));  // the menu is drawn every frame
    }
}

}  // namespace

// ViceHook (0.9.1 and newer) calls this right after it loads ViceHA. The pause menu reads its rows when it first opens
// in a run, so the row is put in here, before that, and gets the real status once the script runs. No natives here.
extern "C" __declspec(dllexport) void ViceHookOnLoad() {
    loadOptional();
    g_iniPath = besideModule(L"ViceHA.ini");
    readEffects();
    setRow(0, "ViceHA", std::string("ViceHA ") + kVersion + " is starting.", statusPicked);
    effectsRow();
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        g_module = module;
        DisableThreadLibraryCalls(module);
        scriptRegister(module, scriptMain);
        keyboardHandlerRegister(onKey);
        break;
    case DLL_PROCESS_DETACH:
        keyboardHandlerUnregister(onKey);
        scriptUnregister(module);
        // A plugin reload (not the game closing): say goodbye so Home Assistant shows the device as unavailable at
        // once. No natives and no waiting here.
        if (!reserved && g_client) {
            g_client->publish(statusTopic(), "offline", true);
            g_client->disconnect();
        }
        break;
    }
    return TRUE;
}
