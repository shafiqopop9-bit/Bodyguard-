// SmartBodyguard.asi — 5★ Port / GTA V iOS (MSVC x64, /MT)
// No auto-spawn, no startup model loading, minimal natives per frame (60 FPS).
// F5 opens/closes menu. F9 spawns 8 guards + escort car. F10 clears.

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <type_traits>

#pragma comment(lib, "user32.lib")

typedef UINT64* PUINT64;

typedef void (*KeyboardHandler)(DWORD key, WORD repeats, BYTE scan_code,
    BOOL is_extended, BOOL is_with_alt, BOOL was_down_before, BOOL is_up_now);

extern "C" {
    __declspec(dllimport) void scriptRegister(HMODULE module, void(*LP_SCRIPT_MAIN)());
    __declspec(dllimport) void scriptUnregister(HMODULE module);
    __declspec(dllimport) void nativeInit(UINT64 hash);
    __declspec(dllimport) void nativePush64(UINT64 val);
    __declspec(dllimport) PUINT64 nativeCall();
    __declspec(dllimport) void keyboardHandlerRegister(KeyboardHandler handler);
    __declspec(dllimport) void keyboardHandlerUnregister(KeyboardHandler handler);
}

typedef int (*worldGetAllPeds_t)(int*, int);
static worldGetAllPeds_t g_worldGetAllPeds = nullptr;

static volatile bool g_keyPressed[256] = {};

struct Vec3 { float x, y, z; };

static void ScriptMain();
static void OnKeyboardMessage(DWORD key, WORD repeats, BYTE scan_code,
    BOOL is_extended, BOOL is_with_alt, BOOL was_down_before, BOOL is_up_now);

static uint32_t joaat(const char* s) {
    uint32_t h = 0;
    while (*s) {
        uint8_t c = (uint8_t)tolower((unsigned char)*s++);
        h += c; h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}

static inline void pushArg(UINT64 v) { nativePush64(v); }
static inline void pushArg(int32_t v)  { pushArg((UINT64)(uint32_t)v); }
static inline void pushArg(uint32_t v) { pushArg((UINT64)v); }
static inline void pushArg(bool v)     { pushArg((UINT64)(v ? 1 : 0)); }
static inline void pushArg(float v) {
    UINT64 slot = 0;
    std::memcpy(&slot, &v, sizeof(float));
    pushArg(slot);
}
static inline void pushArg(const char* v) { pushArg((UINT64)(uintptr_t)v); }
static inline void pushArg(int* v)        { pushArg((UINT64)(uintptr_t)v); }

template <typename R, typename... Args>
static R invoke(uint32_t hash, Args... args) {
    nativeInit(hash);
    (pushArg(args), ...);
    PUINT64 res = nativeCall();
    if (!res) return R{};
    if constexpr (std::is_same_v<R, void>) {
        return;
    } else if constexpr (std::is_same_v<R, bool>) {
        return (*(uint32_t*)&res[0]) != 0;
    } else if constexpr (std::is_same_v<R, float>) {
        return *(float*)&res[0];
    } else if constexpr (std::is_same_v<R, Vec3>) {
        float* f = (float*)res;
        return Vec3{ f[0], f[1], f[2] };
    } else {
        return (R)res[0];
    }
}

static void waitMs(DWORD ms) {
    invoke<void>(0x4EDE34FBADD967A6ULL, (int)ms);
}

static void notify(const char* msg) {
    invoke<void>(joaat("BEGIN_TEXT_COMMAND_THEFEED_POST"), "STRING");
    invoke<void>(joaat("ADD_TEXT_COMPONENT_SUBSTRING_PLAYER_NAME"), msg);
    invoke<int>(joaat("END_TEXT_COMMAND_THEFEED_POST_TICKER"), false, true);
}

static float dist3(const Vec3& a, const Vec3& b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx*dx + dy*dy + dz*dz);
}

static bool consumeKey(int vk) {
    if (vk >= 0 && vk < 256 && g_keyPressed[vk]) {
        g_keyPressed[vk] = false;
        return true;
    }
    return false;
}

static bool keyEdge(int vk) {
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    static bool prev[256] = {};
    bool pressed = down && !prev[vk & 255];
    prev[vk & 255] = down;
    return pressed || consumeKey(vk);
}

