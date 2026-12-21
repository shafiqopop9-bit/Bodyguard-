// BodyguardSquadMod.asi — 5★ Port / GTA V iOS (MSVC x64, /MT)
// Matches BodyguardSquad.asi working ABI: only 4 static imports + WAIT native.
// No auto-spawn. F5 opens menu. F9 spawns 8 bodyguards + escort car. F10 clears.
// Lightweight: uses engine native TASK_COMBAT_HATED_TARGETS_AROUND_PED and
// staggered spawning so FPS stays smooth on iOS.

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <type_traits>

#pragma comment(lib, "user32.lib")

typedef UINT64* PUINT64;

// Only the 4 proven static imports (same as working BodyguardSquad / TrainerV)
extern "C" {
    __declspec(dllimport) void scriptRegister(HMODULE module, void(*LP_SCRIPT_MAIN)());
    __declspec(dllimport) void nativeInit(UINT64 hash);
    __declspec(dllimport) void nativePush64(UINT64 val);
    __declspec(dllimport) PUINT64 nativeCall();
}

struct Vec3 { float x, y, z; };

static void ScriptMain();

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

static bool ctrlPressed(int ctrl) {
    return invoke<bool>(joaat("IS_CONTROL_JUST_PRESSED"), 0, ctrl)
        || invoke<bool>(joaat("IS_CONTROL_JUST_PRESSED"), 2, ctrl);
}

// Debounced key check (supports on-screen quick tap via 0x0001 flag)
static bool keyEdgeDebounced(int vk, DWORD now) {
    if (vk < 0 || vk >= 256) return false;
    static DWORD lastTime[256] = {};
    SHORT s = GetAsyncKeyState(vk);
    bool down = (s & 0x8000) != 0;
    bool tapped = (s & 0x0001) != 0;
    if ((down || tapped) && (now - lastTime[vk] > 220)) {
        lastTime[vk] = now;
        return true;
    }
    return false;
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
static bool g_smartKill = true;
static bool g_menuOpen = false;
static int g_menuIndex = 0;

// Staggered spawn state
static bool g_spawnActive = false;
static int g_spawnNextIdx = 0;
static int g_modelAttempt = 0;
static DWORD g_modelReqTime = 0;
static bool g_escortReqPending = false;

static DWORD g_lastSlowTick = 0;
static DWORD g_lastHealthTick = 0;
static DWORD g_lastCombatTick = 0;
static DWORD g_lastMenuNotify = 0;

static bool isGuard(int ped) {
    for (int i = 0; i < MAX_GUARDS; ++i)
        if (g_guards[i] == ped && ped != 0) return true;
    return false;
}

static void initOffsets() {
    const float PI = 3.14159265f;
    for (int i = 0; i < MAX_GUARDS; ++i) {
        float a = (2.0f * PI * (float)i) / (float)MAX_GUARDS;
        float r = 2.0f + (float)(i % 2) * 0.9f;
        g_offX[i] = std::cos(a) * r;
        g_offY[i] = std::sin(a) * r;
    }
}

static const char* GUARD_MODELS[] = {
    "s_m_y_blackops_01",
    "s_m_y_swat_01",
    "s_m_y_cop_01",
    "player_zero"
};

static const char* MENU_NAMES[7] = {
    "Spawn 8 Bodyguards + Escort Car",
    "Clear Bodyguards",
    "Auto-Respawn",
    "Escort Car",
    "Invincible",
    "Smart Enemy Kill",
    "Close Menu"
};

static void notifyMenuState() {
    char msg[128];
    std::snprintf(msg, sizeof msg, "MENU %d/7: %s", g_menuIndex + 1, MENU_NAMES[g_menuIndex]);
    notify(msg);
}

static int findFreePassengerSeat(int veh) {
    int maxPass = invoke<int>(joaat("GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS"), veh);
    if (maxPass > 6) maxPass = 6;
    for (int s = 0; s < maxPass; ++s) {
        if (invoke<bool>(joaat("IS_VEHICLE_SEAT_FREE"), veh, s, false)) return s;
    }
    return -1;
}

static int findFreeSeatWithDriver(int veh) {
    if (invoke<bool>(joaat("IS_VEHICLE_SEAT_FREE"), veh, -1, false)) return -1;
    int maxPass = invoke<int>(joaat("GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS"), veh);
    if (maxPass > 6) maxPass = 6;
    for (int s = 0; s < maxPass; ++s) {
        if (invoke<bool>(joaat("IS_VEHICLE_SEAT_FREE"), veh, s, false)) return s;
    }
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
    invoke<void>(joaat("SET_GROUP_SEPARATION_RANGE"), group, 300.0f);

    invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 46, true); // AlwaysFight
    invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 5, true);  // Fight armed
    invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 1, true);  // Can use vehicles
    invoke<void>(joaat("SET_PED_COMBAT_ATTRIBUTES"), bg, 2, true);  // Drive-by
    invoke<void>(joaat("SET_PED_COMBAT_ABILITY"), bg, 2);
    invoke<void>(joaat("SET_PED_COMBAT_MOVEMENT"), bg, 2);
    invoke<void>(joaat("SET_PED_COMBAT_RANGE"), bg, 2);
    invoke<void>(joaat("SET_PED_SEEING_RANGE"), bg, 100.0f);
    invoke<void>(joaat("SET_PED_HEARING_RANGE"), bg, 100.0f);
    invoke<void>(joaat("SET_PED_ACCURACY"), bg, 90);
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

