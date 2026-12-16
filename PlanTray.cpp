// PlanTray - Windows 10/11. Build with MSVC:
// cl /O1 /MT /W4 PlanTray.cpp /link /SUBSYSTEM:WINDOWS user32.lib advapi32.lib powrprof.lib ole32.lib gdi32.lib
#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <powrprof.h>
#include <tlhelp32.h>
#include <commdlg.h>
#include <objbase.h>
#include <wchar.h>
#include <stdlib.h>

constexpr UINT intervalMs = 3000;
constexpr wchar_t title[] = L"PlanTray";
constexpr wchar_t runKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr UINT trayEvent = WM_APP + 1;
static wchar_t exe[MAX_PATH], ini[MAX_PATH];
static HWND owner;
static NOTIFYICONDATAW icon;
static UINT taskbarCreated;
static bool paused, configured, usingGame, known, inMenu, trayReady, failed;
static GUID normalPlan, gamePlan;
struct Name { wchar_t text[MAX_PATH]; };
static Name* watched;
static int count;

// The file picker and tray API are used only on user actions or shell startup.
// Release those DLL references before returning to the polling loop.
static BOOL notify(DWORD action, NOTIFYICONDATAW* data) {
    HMODULE shell = LoadLibraryExW(L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!shell) return FALSE;
    auto call = reinterpret_cast<decltype(&Shell_NotifyIconW)>(
        GetProcAddress(shell, "Shell_NotifyIconW"));
    BOOL ok = call && call(action, data);
    FreeLibrary(shell);
    return ok;
}

static BOOL chooseFile(OPENFILENAMEW* dialog) {
    HMODULE dll = LoadLibraryExW(L"comdlg32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return FALSE;
    auto call = reinterpret_cast<decltype(&GetOpenFileNameW)>(
        GetProcAddress(dll, "GetOpenFileNameW"));
    BOOL ok = call && call(dialog);
    FreeLibrary(dll);
    return ok;
}

static void warn(const wchar_t* message) {
    if (!trayReady) {
        MessageBoxW(nullptr, message, title, MB_OK | MB_ICONWARNING);
        return;
    }
    NOTIFYICONDATAW info = icon;
    info.uFlags = NIF_INFO;
    info.dwInfoFlags = NIIF_WARNING;
    lstrcpyW(info.szInfoTitle, title);
    lstrcpynW(info.szInfo, message, ARRAYSIZE(info.szInfo));
    notify(NIM_MODIFY, &info);
}

static bool current(GUID& out) {
    GUID* active = nullptr;
    if (PowerGetActiveScheme(nullptr, &active) != ERROR_SUCCESS) return false;
    out = *active;
    LocalFree(active);
    return true;
}

static bool startsWithWindows() {
    wchar_t cmd[MAX_PATH+2];
    DWORD size = sizeof cmd;
    if (RegGetValueW(HKEY_CURRENT_USER, runKey, title, RRF_RT_REG_SZ,
                     nullptr, cmd, &size) != ERROR_SUCCESS) return false;
    wchar_t quoted[MAX_PATH+2];
    wsprintfW(quoted, L"\"%s\"", exe);
    return lstrcmpiW(cmd, quoted) == 0;
}

static void autostart(bool enable) {
    HKEY key;
    LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, runKey, 0, nullptr, 0,
                                  KEY_SET_VALUE, nullptr, &key, nullptr);
    if (result == ERROR_SUCCESS) {
        if (enable) {
            wchar_t cmd[MAX_PATH+2];
            int len = wsprintfW(cmd, L"\"%s\"", exe);
            result = RegSetValueExW(key, title, 0, REG_SZ, (BYTE*)cmd, (len+1)*sizeof(wchar_t));
        } else {
            result = RegDeleteValueW(key, title);
        }
        RegCloseKey(key);
    }
    if (result != ERROR_SUCCESS) warn(L"Windows could not update the startup entry.");
}