static void OnKeyboardMessage(DWORD key, WORD repeats, BYTE scan_code,
    BOOL is_extended, BOOL is_with_alt, BOOL was_down_before, BOOL is_up_now) {
    (void)repeats; (void)is_extended; (void)is_with_alt;
    if (key < 256 && !is_up_now) {
        g_keyPressed[key] = true;
    }
    if (scan_code == 0x3F && !is_up_now) { // F5 scan code safety
        g_keyPressed[VK_F5] = true;
    }
}

static const int MAX_GUARDS = 8;
static int g_guards[MAX_GUARDS] = {0};
static float g_offX[MAX_GUARDS], g_offY[MAX_GUARDS];
static uint32_t g_modelHash = 0;
static uint32_t g_escortModelHash = 0;
static int g_escortVeh = 0;
static bool g_autoRespawn = false;
static bool g_escortEnabled = true;
static bool g_invincible = true;
static bool g_intelligentKill = true;
static bool g_menuOpen = false;
static int g_menuIndex = 0;

static bool g_pendingSpawn = false;
static bool g_pendingEscort = false;
static int g_modelAttempt = 0;
static DWORD g_modelRequestTime = 0;
static int g_aliveCount = 0;

static bool isGuard(int ped) {
    for (int i = 0; i < MAX_GUARDS; ++i)
        if (g_guards[i] == ped && ped != 0) return true;
    return false;
}

static void initOffsets() {
    const float PI = 3.14159265f;
    for (int i = 0; i < MAX_GUARDS; ++i) {
        float a = (2.0f * PI * (float)i) / (float)MAX_GUARDS;
        float r = 2.2f + (float)(i % 2) * 0.9f;
        g_offX[i] = std::cos(a) * r;
        g_offY[i] = std::sin(a) * r;
    }
}

static const char* GUARD_MODELS[] = {
    "s_m_y_blackops_01",
    "s_m_y_swat_01",
    "s_m_y_cop_01",
    "a_m_y_business_01",
    "player_zero"
};

static const char* ESCORT_MODELS[] = {
    "granger",
    "baller2",
    "patriot",
    "buffalo3"
};

static int findFreePassengerSeat(int veh) {
    int maxPass = invoke<int>(joaat("GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS"), veh);
    if (maxPass > 8) maxPass = 8;
    for (int s = 0; s < maxPass; ++s)
        if (invoke<bool>(joaat("IS_VEHICLE_SEAT_FREE"), veh, s, false)) return s;
    return -1;
}

static int findFreeSeatIncludingDriver(int veh) {
    if (invoke<bool>(joaat("IS_VEHICLE_SEAT_FREE"), veh, -1, false)) return -1;
    int maxPass = invoke<int>(joaat("GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS"), veh);
    if (maxPass > 8) maxPass = 8;
    for (int s = 0; s < maxPass; ++s)
        if (invoke<bool>(joaat("IS_VEHICLE_SEAT_FREE"), veh, s, false)) return s;
    return -999;
}

