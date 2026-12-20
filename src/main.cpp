
// SmartBodyguard.asi — 5★ Port / GTA V iOS (MSVC x64, /MD, ScriptHookV direct import)
// Same registration pattern as MenyooSP:
// DllMain -> scriptRegister + scriptRegisterAdditionalThread + keyboardHandlerRegister.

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
    BYTE is_extended, BYTE is_with_alt, BYTE is_with_ctrl, BYTE is_with_shift);

extern "C" {
    __declspec(dllimport) void scriptRegister(HMODULE module, void(*LP_SCRIPT_MAIN)());
    __declspec(dllimport) void scriptRegisterAdditionalThread(HMODULE module, void(*LP_SCRIPT_MAIN)());
    __declspec(dllimport) void scriptUnregister(HMODULE module);
    __declspec(dllimport) void scriptWait(DWORD time);
    __declspec(dllimport) void nativeInit(UINT64 hash);
    __declspec(dllimport) void nativePush64(UINT64 val);
    __declspec(dllimport) PUINT64 nativeCall();
    __declspec(dllimport) int worldGetAllPeds(int* arr, int arrSize);
    __declspec(dllimport) void keyboardHandlerRegister(KeyboardHandler handler);
    __declspec(dllimport) void keyboardHandlerUnregister(KeyboardHandler handler);
}

struct Vec3 { float x, y, z; };

static void ThreadBodyguardMain();
static void ThreadDummy();
static void OnKeyboardMessage(DWORD key, WORD repeats, BYTE scan_code,
    BYTE is_extended, BYTE is_with_alt, BYTE is_with_ctrl, BYTE is_with_shift);

