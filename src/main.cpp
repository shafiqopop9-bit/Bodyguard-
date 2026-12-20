
// Diagnostic SmartBodyguard.asi — spawn kuch nahi karegi.
// Sirf 2 files likhegi .asi ke folder me:
//   SmartBodyguard_loaded.txt  (DllMain)
//   SmartBodyguard_script.txt  (ScriptLoop start)

#include <windows.h>
#include <cstdint>

typedef UINT64* PUINT64;

extern "C" {
    __declspec(dllimport) void scriptRegister(HMODULE module, void(*LP_SCRIPT_MAIN)());
    __declspec(dllimport) void scriptWait(DWORD time);
}

static HMODULE g_hinst = nullptr;

static void writeLog(const char* filename, const char* line) {
    char path[MAX_PATH] = {0};
    if (g_hinst) {
        GetModuleFileNameA(g_hinst, path, MAX_PATH);
        char* slash = path;
        for (char* p = path; *p; ++p)
            if (*p == '\\' || *p == '/') slash = p + 1;
        lstrcpyA(slash, filename);
    } else {
        lstrcpyA(path, filename);
    }

    HANDLE h = CreateFileA(path, FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w = 0;
    SetFilePointer(h, 0, nullptr, FILE_END);
    WriteFile(h, line, (DWORD)lstrlenA(line), &w, nullptr);
    WriteFile(h, "\r\n", 2, &w, nullptr);
    CloseHandle(h);
}

static void ScriptLoop() {
    writeLog("SmartBodyguard_script.txt", "ScriptLoop started");
    while (true) {
        scriptWait(1000);
    }
}

BOOL APIENTRY DllMain(HMODULE hInstance, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hInstance);
        g_hinst = hInstance;
        writeLog("SmartBodyguard_loaded.txt", "DllMain attach");
        scriptRegister(hInstance, ScriptLoop);
        writeLog("SmartBodyguard_loaded.txt", "scriptRegister returned");
    }
    return TRUE;
}