static void setupGuard(int bg, int player) {
    invoke<void>(joaat("SET_PED_MAX_HEALTH"), bg, 10000);
    invoke<void>(joaat("SET_ENTITY_HEALTH"), bg, 10000, 0);
    invoke<void>(joaat("SET_PED_ARMOUR"), bg, 500);
    if (g_invincible) {
        invoke<void>(joaat("SET_ENTITY_INVINCIBLE"), bg, true);
        invoke<void>(joaat("SET_ENTITY_PROOFS"), bg, true, true, true, false, true, true, true, true);
    }

    invoke<void>(joaat("SET_CAN_ATTACK_FRIENDLY"), bg, false, false);
    uint32_t rel = invoke<uint32_t>(joaat("GET_PED_RELATIONSHIP_GROUP_HASH"), player);
    if (rel != 0) invoke<void>(joaat("SET_PED_RELATIONSHIP_GROUP_HASH"), bg, rel);

    int group = invoke<int>(joaat("GET_PLAYER_GROUP"), 0);
    invoke<void>(joaat("SET_PED_AS_GROUP_MEMBER"), bg, group);
    invoke<void>(joaat("SET_PED_NEVER_LEAVES_GROUP"), bg, true);
    invoke<void>(joaat("SET_GROUP_SEPARATION_RANGE"), group, 500.0f);

    invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 46, true);
    invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 5, true);
    invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 1, true);
    invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 2, true);
    invoke<void>(joaat("SET_PED_COMBAT_ABILITY"), bg, 2);
    invoke<void>(joaat("SET_PED_COMBAT_MOVEMENT"), bg, 2);
    invoke<void>(joaat("SET_PED_COMBAT_RANGE"), bg, 2);
    invoke<void>(joaat("SET_PED_SEEING_RANGE"), bg, 150.0f);
    invoke<void>(joaat("SET_PED_HEARING_RANGE"), bg, 150.0f);
    invoke<void>(joaat("SET_PED_ACCURACY"), bg, 100);
    invoke<void>(joaat("SET_PED_FLEE_ATTRIBUTES"), bg, 0, false);
    invoke<void>(joaat("SET_PED_SUFFERS_CRITICAL_HITS"), bg, false);
    invoke<void>(joaat("SET_PED_DIES_WHEN_INJURED"), bg, false);
    invoke<void>(joaat("SET_PED_STAY_IN_VEHICLE_WHEN_JACKED"), bg, true);
    invoke<void>(joaat("SET_PED_CAN_BE_DRAGGED_OUT"), bg, false);
    invoke<void>(joaat("SET_BLOCKING_OF_NON_TEMPORARY_EVENTS"), bg, false);

    uint32_t rifle = joaat("WEAPON_CARBINE_RIFLE");
    uint32_t shotgun = joaat("WEAPON_ASSAULTSHOTGUN");
    uint32_t pistol = joaat("WEAPON_PISTOL");
    invoke<void>(joaat("GIVE_WEAPON_TO_PED"), bg, rifle, 9999, false, true);
    invoke<void>(joaat("GIVE_WEAPON_TO_PED"), bg, shotgun, 9999, false, false);
    invoke<void>(joaat("GIVE_WEAPON_TO_PED"), bg, pistol, 9999, false, false);
    invoke<void>(joaat("SET_PED_INFINITE_AMMO_CLIP"), bg, true);
    invoke<void>(joaat("SET_PED_INFINITE_AMMO"), bg, true, rifle);
    invoke<void>(joaat("SET_PED_INFINITE_AMMO"), bg, true, shotgun);
    invoke<void>(joaat("SET_PED_INFINITE_AMMO"), bg, true, pistol);
    invoke<void>(joaat("SET_CURRENT_PED_WEAPON"), bg, rifle, true);
}

static void spawnEscort(int pVeh, int player) {
    if (!g_escortModelHash) return;
    Vec3 pos = invoke<Vec3>(joaat("GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS"),
        pVeh ? pVeh : player, 0.0f, -8.0f, 0.0f);
    float heading = invoke<float>(joaat("GET_ENTITY_HEADING"), pVeh ? pVeh : player);
    int v = invoke<int>(joaat("CREATE_VEHICLE"), g_escortModelHash,
        pos.x, pos.y, pos.z, heading, false, false);
    if (v == 0) return;
    invoke<void>(joaat("SET_VEHICLE_ON_GROUND_PROPERLY"), v, 5.0f);
    invoke<void>(joaat("SET_ENTITY_INVINCIBLE"), v, true);
    invoke<void>(joaat("SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED"), v, false);
    g_escortVeh = v;
}

static int spawnOne(int player, int i) {
    if (!g_modelHash) return 0;
    Vec3 sp = invoke<Vec3>(joaat("GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS"),
        player, g_offX[i], g_offY[i], 0.0f);
    float heading = invoke<float>(joaat("GET_ENTITY_HEADING"), player);
    int ped = invoke<int>(joaat("CREATE_PED"), 4, g_modelHash,
        sp.x, sp.y, sp.z, heading, false, true);
    if (ped == 0) return 0;
    g_guards[i] = ped;
    setupGuard(ped, player);
    return ped;
}

static int spawnMissing(int player) {
    int n = 0;
    for (int i = 0; i < MAX_GUARDS; ++i) {
        int bg = g_guards[i];
        bool alive = bg != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg)
            && !invoke<bool>(joaat("IS_PED_DEAD_OR_DYING"), bg, true);
        if (!alive && spawnOne(player, i) != 0) n++;
    }
    return n;
}