static uint64_t joaat(const char* s) {
    uint32_t h = 0;
    while (*s) {
        uint8_t c = (uint8_t)tolower((unsigned char)*s++);
        h += c; h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}

static inline void pushArg(uint64_t v) { nativePush64(v); }
static inline void pushArg(int32_t v)  { pushArg((uint64_t)(uint32_t)v); }
static inline void pushArg(uint32_t v) { pushArg((uint64_t)v); }
static inline void pushArg(bool v)     { pushArg((uint64_t)(v ? 1 : 0)); }
static inline void pushArg(float v) {
    uint64_t slot = 0; std::memcpy(&slot, &v, sizeof(float)); pushArg(slot);
}
static inline void pushArg(const char* v) { pushArg((uint64_t)(uintptr_t)v); }
static inline void pushArg(int* v)        { pushArg((uint64_t)(uintptr_t)v); }

template <typename R, typename... Args>
static R invoke(uint64_t hash, Args... args) {
    nativeInit(hash);
    (pushArg(args), ...);
    uint64_t* res = nativeCall();
    if (!res) return R{};
    if constexpr (std::is_same_v<R, void>) return;
    else if constexpr (std::is_same_v<R, bool>) return (*(uint32_t*)&res[0]) != 0;
    else if constexpr (std::is_same_v<R, float>) return *(float*)&res[0];
    else if constexpr (std::is_same_v<R, Vec3>)
        return Vec3{ *(float*)&res[0], *(float*)&res[1], *(float*)&res[2] };
    else return (R)res[0];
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

static bool keyDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
static bool keyEdge(int vk, bool& prev) {
    bool d = keyDown(vk); bool r = d && !prev; prev = d; return r;
}
static bool ctrlPressed(int ctrl) {
    return invoke<bool>(joaat("IS_CONTROL_JUST_PRESSED"), 0, ctrl)
        || invoke<bool>(joaat("IS_DISABLED_CONTROL_JUST_PRESSED"), 0, ctrl);
}

static const int MAX_GUARDS = 8;
static int g_guards[MAX_GUARDS] = {0};
static float g_offX[MAX_GUARDS], g_offY[MAX_GUARDS];
static uint64_t g_modelHash = 0;
static uint64_t g_escortModelHash = 0;
static int g_escortVeh = 0;
static bool g_autoRespawn = true;
static bool g_escortEnabled = true;
static bool g_invincible = true;
static int g_lastSlow = 0;
static int g_lastEscortTask = 0;
static bool g_menuOpen = true;
static int g_menuIndex = 0;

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
    invoke<void>(joaat("SET_ENTITY_INVINCIBLE"), bg, true);
    invoke<void>(joaat("SET_ENTITY_PROOFS"), bg, true, true, true, false, true, true, true, true);

    invoke<void>(joaat("SET_CAN_ATTACK_FRIENDLY"), bg, false, false);
    uint64_t rel = invoke<uint64_t>(joaat("GET_PED_RELATIONSHIP_GROUP_HASH"), player);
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

    uint64_t rifle = joaat("WEAPON_CARBINE_RIFLE");
    uint64_t shotgun = joaat("WEAPON_ASSAULTSHOTGUN");
    uint64_t pistol = joaat("WEAPON_PISTOL");
    invoke<void>(joaat("GIVE_WEAPON_TO_PED"), bg, rifle, 9999, false, true);
    invoke<void>(joaat("GIVE_WEAPON_TO_PED"), bg, shotgun, 9999, false, false);
    invoke<void>(joaat("GIVE_WEAPON_TO_PED"), bg, pistol, 9999, false, false);
    invoke<void>(joaat("SET_PED_INFINITE_AMMO_CLIP"), bg, true);
    invoke<void>(joaat("SET_PED_INFINITE_AMMO"), bg, true, rifle);
    invoke<void>(joaat("SET_PED_INFINITE_AMMO"), bg, true, shotgun);
    invoke<void>(joaat("SET_PED_INFINITE_AMMO"), bg, true, pistol);
    invoke<void>(joaat("SET_CURRENT_PED_WEAPON"), bg, rifle, true);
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
}

static void spawnEscort(int pVeh) {
    if (!g_escortModelHash) return;
    Vec3 pos = invoke<Vec3>(joaat("GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS"),
        pVeh, 0.0f, -8.0f, 0.0f);
    float heading = invoke<float>(joaat("GET_ENTITY_HEADING"), pVeh);
    int v = invoke<int>(joaat("CREATE_VEHICLE"), g_escortModelHash,
        pos.x, pos.y, pos.z, heading, false, false);
    if (v == 0) return;
    invoke<void>(joaat("SET_VEHICLE_ON_GROUND_PROPERLY"), v, 5.0f);
    g_escortVeh = v;
    g_lastEscortTask = 0;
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
    const float x = 0.45f, w = 0.50f, top = 0.14f, rowH = 0.045f;
    const int itemCount = 6;
    invoke<void>(joaat("DRAW_RECT"), x, top + 0.02f, w, 0.055f, 20, 80, 160, 245, false);
    drawText("SMART BODYGUARD MENU", x, top, 0.46f, 255, 255, 255, 255, true);
    invoke<void>(joaat("DRAW_RECT"), x, top + 0.05f + (itemCount * rowH) / 2.0f,
                 w, itemCount * rowH + 0.06f, 0, 0, 0, 210, false);
    char b2[64], b3[64], b4[64];
    const char* labels[6];
    labels[0] = "Spawn 8 Bodyguards";
    labels[1] = "Clear Bodyguards";
    std::snprintf(b2, sizeof b2, "Auto-Respawn: %s", g_autoRespawn ? "ON" : "OFF");
    labels[2] = b2;
    std::snprintf(b3, sizeof b3, "Escort Car: %s", g_escortEnabled ? "ON" : "OFF");
    labels[3] = b3;
    std::snprintf(b4, sizeof b4, "Invincible: %s", g_invincible ? "ON" : "OFF");
    labels[4] = b4;
    labels[5] = "Close Menu";
    for (int i = 0; i < itemCount; ++i) {
        float iy = top + 0.085f + i * rowH;
        if (i == g_menuIndex) {
            invoke<void>(joaat("DRAW_RECT"), x, iy + 0.015f, w - 0.02f, rowH - 0.005f,
                         255, 200, 0, 235, false);
            drawText(labels[i], x, iy, 0.34f, 0, 0, 0, 255, true);
        } else {
            drawText(labels[i], x, iy, 0.34f, 255, 255, 255, 255, true);
        }
    }
    drawText("Space/Y: Menu | Up/Down: Move | Enter/A: Select | Backspace/Esc/B: Close | F9: Spawn | F10: Clear",
             x, top + 0.11f + itemCount * rowH, 0.20f, 215, 215, 215, 255, true);
}

static void handleMenuSelect(int player) {
    switch (g_menuIndex) {
        case 0: spawnMissing(player); notify("Smart Bodyguard: Spawn 8"); break;
        case 1: clearAll(); g_autoRespawn = false; notify("Smart Bodyguard: Cleared"); break;
        case 2: g_autoRespawn = !g_autoRespawn; break;
        case 3:
            g_escortEnabled = !g_escortEnabled;
            if (!g_escortEnabled && g_escortVeh) {
                int v = g_escortVeh;
                invoke<void>(joaat("SET_ENTITY_AS_MISSION_ENTITY"), v, true, true);
                invoke<void>(joaat("DELETE_VEHICLE"), &v);
                g_escortVeh = 0;
            }
            break;
        case 4:
            g_invincible = !g_invincible;
            for (int i = 0; i < MAX_GUARDS; ++i) {
                int bg = g_guards[i];
                if (bg && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg))
                    invoke<void>(joaat("SET_ENTITY_INVINCIBLE"), bg, g_invincible);
            }
            break;
        case 5: g_menuOpen = false; break;
    }
}