static int compare(const wchar_t* a, const wchar_t* b) {
    return CompareStringOrdinal(a, -1, b, -1, TRUE) - CSTR_EQUAL;
}
static bool isExe(const wchar_t* s) {
    int n = lstrlenW(s);
    return n > 4 && n < MAX_PATH && compare(s+n-4, L".exe") == 0 &&
           !wcspbrk(s, L"\\/:*?\"<>|\r\n");
}
static bool listed(const wchar_t* s) {
    for (int i=0; i<count; ++i)
        if (!compare(s, watched[i].text)) return true;
    return false;
}
static bool appendName(const wchar_t* s) {
    if (!isExe(s) || listed(s)) return false;
    Name* p = (Name*)realloc(watched, (count+1)*sizeof(Name));
    if (!p) return false;
    watched = p;
    lstrcpyW(watched[count++].text, s);
    return true;
}

// Write a complete UTF-16 INI in the same directory, then replace atomically.
// '|' cannot occur in a Windows executable name.
static bool save() {
    wchar_t normal[40], game[40] = {}, temp[MAX_PATH+8];
    StringFromGUID2(normalPlan, normal, ARRAYSIZE(normal));
    if (configured) StringFromGUID2(gamePlan, game, ARRAYSIZE(game));
    static wchar_t data[16000];
    int used = wsprintfW(data, L"\xFEFF[PlanTray]\r\nNormal=%s\r\nGame=%s\r\nPrograms=", normal, game);
    for (int i=0; i<count; ++i) {
        int n = lstrlenW(watched[i].text);
        if (used+n+4 >= (int)ARRAYSIZE(data)) return false;
        if (i) data[used++] = L'|';
        lstrcpyW(data+used, watched[i].text);
        used += n;
    }
    lstrcpyW(data+used, L"\r\n");
    wsprintfW(temp, L"%s.tmp", ini);
    HANDLE file = CreateFileW(temp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written, size = (used+2)*sizeof(wchar_t);
    bool ok = WriteFile(file, data, size, &written, nullptr) && written == size;
    CloseHandle(file);
    if (ok && MoveFileExW(temp, ini, MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(temp);
    return false;
}

static bool load() {
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH-5) return false;
    lstrcpyW(ini, exe);
    wchar_t* ext = wcsrchr(ini, L'.');
    if (!ext) return false;
    lstrcpyW(ext, L".ini");
    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) {
        if (GetLastError()!=ERROR_FILE_NOT_FOUND || !current(normalPlan)) return false;
        if (!appendName(L"VALORANT-Win64-Shipping.exe") || !save()) return false;
        autostart(true);
        return true;
    }
    wchar_t id[40];
    GetPrivateProfileStringW(title,L"Normal",L"",id,ARRAYSIZE(id),ini);
    if (id[0]!=L'{' || FAILED(CLSIDFromString(id, &normalPlan))) return false;
    GetPrivateProfileStringW(title,L"Game",L"",id,ARRAYSIZE(id),ini);
    configured = id[0]==L'{' && SUCCEEDED(CLSIDFromString(id, &gamePlan));
    static wchar_t list[16000];
    GetPrivateProfileStringW(title,L"Programs",L"",list,ARRAYSIZE(list),ini);
    wchar_t* next;
    for (wchar_t* p=list; p; p=next) {
        next = wcschr(p,L'|');
        if (next) *next++ = 0;
        appendName(p);
    }
    return true;
}

// Only the process snapshot is opened. No process IDs or process handles are used.
// An incomplete scan is unknown, never evidence that the last game closed.
static int scan(Name** running = nullptr) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W e = {};
    e.dwSize = sizeof e;
    int n = 0;
    BOOL more = Process32FirstW(snap, &e);
    while (more) {
        if (!running) {
            if (listed(e.szExeFile)) { n = 1; break; }
        } else if (isExe(e.szExeFile) && !listed(e.szExeFile)) {
            if (n%64 == 0) {
                Name* p = (Name*)realloc(*running, (n+64)*sizeof(Name));
                if (!p) { n=-1; break; }
                *running = p;
            }
            lstrcpyW((*running)[n++].text, e.szExeFile);
        }
        more = Process32NextW(snap, &e);
    }
    if (!more && GetLastError()!=ERROR_NO_MORE_FILES) n=-1;
    CloseHandle(snap);
    return n;
}

static void apply(bool game, bool force = false) {
    if (!configured || (!force && known && game==usingGame)) return;
    const GUID& wanted = game ? gamePlan : normalPlan;
    GUID active;
    known = true;
    usingGame = game;
    failed = false;
    if (current(active) && IsEqualGUID(active, wanted)) return;
    failed = PowerSetActiveScheme(nullptr, &wanted) != ERROR_SUCCESS;
    if (failed)
        warn(L"Windows could not activate the selected power plan. Check the plan in the tray menu.");
}
static void check() {
    if (!configured || paused) return;
    int running = count ? scan() : 0;
    if (running >= 0) apply(running != 0);
}