static void clearAll() {
    for (int i = 0; i < MAX_GUARDS; ++i) {
        int bg = g_guards[i];
        if (bg != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg)) {
            invoke<void>(joaat("SET_ENTITY_AS_MISSION_ENTITY"), bg, true, true);
            int tmp = bg;
            invoke<void>(joaat("DELETE_PED"), &tmp);
        }
        g_guards[i] = 0;
    }
    if (g_escortVeh != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), g_escortVeh)) {
        int v = g_escortVeh;
        invoke<void>(joaat("SET_ENTITY_AS_MISSION_ENTITY"), v, true, true);
        invoke<void>(joaat("DELETE_VEHICLE"), &v);
    }
    g_escortVeh = 0;
    g_aliveCount = 0;
}

static void drawText(const char* text, float x, float y, float scale,
                     int r, int g, int b, int a, bool center) {
    invoke<void>(joaat("SET_TEXT_FONT"), 0);
    invoke<void>(joaat("SET_TEXT_SCALE"), scale, scale);
    invoke<void>(joaat("SET_TEXT_COLOUR"), r, g, b, a);
    invoke<void>(joaat("SET_TEXT_DROP_SHADOW"));
    invoke<void>(joaat("SET_TEXT_CENTRE"), center);
    invoke<void>(joaat("BEGIN_TEXT_COMMAND_DISPLAY_TEXT"), "STRING");
    invoke<void>(joaat("ADD_TEXT_COMPONENT_SUBSTRING_PLAYER_NAME"), text);
    invoke<void>(joaat("END_TEXT_COMMAND_DISPLAY_TEXT"), x, y, 0);
}

static void drawMenu() {
    const float x = 0.25f, w = 0.44f, top = 0.10f, rowH = 0.042f;
    const int itemCount = 7;

    invoke<void>(joaat("DRAW_RECT"), x, top + 0.02f, w, 0.05f, 20, 80, 160, 245, false);
    drawText("SMART BODYGUARD MENU", x, top, 0.42f, 255, 255, 255, 255, true);
    invoke<void>(joaat("DRAW_RECT"), x, top + 0.045f + (itemCount * rowH) / 2.0f,
                 w, itemCount * rowH + 0.055f, 0, 0, 0, 215, false);

    char b2[64], b3[64], b4[64], b5[64];
    const char* labels[7];
    labels[0] = "Spawn 8 Bodyguards + Escort";
    labels[1] = "Clear Bodyguards";
    std::snprintf(b2, sizeof b2, "Auto-Respawn: %s", g_autoRespawn ? "ON" : "OFF");
    labels[2] = b2;
    std::snprintf(b3, sizeof b3, "Escort Car: %s", g_escortEnabled ? "ON" : "OFF");
    labels[3] = b3;
    std::snprintf(b4, sizeof b4, "Invincible: %s", g_invincible ? "ON" : "OFF");
    labels[4] = b4;
    std::snprintf(b5, sizeof b5, "Intelligent Kill: %s", g_intelligentKill ? "ON" : "OFF");
    labels[5] = b5;
    labels[6] = "Close Menu";

    for (int i = 0; i < itemCount; ++i) {
        float iy = top + 0.075f + i * rowH;
        if (i == g_menuIndex) {
            invoke<void>(joaat("DRAW_RECT"), x, iy + 0.014f, w - 0.02f, rowH - 0.005f,
                         255, 200, 0, 235, false);
            drawText(labels[i], x, iy, 0.30f, 0, 0, 0, 255, true);
        } else {
            drawText(labels[i], x, iy, 0.30f, 255, 255, 255, 255, true);
        }
    }

    drawText("F5: Menu | Num8/2: Move | Num5: Select | Num0: Close | F9: Spawn | F10: Clear",
             x, top + 0.10f + itemCount * rowH, 0.17f, 215, 215, 215, 255, true);
}

static void notifyMenuState() {
    const char* names[7] = {
        "Spawn 8 Bodyguards + Escort",
        "Clear Bodyguards",
        "Auto-Respawn",
        "Escort Car",
        "Invincible",
        "Intelligent Kill",
        "Close Menu"
    };
    char msg[128];
    std::snprintf(msg, sizeof msg, "MENU %d/7: %s", g_menuIndex + 1, names[g_menuIndex]);
    notify(msg);
}