static int spawnOneGuard(int player, int idx) {
    if (!g_modelHash) return 0;
    Vec3 sp = invoke<Vec3>(joaat("GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS"),
        player, g_offX[idx], g_offY[idx], 0.0f);
    float heading = invoke<float>(joaat("GET_ENTITY_HEADING"), player);
    int ped = invoke<int>(joaat("CREATE_PED"), 4, g_modelHash,
        sp.x, sp.y, sp.z, heading, false, true);
    if (ped == 0) return 0;
    g_guards[idx] = ped;
    setupGuard(ped, player);
    return ped;
}

static void spawnEscortCar(int pVeh, int player) {
    if (!g_escortModelHash) return;
    Vec3 pos = invoke<Vec3>(joaat("GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS"),
        pVeh ? pVeh : player, 0.0f, -8.5f, 0.0f);
    float heading = invoke<float>(joaat("GET_ENTITY_HEADING"), pVeh ? pVeh : player);
    int v = invoke<int>(joaat("CREATE_VEHICLE"), g_escortModelHash,
        pos.x, pos.y, pos.z, heading, false, false);
    if (v == 0) return;
    invoke<void>(joaat("SET_VEHICLE_ON_GROUND_PROPERLY"), v, 5.0f);
    invoke<void>(joaat("SET_ENTITY_INVINCIBLE"), v, true);
    invoke<void>(joaat("SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED"), v, false);
    g_escortVeh = v;
}