static void slowTick(int player, int now) {
    Vec3 pPos = invoke<Vec3>(joaat("GET_ENTITY_COORDS"), player, true);
    bool pInVeh = invoke<bool>(joaat("IS_PED_IN_ANY_VEHICLE"), player, false);
    int pVeh = pInVeh ? invoke<int>(joaat("GET_VEHICLE_PED_IS_IN"), player, false) : 0;
    int group = invoke<int>(joaat("GET_PLAYER_GROUP"), 0);

    for (int i = 0; i < MAX_GUARDS; ++i) {
        int bg = g_guards[i];
        bool alive = bg != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg)
            && !invoke<bool>(joaat("IS_PED_DEAD_OR_DYING"), bg, true);
        if (!alive) {
            if (g_autoRespawn && g_modelHash) spawnOne(player, i);
            continue;
        }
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
                if (seat != -1 && d < 60.0f)
                    invoke<void>(joaat("TASK_ENTER_VEHICLE"), bg, pVeh, -1, seat, 2.0f, 1, 0);
                else if (g_escortEnabled && g_escortModelHash) {
                    if (g_escortVeh == 0 || !invoke<bool>(joaat("DOES_ENTITY_EXIST"), g_escortVeh))
                        spawnEscort(pVeh);
                    if (g_escortVeh != 0) {
                        int es = findFreeSeatIncludingDriver(g_escortVeh);
                        if (es != -999)
                            invoke<void>(joaat("SET_PED_INTO_VEHICLE"), bg, g_escortVeh, es);
                    }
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

    if (g_escortVeh != 0) {
        if (!invoke<bool>(joaat("DOES_ENTITY_EXIST"), g_escortVeh)) {
            g_escortVeh = 0;
        } else if (!pInVeh) {
            bool anyInside = false;
            for (int i = 0; i < MAX_GUARDS; ++i) {
                int bg = g_guards[i];
                if (bg && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg)
                    && invoke<bool>(joaat("IS_PED_IN_VEHICLE"), bg, g_escortVeh, false))
                    anyInside = true;
            }
            if (anyInside) {
                for (int i = 0; i < MAX_GUARDS; ++i) {
                    int bg = g_guards[i];
                    if (bg && invoke<bool>(joaat("DOES_ENTITY_EXIST"), bg)
                        && invoke<bool>(joaat("IS_PED_IN_VEHICLE"), bg, g_escortVeh, false))
                        invoke<void>(joaat("TASK_LEAVE_VEHICLE"), bg, g_escortVeh, 0);
                }
            } else {
                int v = g_escortVeh;
                invoke<void>(joaat("SET_ENTITY_AS_MISSION_ENTITY"), v, true, true);
                invoke<void>(joaat("DELETE_VEHICLE"), &v);
                g_escortVeh = 0;
            }
        } else {
            int driver = invoke<int>(joaat("GET_PED_IN_VEHICLE_SEAT"), g_escortVeh, -1, false);
            if (driver != 0 && isGuard(driver) && now - g_lastEscortTask >= 2000) {
                g_lastEscortTask = now;
                invoke<void>(joaat("TASK_VEHICLE_ESCORT"), driver, g_escortVeh, pVeh,
                    -1, 25.0f, 786603, 12.0f, 0);
            }
        }
    }

    int peds[256];
    int count = worldGetAllPeds(peds, 256);
    if (count > 256) count = 256;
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

static void ThreadBodyguardMain() {
    initOffsets();

    int player = 0;
    while (true) {
        player = invoke<int>(joaat("PLAYER_PED_ID"));
        if (player != 0 && invoke<bool>(joaat("DOES_ENTITY_EXIST"), player)) break;
        scriptWait(100);
    }

    notify("Smart Bodyguard: Loaded");

    const char* cands[] = {"s_m_y_blackops_01", "s_m_y_swat_01", "s_m_y_cop_01"};
    for (const char* n : cands) {
        uint64_t h = joaat(n);
        invoke<void>(joaat("REQUEST_MODEL"), h);
        for (int i = 0; i < 100 && !invoke<bool>(joaat("HAS_MODEL_LOADED"), h); ++i)
            scriptWait(10);
        if (invoke<bool>(joaat("HAS_MODEL_LOADED"), h)) { g_modelHash = h; break; }
    }

    {
        uint64_t h = joaat("granger");
        invoke<void>(joaat("REQUEST_MODEL"), h);
        for (int i = 0; i < 50 && !invoke<bool>(joaat("HAS_MODEL_LOADED"), h); ++i)
            scriptWait(10);
        if (invoke<bool>(joaat("HAS_MODEL_LOADED"), h)) g_escortModelHash = h;
    }

    spawnMissing(player);
    notify("Smart Bodyguard: 8 guards spawned");

    g_menuOpen = true;
    g_menuIndex = 0;

    bool prevSpace = false, prevF9 = false, prevF10 = false;
    bool prevUp = false, prevDown = false, prevEnter = false, prevBack = false, prevEsc = false;
    bool prevY = false;

    while (true) {
        int now = invoke<int>(joaat("GET_GAME_TIMER"));

        bool yNow = ctrlPressed(192) || ctrlPressed(204) || ctrlPressed(23) || ctrlPressed(75);
        if (yNow && !prevY) {
            g_menuOpen = !g_menuOpen;
            if (g_menuOpen) g_menuIndex = 0;
        }
        prevY = yNow;

        if (keyEdge(VK_SPACE, prevSpace)) {
            g_menuOpen = !g_menuOpen;
            if (g_menuOpen) g_menuIndex = 0;
        }
        if (keyEdge(VK_F9, prevF9)) {
            spawnMissing(player);
            notify("Smart Bodyguard: Spawn 8 (F9)");
        }
        if (keyEdge(VK_F10, prevF10)) {
            clearAll();
            g_autoRespawn = false;
            notify("Smart Bodyguard: Cleared (F10)");
        }

        if (g_menuOpen) {
            const int itemCount = 6;
            bool up = keyEdge(VK_UP, prevUp) || ctrlPressed(188) || ctrlPressed(172);
            bool down = keyEdge(VK_DOWN, prevDown) || ctrlPressed(187) || ctrlPressed(173);
            if (up) g_menuIndex = (g_menuIndex + itemCount - 1) % itemCount;
            if (down) g_menuIndex = (g_menuIndex + 1) % itemCount;
            bool select = keyEdge(VK_RETURN, prevEnter) || ctrlPressed(176) || ctrlPressed(191) || ctrlPressed(201);
            bool close = keyEdge(VK_BACK, prevBack) || keyEdge(VK_ESCAPE, prevEsc)
                || ctrlPressed(177) || ctrlPressed(194) || ctrlPressed(202);
            if (select) handleMenuSelect(player);
            if (close) g_menuOpen = false;
            invoke<void>(joaat("DISABLE_ALL_CONTROL_ACTIONS"), 0);
            drawMenu();
        }

        if (now - g_lastSlow >= 250) {
            g_lastSlow = now;
            slowTick(player, now);
        }

        scriptWait(0);
    }
}

static void ThreadDummy() {
    while (true) scriptWait(1000);
}

static void OnKeyboardMessage(DWORD key, WORD repeats, BYTE scan_code,
    BYTE is_extended, BYTE is_with_alt, BYTE is_with_ctrl, BYTE is_with_shift) {
    (void)key; (void)repeats; (void)scan_code; (void)is_extended;
    (void)is_with_alt; (void)is_with_ctrl; (void)is_with_shift;
}

BOOL APIENTRY DllMain(HMODULE hInstance, DWORD reason, LPVOID lpReserved) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(hInstance);
            scriptRegister(hInstance, ThreadBodyguardMain);
            scriptRegisterAdditionalThread(hInstance, ThreadDummy);
            keyboardHandlerRegister(OnKeyboardMessage);
            break;
        case DLL_PROCESS_DETACH:
            keyboardHandlerUnregister(OnKeyboardMessage);
            scriptUnregister(hInstance);
            break;
    }
    return TRUE;
}