static void handleMenuSelect(int player) {
    switch (g_menuIndex) {
        case 0:
            g_pendingSpawn = true;
            g_autoRespawn = true;
            notify("Smart Bodyguard: Spawning 8...");
            break;
        case 1:
            clearAll();
            g_pendingSpawn = false;
            g_autoRespawn = false;
            notify("Smart Bodyguard: Cleared");
            break;
        case 2:
            g_autoRespawn = !g_autoRespawn;
            notifyMenuState();
            break;
        case 3:
            g_escortEnabled = !g_escortEnabled;
            if (!g_escortEnabled && g_escortVeh) {
                int v = g_escortVeh;
                invoke<void>(joaat("SET_ENTITY_AS_MISSION_ENTITY"), v, true, true);
                invoke<void>(joaat("DELETE_VEHICLE"), &v);
                g_escortVeh = 0;
            }
            notifyMenuState();
            break;
        case 4:
            g_invincible = !g_invincible;
            for (int i = 0; i < MAX_GUARDS; ++i) {
                int bg = g_guards[i];
                if (bg && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg))
                    invoke<void>(joaat("SET_ENTITY_INVINCIBLE"), bg, g_invincible);
            }
            notifyMenuState();
            break;
        case 5:
            g_intelligentKill = !g_intelligentKill;
            notifyMenuState();
            break;
        case 6:
            g_menuOpen = false;
            notify("Smart Bodyguard MENU CLOSED");
            break;
    }
}

static void processPendingSpawn(int player, DWORD now) {
    if (!g_pendingSpawn && !g_pendingEscort) return;

    if (g_pendingSpawn) {
        if (g_modelHash == 0) {
            if (g_modelAttempt >= 5) {
                g_pendingSpawn = false;
                notify("Smart Bodyguard: Model load failed");
                return;
            }
            g_modelHash = joaat(GUARD_MODELS[g_modelAttempt]);
            invoke<void>(joaat("REQUEST_MODEL"), g_modelHash);
            g_modelRequestTime = now;
            g_modelAttempt++;
            return;
        }

        bool loaded = invoke<bool>(joaat("HAS_MODEL_LOADED"), g_modelHash);
        if (!loaded) {
            if (now - g_modelRequestTime > 2000) {
                g_modelHash = 0; // try next fallback model
            } else {
                invoke<void>(joaat("REQUEST_MODEL"), g_modelHash);
            }
            return;
        }

        int n = spawnMissing(player);
        g_aliveCount = n;
        g_pendingSpawn = false;
        g_modelAttempt = 0;

        if (g_escortEnabled && g_escortVeh == 0) {
            g_pendingEscort = true;
        }
        if (n > 0) notify("Smart Bodyguard: 8 Guards Spawned");
    }

    if (g_pendingEscort && g_escortEnabled) {
        if (g_escortModelHash == 0) {
            if (g_modelAttempt >= 4) {
                g_pendingEscort = false;
                return;
            }
            g_escortModelHash = joaat(ESCORT_MODELS[g_modelAttempt]);
            invoke<void>(joaat("REQUEST_MODEL"), g_escortModelHash);
            g_modelRequestTime = now;
            g_modelAttempt++;
            return;
        }
        if (!invoke<bool>(joaat("HAS_MODEL_LOADED"), g_escortModelHash)) {
            if (now - g_modelRequestTime > 2000) {
                g_escortModelHash = 0;
            } else {
                invoke<void>(joaat("REQUEST_MODEL"), g_escortModelHash);
            }
            return;
        }
        spawnEscort(0, player);
        g_pendingEscort = false;
        g_modelAttempt = 0;
    }
}