static void clearAll() {
    g_spawnActive = false;
    g_spawnNextIdx = 0;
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

static void drawMenu(DWORD now) {
    // Repeat notification so it stays visible in top-left HUD
    if (now - g_lastMenuNotify > 1200) {
        g_lastMenuNotify = now;
        notifyMenuState();
    }

    const float x = 0.23f, w = 0.42f, top = 0.12f, rowH = 0.040f;
    const int itemCount = 7;

    invoke<void>(joaat("DRAW_RECT"), x, top + 0.018f, w, 0.048f, 20, 80, 160, 240, false);
    drawText("BODYGUARD SQUAD MENU", x, top, 0.38f, 255, 255, 255, 255, true);
    invoke<void>(joaat("DRAW_RECT"), x, top + 0.042f + (itemCount * rowH) / 2.0f,
                 w, itemCount * rowH + 0.05f, 0, 0, 0, 210, false);

    char b2[64], b3[64], b4[64], b5[64];
    const char* labels[7];
    labels[0] = MENU_NAMES[0];
    labels[1] = MENU_NAMES[1];
    std::snprintf(b2, sizeof b2, "Auto-Respawn: %s", g_autoRespawn ? "ON" : "OFF");
    labels[2] = b2;
    std::snprintf(b3, sizeof b3, "Escort Car: %s", g_escortEnabled ? "ON" : "OFF");
    labels[3] = b3;
    std::snprintf(b4, sizeof b4, "Invincible: %s", g_invincible ? "ON" : "OFF");
    labels[4] = b4;
    std::snprintf(b5, sizeof b5, "Smart Kill: %s", g_smartKill ? "ON" : "OFF");
    labels[5] = b5;
    labels[6] = MENU_NAMES[6];

    for (int i = 0; i < itemCount; ++i) {
        float iy = top + 0.070f + i * rowH;
        if (i == g_menuIndex) {
            invoke<void>(joaat("DRAW_RECT"), x, iy + 0.013f, w - 0.02f, rowH - 0.004f,
                         255, 200, 0, 235, false);
            drawText(labels[i], x, iy, 0.28f, 0, 0, 0, 255, true);
        } else {
            drawText(labels[i], x, iy, 0.28f, 255, 255, 255, 255, true);
        }
    }

    drawText("F5/Y: Menu | Num8/2: Move | Num5: Select | Num0: Close",
             x, top + 0.095f + itemCount * rowH, 0.16f, 210, 210, 210, 255, true);
}

static void startSpawnSequence() {
    g_spawnActive = true;
    g_spawnNextIdx = 0;
    g_modelAttempt = 0;
    g_modelReqTime = 0;
    g_autoRespawn = true;
    notify("Bodyguard Squad: Spawning 8 Guards...");
}

static void handleMenuSelect(int player) {
    switch (g_menuIndex) {
        case 0:
            startSpawnSequence();
            break;
        case 1:
            clearAll();
            g_autoRespawn = false;
            notify("Bodyguard Squad: Cleared");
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
            g_smartKill = !g_smartKill;
            notifyMenuState();
            break;
        case 6:
            g_menuOpen = false;
            notify("Bodyguard Squad MENU CLOSED");
            break;
    }
}

static void processStaggeredSpawn(int player, DWORD now) {
    if (!g_spawnActive) return;

    // Step 1: load guard model non-blockingly
    if (g_modelHash == 0) {
        if (g_modelAttempt >= 4) {
            g_spawnActive = false;
            notify("Bodyguard Squad: Model load failed");
            return;
        }
        g_modelHash = joaat(GUARD_MODELS[g_modelAttempt]);
        invoke<void>(joaat("REQUEST_MODEL"), g_modelHash);
        g_modelReqTime = now;
        g_modelAttempt++;
        return;
    }

    if (!invoke<bool>(joaat("HAS_MODEL_LOADED"), g_modelHash)) {
        if (now - g_modelReqTime > 2500) {
            g_modelHash = 0; // try next fallback
        } else {
            invoke<void>(joaat("REQUEST_MODEL"), g_modelHash);
        }
        return;
    }

    // Step 2: spawn 2 guards per tick to keep FPS smooth
    int spawnedThisTick = 0;
    while (g_spawnNextIdx < MAX_GUARDS && spawnedThisTick < 2) {
        int idx = g_spawnNextIdx;
        int bg = g_guards[idx];
        bool alive = bg != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg)
            && !invoke<bool>(joaat("IS_PED_DEAD_OR_DYING"), bg, true);
        if (!alive) {
            spawnOneGuard(player, idx);
        }
        g_spawnNextIdx++;
        spawnedThisTick++;
    }

    if (g_spawnNextIdx >= MAX_GUARDS) {
        g_spawnActive = false;
        notify("Bodyguard Squad: 8 Guards Ready (F5 = Menu, F10 = Clear)");
        if (g_escortEnabled && g_escortVeh == 0) {
            g_escortModelHash = joaat("granger");
            invoke<void>(joaat("REQUEST_MODEL"), g_escortModelHash);
            g_escortReqPending = true;
        }
    }
}