static void programChange(const wchar_t* add, int remove = -1) {
    Name old = {};
    if (add) {
        if (!appendName(add)) return;
    } else {
        old = watched[remove];
        watched[remove] = watched[--count];
    }
    if (!save()) {
        if (add) --count;
        else { watched[count++] = watched[remove]; watched[remove] = old; }
        warn(L"Could not save the program list to the INI file.");
        return;
    }
    check();
}

static void selectPlan(bool game, const GUID& id) {
    GUID& plan = game ? gamePlan : normalPlan;
    if ((!game || configured) && IsEqualGUID(plan, id)) {
        if (failed && usingGame==game) apply(game, true);
        return;
    }
    GUID old = plan;
    bool hadGame = configured;
    plan = id;
    if (game) configured = true;
    if (!save()) {
        plan = old;
        configured = hadGame;
        warn(L"Could not save the selected plan to the INI file.");
        return;
    }
    if (usingGame == game) known = false;
    if (paused) apply(false);
    else check();
}

static void browse() {
    wchar_t file[4096] = {};
    OPENFILENAMEW dialog = {};
    dialog.lStructSize = sizeof dialog;
    dialog.hwndOwner = owner;
    dialog.lpstrTitle = L"Add program";
    dialog.lpstrFilter = L"Programs (*.exe)\0*.exe\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = ARRAYSIZE(file);
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                   OFN_DONTADDTORECENT | OFN_HIDEREADONLY | OFN_EXPLORER;
    if (chooseFile(&dialog)) {
        const wchar_t* name = file + dialog.nFileOffset;
        if (isExe(name)) programChange(name);
        else warn(L"Select an .exe file.");
    }
}

static void item(HMENU menu, UINT id, const wchar_t* name, bool checked = false) {
    wchar_t text[1024];
    int n = 0;
    for (; *name && n < 1022; ++name) {
        if (*name == L'&') text[n++] = L'&';
        text[n++] = *name;
    }
    text[n] = 0;
    AppendMenuW(menu, checked ? MF_CHECKED : MF_STRING, id, text);
}
static HMENU submenu(HMENU parent, const wchar_t* text, bool disabled = false) {
    HMENU child = CreatePopupMenu();
    AppendMenuW(parent, MF_POPUP | (disabled ? MF_GRAYED : 0), (UINT_PTR)child, text);
    return child;
}
static int __cdecl compareNames(const void* a, const void* b) {
    return compare(((const Name*)a)->text, ((const Name*)b)->text);
}

static void togglePause() {
    paused = !paused;
    if (paused) apply(false, true);
    else { known = false; check(); }
}