static void slowTick(int player, DWORD now) {
    processPendingSpawn(player, now);

    if (g_aliveCount == 0) return; // zero natives when no guards alive

    Vec3 pPos = invoke<Vec3>(joaat("GET_ENTITY_COORDS"), player, true);
    bool pInVeh = invoke<bool>(joaat("IS_PED_IN_ANY_VEHICLE"), player, false);
    int pVeh = pInVeh ? invoke<int>(joaat("GET_VEHICLE_PED_IS_IN"), player, false) : 0;
    int group = invoke<int>(joaat("GET_PLAYER_GROUP"), 0);
    int aliveNow = 0;

    for (int i = 0; i < MAX_GUARDS; ++i) {
        int bg = g_guards[i];
        bool alive = bg != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg)
            && !invoke<bool>(joaat("IS_PED_DEAD_OR_DYING"), bg, true);
        if (!alive) {
            if (g_autoRespawn && g_modelHash && invoke<bool>(joaat("HAS_MODEL_LOADED"), g_modelHash))
                spawnOne(player, i);
            continue;
        }
        aliveNow++;

        if (g_invincible) {
            invoke<void>(joaat("SET_ENTITY_HEALTH"), bg, 10000, 0);
            invoke<void>(joaat("SET_ENTITY_INVINCIBLE"), bg, true);
        }
        invoke<void>(joaat("SET_PED_AS_GROUP_MEMBER"), bg, group);

        Vec3 bPos = invoke<Vec3>(joaat("GET_ENTITY_COORDS"), bg, true);
        float d = dist3(bPos, pPos);
        bool gInVeh = invoke<bool>(joaat("IS_PED_IN_ANY_VEHICLE"), bg, false);
        int gVeh = gInVeh ? invoke<int>(joaat("GET_VEHICLE_PED_IS_IN"), bg, false) : 0;

        if (pInVeh && pVeh != 0) {
            if (!gInVeh) {
                int seat = findFreePassengerSeat(pVeh);
                if (seat != -1 && d < 60.0f) {
                    invoke<void>(joaat("TASK_ENTER_VEHICLE"), bg, pVeh, -1, seat, 2.0f, 1, 0);
                } else if (g_escortEnabled && g_escortVeh != 0) {
                    int es = findFreeSeatIncludingDriver(g_escortVeh);
                    if (es != -999)
                        invoke<void>(joaat("SET_PED_INTO_VEHICLE"), bg, g_escortVeh, es);
                }
            } else {
                invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 3, false);
            }
        } else {
            invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 3, true);
            if (g_escortVeh && gInVeh && gVeh == g_escortVeh)
                invoke<void>(joaat("TASK_LEAVE_VEHICLE"), bg, g_escortVeh, 0);
            if (!gInVeh && d > 130.0f) {
                Vec3 tp = invoke<Vec3>(joaat("GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS"),
                    player, g_offX[i], g_offY[i], 0.0f);
                invoke<void>(joaat("SET_ENTITY_COORDS"), bg, tp.x, tp.y, tp.z,
                    false, false, true, false);
            }
        }
    }
    g_aliveCount = aliveNow;

    if (g_escortVeh != 0) {
        if (!invoke<bool>(joaat("DOES_ENTITY_EXIST"), g_escortVeh)) {
            g_escortVeh = 0;
        } else if (pInVeh && pVeh != 0) {
            int driver = invoke<int>(joaat("GET_PED_IN_VEHICLE_SEAT"), g_escortVeh, -1, false);
            if (driver != 0 && isGuard(driver)) {
                invoke<void>(joaat("TASK_VEHICLE_ESCORT"), driver, g_escortVeh, pVeh,
                    -1, 25.0f, 786603, 12.0f, 0, 0.0f);
            }
        }
    }

    if (g_intelligentKill && g_worldGetAllPeds && aliveNow > 0) {
        int peds[128];
        int count = g_worldGetAllPeds(peds, 128);
        if (count > 128) count = 128;
        for (int k = 0; k < count; ++k) {
            int p = peds[k];
            if (p == 0 || p == player || isGuard(p)) continue;
            if (invoke<bool>(joaat("IS_PED_DEAD_OR_DYING"), p, true)) continue;

            Vec3 ePos = invoke<Vec3>(joaat("GET_ENTITY_COORDS"), p, true);
            float de = dist3(ePos, pPos);
            if (de > 80.0f) continue;

            int rel = invoke<int>(joaat("GET_RELATIONSHIP_BETWEEN_PEDS"), p, player);
            bool hostile = rel >= 4
                || invoke<bool>(joaat("IS_PED_IN_COMBAT"), p, player)
                || (invoke<bool>(joaat("IS_PED_SHOOTING"), p) && de < 50.0f)
                || invoke<bool>(joaat("HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY"), player, p, true)
                || invoke<bool>(joaat("HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY"), p, player, true);
            if (!hostile) continue;

            for (int i = 0; i < MAX_GUARDS; ++i) {
                int bg = g_guards[i];
                if (!bg || !invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg)) continue;
                if (invoke<bool>(joaat("IS_PED_DEAD_OR_DYING"), bg, true)) continue;
                if (invoke<bool>(joaat("IS_PED_IN_COMBAT"), bg, p)) continue;
                invoke<void>(joaat("TASK_COMBAT_PED"), bg, p, 0, 16);
            }
        }
    }
}