static void updateEscortRequest(DWORD now) {
    if (!g_escortReqPending) return;
    if (!g_escortEnabled) {
        g_escortReqPending = false;
        return;
    }

    if (g_escortModelHash == 0) g_escortModelHash = joaat("granger");

    if (!invoke<bool>(joaat("HAS_MODEL_LOADED"), g_escortModelHash)) {
        invoke<void>(joaat("REQUEST_MODEL"), g_escortModelHash);
        return;
    }

    g_escortReqPending = false;
    if (g_escortVeh == 0) {
        // Spawn behind player
        int player = invoke<int>(joaat("PLAYER_PED_ID"));
        bool pInVeh = invoke<bool>(joaat("IS_PED_IN_ANY_VEHICLE"), player, false);
        int pVeh = pInVeh ? invoke<int>(joaat("GET_VEHICLE_PED_IS_IN"), player, false) : 0;
        spawnEscortCar(pVeh, player);
    }
}

static void slowGameTick(int player, DWORD now) {
    processStaggeredSpawn(player, now);
    updateEscortRequest(now);

    Vec3 pPos = invoke<Vec3>(joaat("GET_ENTITY_COORDS"), player, true);
    bool pInVeh = invoke<bool>(joaat("IS_PED_IN_ANY_VEHICLE"), player, false);
    int pVeh = pInVeh ? invoke<int>(joaat("GET_VEHICLE_PED_IS_IN"), player, false) : 0;
    int group = invoke<int>(joaat("GET_PLAYER_GROUP"), 0);

    bool refreshHealth = (now - g_lastHealthTick >= 1000);
    bool refreshCombat = (now - g_lastCombatTick >= 1500);

    if (refreshHealth) g_lastHealthTick = now;
    if (refreshCombat) g_lastCombatTick = now;

    for (int i = 0; i < MAX_GUARDS; ++i) {
        int bg = g_guards[i];
        bool alive = bg != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg)
            && !invoke<bool>(joaat("IS_PED_DEAD_OR_DYING"), bg, true);
        if (!alive) {
            if (g_autoRespawn && g_modelHash && !g_spawnActive)
                spawnOneGuard(player, i);
            continue;
        }

        if (refreshHealth && g_invincible) {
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
                if (seat != -1 && d < 70.0f) {
                    invoke<void>(joaat("TASK_ENTER_VEHICLE"), bg, pVeh, -1, seat, 2.0f, 1, 0);
                } else if (g_escortEnabled) {
                    if (g_escortVeh == 0 || !invoke<bool>(joaat("DOES_ENTITY_EXIST"), g_escortVeh)) {
                        if (g_escortModelHash && invoke<bool>(joaat("HAS_MODEL_LOADED"), g_escortModelHash))
                            spawnEscortCar(pVeh, player);
                    } else {
                        int es = findFreeSeatWithDriver(g_escortVeh);
                        if (es != -999)
                            invoke<void>(joaat("SET_PED_INTO_VEHICLE"), bg, g_escortVeh, es);
                    }
                }
            }
        } else {
            // Player on foot
            if (g_escortVeh != 0 && gInVeh && gVeh == g_escortVeh) {
                invoke<void>(joaat("TASK_LEAVE_VEHICLE"), bg, g_escortVeh, 0);
            }
            if (!gInVeh && d > 120.0f) {
                Vec3 tp = invoke<Vec3>(joaat("GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS"),
                    player, g_offX[i], g_offY[i], 0.0f);
                invoke<void>(joaat("SET_ENTITY_COORDS"), bg, tp.x, tp.y, tp.z,
                    false, false, true, false);
            }
        }

        // Engine-native smart enemy combat (no heavy ped loop)
        if (refreshCombat && g_smartKill) {
            bool inCombat = invoke<bool>(joaat("IS_PED_IN_COMBAT"), bg, 0);
            if (!inCombat) {
                invoke<void>(joaat("TASK_COMBAT_HATED_TARGETS_AROUND_PED"), bg, 80.0f, 0);
            }
        }
    }

    // Escort car follow logic
    if (g_escortVeh != 0) {
        if (!invoke<bool>(joaat("DOES_ENTITY_EXIST"), g_escortVeh)) {
            g_escortVeh = 0;
        } else if (pInVeh && pVeh != 0) {
            int driver = invoke<int>(joaat("GET_PED_IN_VEHICLE_SEAT"), g_escortVeh, -1, false);
            if (driver != 0 && isGuard(driver)) {
                invoke<void>(joaat("TASK_VEHICLE_FOLLOW"), driver, g_escortVeh, pVeh,
                    22.0f, 786603, 12.0f, 0);
            }
        } else {
            // Player on foot: clean up empty escort car if no guard inside
            int driver = invoke<int>(joaat("GET_PED_IN_VEHICLE_SEAT"), g_escortVeh, -1, false);
            if (driver == 0 && dist3(invoke<Vec3>(joaat("GET_ENTITY_COORDS"), g_escortVeh, true), pPos) > 30.0f) {
                int v = g_escortVeh;
                invoke<void>(joaat("SET_ENTITY_AS_MISSION_ENTITY"), v, true, true);
                invoke<void>(joaat("DELETE_VEHICLE"), &v);
                g_escortVeh = 0;
            }
        }
    }
}

