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
#include <cstdio>
#include <string>
#include <vector>

#include "natives.h"  // ViceHook SDK

// ViceHA Setup reads the installed version from this text in ViceHA.asi (exported, so the linker keeps it).
extern "C" __declspec(dllexport) const char ViceHA_version[] = "ViceHA-version:0.3.1";

namespace {

constexpr const char* kVersion = "0.3.1";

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
    "; 1: also the siren and on-a-bike values. They use game functions that are less well known.\r\n"
    "experimental=0\r\n"
    "; 0: no messages in the corner of the screen.\r\n"
    "notifications=1\r\n"
    "; 1: once per game start, ask GitHub whether a newer ViceHA is out, and say so. Nothing is downloaded.\r\n"
    "check_updates=1\r\n"
    "; The key that opens ViceHA's debug menu (F1 to F12), where you can see the values and test your automations.\r\n"
    "debug_key=F8\r\n";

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
    Entity mover = me;
    if (s.inVehicle && have("GET_VEHICLE_PED_IS_USING")) {
        const Vehicle v = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
        if (v.valid()) {
            mover = v;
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
    return b;
}

struct Entity_ {
    const char* component;  // sensor, binary_sensor
    const char* key;        // in the state JSON, and the entity id's end
    const char* name;
    const char* icon;
    const char* extra;      // more discovery fields, or ""
    bool experimental;
};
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
};

std::string stateTopic() { return g_cfg.topic + "/state"; }
std::string statusTopic() { return g_cfg.topic + "/status"; }

void publishDiscovery() {
    const std::string dev = "{\"identifiers\":[\"" + g_cfg.topic + "\"],\"name\":\"" + jsonEscape(g_cfg.deviceName) +
                            "\",\"manufacturer\":\"ViceHA\",\"model\":\"GTA VI game state\",\"sw_version\":\"" +
                            kVersion + "\"}";
    for (const auto& e : kEntities) {
        const std::string topic =
            g_cfg.discoveryPrefix + "/" + e.component + "/" + g_cfg.topic + "/" + e.key + "/config";
        if (e.experimental && !g_cfg.experimental) {
            g_client->publish(topic, "", true);  // an empty retained config removes the entity
            continue;
        }
        std::string j = "{\"name\":\"" + std::string(e.name) + "\",\"unique_id\":\"" + g_cfg.topic + "_" + e.key +
                        "\",\"default_entity_id\":\"" + e.component + "." + g_cfg.topic + "_" + e.key +
                        "\",\"state_topic\":\"" + stateTopic() + "\",\"value_template\":\"{{ value_json." + e.key +
                        " }}\",\"availability_topic\":\"" + statusTopic() + "\",\"icon\":\"" + e.icon + "\"" + e.extra +
                        ",\"device\":" + dev + "}";
        g_client->publish(topic, j, true);
    }
}

// ---- is a newer ViceHA out? ------------------------------------------------------------------------------------------
// Once per game start (unless check_updates=0) a thread asks GitHub for the newest release's version number. Nothing is
// downloaded or installed: the game shows a note, the debug menu and Home Assistant (an update entity) show it, and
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

DWORD WINAPI checkThread(void* self) {
    std::string body;
    if (HINTERNET s = WinHttpOpen(L"ViceHA-plugin", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                  WINHTTP_NO_PROXY_BYPASS, 0)) {
        WinHttpSetTimeouts(s, 5000, 5000, 5000, 10000);
        if (HINTERNET c = WinHttpConnect(s, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0)) {
            if (HINTERNET r = WinHttpOpenRequest(c, L"GET", L"/repos/dekiller82/ViceHA/releases/latest", nullptr,
                                                 WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)) {
                if (WinHttpSendRequest(r, L"Accept: application/vnd.github+json", DWORD(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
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
    const float h = 0.075f + rowH * RCount + 0.135f;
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
    snprintf(line, sizeof line, "Sent to Home Assistant: %llu update%s, now %s values", (unsigned long long)g_dbg.sentCount,
             g_dbg.sentCount == 1 ? "" : "s", sent.testMode ? "TEST" : "game");
    drawText(line, x + 0.012f, y, 0.015f, sent.testMode ? warn : dim, 0);
    y += 0.026f;
    const char* help = "Up/Down choose   Left/Right change   Enter do   Esc close";
    if (GetTickCount64() < g_dbg.noteUntil) drawText(g_dbg.lastNote.c_str(), x + 0.012f, y, 0.016f, accent, 0);
    else drawText(help, x + 0.012f, y, 0.014f, dim, 0);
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
        if (topic == g_cfg.discoveryPrefix + "/status" && payload == "online") {
            publishDiscovery();
            g_client->publish(statusTopic(), "online", true);
            g_lastSent.clear();
        }
    };
    g_client->subscribe(g_cfg.discoveryPrefix + "/status");
    g_client->configure(o);
}

void scriptMain() {
    const bool configured = loadConfig();
    checkNatives();
    log(std::string("version ") + kVersion + (configured ? ", broker " + g_cfg.host + ":" + std::to_string(g_cfg.port) : ", no broker set"));
    if (!configured) notify("no MQTT broker set: run the ViceHA installer, or fill in ViceHA.ini next to ViceHA.asi");
    setupClient();  // with no host it stays idle, and the debug menu still works
    if (g_cfg.checkUpdates) startCheck();
    bool checkSeen = false;
    uint64_t nextRead = 0;
    GameState state;
    for (;;) {
        const uint64_t now = GetTickCount64();
        if (now >= nextRead) {
            state = readGame();
            nextRead = now + uint64_t(g_cfg.updateMs);
        }
        g_client->poll(now);
        if (!checkSeen && g_checkDone) {
            checkSeen = true;
            if (newerOut()) {
                log(std::string("ViceHA ") + g_latest + " is out (this is " + kVersion + ")");
                notify(std::string(g_latest) + " is out. Run ViceHA Setup to update.");
            }
            publishUpdate();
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
            const std::string j = stateJson(sent);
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
        WAIT(g_dbg.open ? 0 : std::min(50, g_cfg.updateMs));  // the menu is drawn every frame
    }
}

}  // namespace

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