typedef BOOL (WINAPI *K32EnumProcessModules_t)(HANDLE, HMODULE*, DWORD, LPDWORD);

static void ResolveWorldGetAllPeds() {
    if (g_worldGetAllPeds) return;
    HMODULE shv = GetModuleHandleA("ScriptHookV.dll");
    if (shv) g_worldGetAllPeds = (worldGetAllPeds_t)GetProcAddress(shv, "worldGetAllPeds");
    if (g_worldGetAllPeds) return;

    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    if (!k32) return;
    auto enumMods = (K32EnumProcessModules_t)GetProcAddress(k32, "K32EnumProcessModules");
    if (!enumMods) return;

    HMODULE mods[1024];
    DWORD needed = 0;
    if (enumMods(GetCurrentProcess(), mods, sizeof(mods), &needed)) {
        DWORD count = needed / sizeof(HMODULE);
        if (count > 1024) count = 1024;
        for (DWORD i = 0; i < count; ++i) {
            if (mods[i]) {
                g_worldGetAllPeds = (worldGetAllPeds_t)GetProcAddress(mods[i], "worldGetAllPeds");
                if (g_worldGetAllPeds) return;
            }
        }
    }
}

static void ScriptMain() {
    initOffsets();
    ResolveWorldGetAllPeds();

    int player = 0;
    while (true) {
        player = invoke<int>(joaat("PLAYER_PED_ID"));
        if (player != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), player)) break;
        waitMs(100);
    }

    notify("Smart Bodyguard: Loaded (F5 = Menu)");

    g_menuOpen = false;
    g_menuIndex = 0;
    DWORD lastSlow = GetTickCount();

    while (true) {
        // Menu toggle: F5 (also F1/F8/Num5/Num0)
        if (keyEdge(VK_F5) || keyEdge(VK_F1) || keyEdge(VK_F8)
            || keyEdge(VK_NUMPAD5) || keyEdge(VK_NUMPAD0)) {
            g_menuOpen = !g_menuOpen;
            if (g_menuOpen) {
                g_menuIndex = 0;
                notify("Smart Bodyguard MENU OPEN (Num8/2 Move, Num5 Select, Num0 Close)");
                notifyMenuState();
            } else {
                notify("Smart Bodyguard MENU CLOSED");
            }
        }

        if (keyEdge(VK_F9)) {
            g_pendingSpawn = true;
            g_autoRespawn = true;
            notify("Smart Bodyguard: Spawning 8...");
        }
        if (keyEdge(VK_F10)) {
            clearAll();
            g_pendingSpawn = false;
            g_autoRespawn = false;
            notify("Smart Bodyguard: Cleared (F10)");
        }

        if (g_menuOpen) {
            const int itemCount = 7;
            if (keyEdge(VK_UP) || keyEdge(VK_NUMPAD8)) {
                g_menuIndex = (g_menuIndex + itemCount - 1) % itemCount;
                notifyMenuState();
            }
            if (keyEdge(VK_DOWN) || keyEdge(VK_NUMPAD2)) {
                g_menuIndex = (g_menuIndex + 1) % itemCount;
                notifyMenuState();
            }
            if (keyEdge(VK_RETURN) || keyEdge(VK_NUMPAD5)) {
                handleMenuSelect(player);
            }
            if (keyEdge(VK_BACK) || keyEdge(VK_ESCAPE) || keyEdge(VK_NUMPAD0)) {
                g_menuOpen = false;
                notify("Smart Bodyguard MENU CLOSED");
            }

            drawMenu();
        }

        DWORD now = GetTickCount();
        if (now - lastSlow >= 250) {
            lastSlow = now;
            slowTick(player, now);
        }

        waitMs(0);
    }
}

BOOL APIENTRY DllMain(HMODULE hInstance, DWORD reason, LPVOID lpReserved) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(hInstance);
            scriptRegister(hInstance, ScriptMain);
            keyboardHandlerRegister(OnKeyboardMessage);
            break;
        case DLL_PROCESS_DETACH:
            keyboardHandlerUnregister(OnKeyboardMessage);
            scriptUnregister(hInstance);
            break;
    }
    return TRUE;
}