static void ScriptMain() {
    initOffsets();

    int player = 0;
    while (true) {
        player = invoke<int>(joaat("PLAYER_PED_ID"));
        if (player != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), player)) break;
        waitMs(100);
    }

    notify("Bodyguard Squad Mod Loaded (Press F5 = Menu)");

    g_menuOpen = false;
    g_menuIndex = 0;

    while (true) {
        DWORD now = GetTickCount();

        // Menu toggle: F5 / F8 / Controller Y / D-Pad Right
        bool toggle = keyEdgeDebounced(VK_F5, now)
            || keyEdgeDebounced(VK_F8, now)
            || ctrlPressed(192) || ctrlPressed(204) || ctrlPressed(23) || ctrlPressed(75)
            || ctrlPressed(175);

        if (toggle) {
            g_menuOpen = !g_menuOpen;
            if (g_menuOpen) {
                g_menuIndex = 0;
                g_lastMenuNotify = 0;
                notify("Bodyguard Squad MENU OPEN");
            } else {
                notify("Bodyguard Squad MENU CLOSED");
            }
        }

        // Quick spawn F9 / Clear F10
        if (keyEdgeDebounced(VK_F9, now)) {
            startSpawnSequence();
        }
        if (keyEdgeDebounced(VK_F10, now)) {
            clearAll();
            g_autoRespawn = false;
            notify("Bodyguard Squad: Cleared (F10)");
        }

        if (g_menuOpen) {
            const int itemCount = 7;
            bool up = keyEdgeDebounced(VK_UP, now) || keyEdgeDebounced(VK_NUMPAD8, now)
                || ctrlPressed(172) || ctrlPressed(188);
            bool down = keyEdgeDebounced(VK_DOWN, now) || keyEdgeDebounced(VK_NUMPAD2, now)
                || ctrlPressed(173) || ctrlPressed(187);
            bool select = keyEdgeDebounced(VK_RETURN, now) || keyEdgeDebounced(VK_NUMPAD5, now)
                || ctrlPressed(176) || ctrlPressed(191) || ctrlPressed(201);
            bool close = keyEdgeDebounced(VK_BACK, now) || keyEdgeDebounced(VK_ESCAPE, now)
                || keyEdgeDebounced(VK_NUMPAD0, now) || ctrlPressed(177) || ctrlPressed(194) || ctrlPressed(202);

            if (up) {
                g_menuIndex = (g_menuIndex + itemCount - 1) % itemCount;
                notifyMenuState();
            }
            if (down) {
                g_menuIndex = (g_menuIndex + 1) % itemCount;
                notifyMenuState();
            }
            if (select) {
                handleMenuSelect(player);
            }
            if (close) {
                g_menuOpen = false;
                notify("Bodyguard Squad MENU CLOSED");
            }

            drawMenu(now);
        }

        if (now - g_lastSlowTick >= 250) {
            g_lastSlowTick = now;
            slowGameTick(player, now);
        }

        waitMs(0);
    }
}

BOOL APIENTRY DllMain(HMODULE hInstance, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hInstance);
        scriptRegister(hInstance, ScriptMain);
    }
    return TRUE;
}