static void menu() {
    enum { Browse = 1, Start, Pause, Exit, Game = 10, Normal = 10010,
           Remove = 20010, Add = 30010 };
    HMENU root = CreatePopupMenu();
    HMENU games = submenu(root, L"Game plan");
    HMENU normals = submenu(root, L"Normal plan");
    GUID* plans = nullptr;
    UINT total = 0;
    for (; total < Normal-Game; ++total) {
        DWORD bytes = sizeof(GUID);
        GUID id;
        if (PowerEnumerate(nullptr, nullptr, nullptr, ACCESS_SCHEME, total,
                           (BYTE*)&id, &bytes) != ERROR_SUCCESS) break;
        GUID* p = (GUID*)realloc(plans, (total+1)*sizeof(GUID));
        if (!p) break;
        plans = p;
        plans[total] = id;
        wchar_t label[512] = {};
        bytes = sizeof(label)-sizeof(wchar_t);
        if (PowerReadFriendlyName(nullptr,&id,nullptr,nullptr,(BYTE*)label,&bytes) || !*label)
            StringFromGUID2(id,label,ARRAYSIZE(label));
        item(games, Game+total, label, configured && IsEqualGUID(id, gamePlan));
        item(normals, Normal+total, label, IsEqualGUID(id, normalPlan));
    }

    AppendMenuW(root, MF_SEPARATOR, 0, nullptr);
    HMENU add = submenu(root, L"Add program");
    Name* running = nullptr;
    int n = scan(&running);
    HMENU processes = submenu(add, L"Running processes", n<=0);
    if (n>0) qsort(running, n, sizeof(Name), compareNames);
    for (int i=0; i<n; ++i)
        if (!i || compareNames(running+i, running+i-1))
            item(processes, Add+i, running[i].text);
    item(add, Browse, L"Browse...");
    HMENU remove = submenu(root, L"Remove program", !count);
    for (int i=0; i<count; ++i) item(remove, Remove+i, watched[i].text);

    AppendMenuW(root, MF_SEPARATOR, 0, nullptr);
    bool startup = startsWithWindows();
    item(root, Start, L"Start with Windows", startup);
    item(root, Pause, L"Pause", paused);
    item(root, Exit, L"Exit");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(owner);
    UINT id = TrackPopupMenu(root, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                             pt.x, pt.y, 0, owner, nullptr);
    PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(root);
    if (id>=Add && n>0 && id-Add<(UINT)n) programChange(running[id-Add].text);
    else if (id>=Remove && id-Remove<(UINT)count) programChange(nullptr, id-Remove);
    else if (id>=Normal && id-Normal<total) selectPlan(false, plans[id-Normal]);
    else if (id>=Game && id-Game<total) selectPlan(true, plans[id-Game]);
    else if (id==Browse) browse();
    else if (id==Start) autostart(!startup);
    else if (id==Pause) togglePause();
    else if (id==Exit) DestroyWindow(owner);
    free(plans);
    free(running);
}

// White lightning bolt on blue. The icon lives in this translation unit.
static HICON bolt() {
    const WORD rows[] = {0,0x0060,0x00e0,0x01c0,0x03c0,0x0780,0x0f80,0x1ffc,
                         0x3ff8,0x01f0,0x01e0,0x03c0,0x0380,0x0700,0x0600,0};
    DWORD pixels[256];
    WORD mask[16] = {};
    for (int y=0;y<16;++y)
        for (int x=0;x<16;++x) {
            int dx = 2*x-15, dy = 2*y-15;
            pixels[16*y+x] = (rows[y] & (0x8000>>x)) ? 0xffffffff :
                             dx*dx+dy*dy<=250 ? 0xff1464db : 0;
        }
    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmColor = CreateBitmap(16,16,1,32,pixels);
    ii.hbmMask = CreateBitmap(16,16,1,1,mask);
    HICON result = CreateIconIndirect(&ii);
    DeleteObject(ii.hbmColor);
    DeleteObject(ii.hbmMask);
    return result;
}

static void addIcon() {
    trayReady = notify(NIM_ADD, &icon) || notify(NIM_MODIFY, &icon);
}
static LRESULT CALLBACK windowProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg==taskbarCreated && taskbarCreated) { addIcon(); return 0; }
    switch (msg) {
    case trayEvent:
        if (l==WM_RBUTTONUP && !inMenu) {
            inMenu = true;
            menu();
            inMenu = false;
        }
        return 0;
    case WM_TIMER:
        if (!trayReady) addIcon();
        check();
        return 0;
    case WM_ENDSESSION:
        if (w) apply(false, true);
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        apply(false, true);
        notify(NIM_DELETE, &icon);
        DestroyIcon(icon.hIcon);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h,msg,w,l);
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\PlanTray.SingleInstance");
    if (!mutex || GetLastError()==ERROR_ALREADY_EXISTS) return 0;
    if (!load()) {
        warn(L"Cannot read the active plan or load PlanTray.ini. Keep PlanTray in a writable folder.");
        return 1;
    }
    WNDCLASSW wc = {};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.lpszClassName = L"PlanTray.Hidden";
    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (!RegisterClassW(&wc)) return 1;
    owner = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, title, WS_POPUP,
                            0,0,0,0,nullptr,nullptr,instance,nullptr);
    if (!owner || !SetCoalescableTimer(owner, 1, intervalMs, nullptr, 250)) return 1;
    icon.cbSize = sizeof icon;
    icon.hWnd = owner;
    icon.uID = 1;
    icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    icon.uCallbackMessage = trayEvent;
    icon.hIcon = bolt();
    lstrcpyW(icon.szTip, title);
    addIcon();
    check();
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)>0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    free(watched);
    CloseHandle(mutex);
    return 0;
}
