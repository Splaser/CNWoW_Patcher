
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <winreg.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "kernel32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comctl32.lib")
#endif
#include "auto_exit.hpp"
#include "offset_scan.hpp"
#include "service_values.hpp"
#include "win_resources.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#define COL_BG       RGB(0x16,0x17,0x1D)
#define COL_PANEL    RGB(0x1E,0x20,0x26)
#define COL_TEXT     RGB(0xF8,0xF8,0xF8)
#define COL_MUTED    RGB(0x8F,0x96,0xA3)
#define COL_ACCENT   RGB(0x00,0x74,0xE0)
#define COL_ACCENT_H RGB(0x44,0xA4,0xFC)
#define COL_ACCENT_HV RGB(0x1F,0x8A,0xF0)
#define COL_GREEN    RGB(0x35,0xC4,0x7A)
#define COL_ORANGE   RGB(0xE8,0x94,0x3A)
#define COL_GRAY     RGB(0x5C,0x64,0x70)
#define COL_GOLD     RGB(0xFF,0xD7,0x00)
#define APP_VER  L"v1.22.0"
#define APP_AUTH L"Adavak"

#define IDC_BNET_DOT   1001
#define IDC_BNET_LBL   1002
#define IDC_START_BTN  1003
#define IDC_STATUS_DOT 1004
#define IDC_STATUS_LBL 1005
#define IDC_CHAOS      1006
#define IDC_HINT_LBL   1007
#define IDC_TOP_LBL    1008
#define IDC_AUTO_EXIT  1009
#define IDC_EXIT_BTN   1010
#define IDM_CHAOS_RANDOM 2000
#define IDM_LAUNCH_BASE  2001   // + g_metaClients 下标

#define WM_TRAYICON  (WM_APP + 1)
#define WM_APP_LOG   (WM_APP + 3)

static HWND g_hwnd;
static std::atomic<HWND> g_hwndLog{};
static HWND g_btnStart, g_lblStatus, g_dotStatus, g_lblBnet, g_dotBnet, g_chkChaos, g_lblHint;
static bool g_autoExit = false;
static GdiObject<HFONT> g_fontUI, g_fontTitle, g_fontSmall, g_fontMono;
static GdiObject<HBRUSH> g_brBG, g_brPanel;
static NOTIFYICONDATAW g_nid;
static std::atomic<BOOL> g_gameRunning{FALSE};
static std::atomic<BOOL> g_retailRunning{FALSE};
static std::atomic<BOOL> g_retailAny{FALSE};   // 有正式服进程（不管 textLocale）
static std::atomic<BOOL> g_otherClient{FALSE}; // 有经典系客户端在运行（是否已适配看 g_otherReady）
static std::atomic<BOOL> g_otherReady{FALSE};  // 运行中的经典系安装目录已识别
static std::atomic<int> g_otherKind{0};        // g_otherReady 对应的 ClientKind
static std::atomic<BOOL> g_localeDone{FALSE};  // 正式服载入界面的运行时表已修正
static std::atomic_bool g_localeAmbiguous{false};
static std::atomic<BOOL> g_localeExpired{FALSE}; // 已过处理窗口仍未见到运行时表
static std::atomic<int> g_lastValue{11};
static COLORREF g_hintColor = COL_ORANGE;
static std::atomic<BOOL> g_logOpen{FALSE};
static std::mutex g_logCS;
static wchar_t g_logBuf[64][160];
static int g_logCount = 0;
static int g_logHead = 0;
static int g_logStart = 0;
static std::atomic_bool g_thrRunning{true};
static std::atomic<BOOL> g_chaosOn{FALSE};
static std::atomic<int> g_chaosFixed{0};       // 0 = random, 1..12 = fixed version
static std::mutex g_patchCS;
static std::mutex g_pinCS;
static struct { ULONGLONG time; int fixed; BOOL chaos; } g_history[64];
static int g_historyN = 0;

static void RecordMode(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULONGLONG t = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    const std::lock_guard lock(g_patchCS);
    if (g_historyN >= 64) {
        memmove(g_history, g_history + 1, sizeof(g_history[0]) * 63);
        g_historyN = 63;
    }
    g_history[g_historyN].time = t;
    g_history[g_historyN].fixed = g_chaosFixed;
    g_history[g_historyN].chaos = g_chaosOn;
    g_historyN++;
}

static BOOL ChaosChecked(void) {
    return g_chaosOn;
}
static int TargetForMode(void) {
    if (!ChaosChecked()) return 11;
    if (g_chaosFixed >= 1 && g_chaosFixed <= 12) return g_chaosFixed - 1;
    return rand() % 12;
}
static int TargetForProcess(ULONGLONG startTime) {
    for (int i = g_historyN - 1; i >= 0; i--) {
        if (g_history[i].time <= startTime) {
            if (!g_history[i].chaos) return 11;
            if (g_history[i].fixed >= 1 && g_history[i].fixed <= 12) return g_history[i].fixed - 1;
            return rand() % 12;
        }
    }
    return TargetForMode();
}

// 12.1.7 Locale common_data signatures.
static const unsigned char RAW_CDE[24] = {
    0x06,0,0,0, 0x06,0,0,0, 0x09,0,0,0, 0x01,0,0,0,
    0x10,0,0,0, 0x01,0,0,0
};
static const unsigned char PAIR_65[8] = { 0x06,0,0,0, 0x05,0,0,0 };
static const unsigned char PAIR_84[8] = { 0x08,0,0,0, 0x04,0,0,0 };
static const unsigned char SENTINEL[4] = { 0xFE,0xFF,0xFF,0xFF };

static int ContainsBytes(const unsigned char *hay, SIZE_T haylen, const unsigned char *needle, SIZE_T nlen) {
    if (nlen == 0 || haylen < nlen) return 0;
    for (SIZE_T i = 0; i + nlen <= haylen; i++) {
        if (memcmp(hay + i, needle, nlen) == 0) return 1;
    }
    return 0;
}

#define MAX_PROC 16
// 补丁窗口：进程启动后 2 分钟内才有意义（启动注册 + 登录重新注册 + 运行时表出现）。
// 窗口结束后完全放手，不再写、不再校验、不再扫描，只保留新进程监视。
#define PATCH_ACTIVE_MS 120000
enum class LocaleResult { pending, no_match, ambiguous, unreadable, write_error, applied, stopped };
static struct { DWORD pid; ULONGLONG startTime; int target; ULONGLONG lastScan; BOOL parsedDone; BOOL quiet;
                LocaleResult lastResult; } g_targets[MAX_PROC];
static struct { DWORD pid; int target; ULONGLONG time; } g_pending[MAX_PROC];
static int g_pendingN = 0;
static int g_targetCount = 0;
static DWORD g_done[MAX_PROC];
static struct {
    DWORD pid;
    ULONGLONG start;
    bool imageReady;
    bool running;
    bool applied;
} g_pinPids[MAX_PROC];
static int g_pinN = 0;
static int g_doneN = 0;

static wchar_t g_keyBuf[16];
static int g_keyBufLen = 0;
static wchar_t g_wordBuf[32];
static int g_wordBufLen = 0;

static std::mutex g_workersMutex;
static std::vector<WinHandle> g_workers;

static bool StartWorker(LPTHREAD_START_ROUTINE worker, void* parameter = nullptr) {
    const std::lock_guard lock(g_workersMutex);
    if (!g_thrRunning) return false;
    std::erase_if(g_workers, [](const auto& thread) { return WaitForSingleObject(thread.get(), 0) == WAIT_OBJECT_0; });
    try {
        g_workers.emplace_back();
    } catch (const std::bad_alloc&) {
        return false;
    }
    g_workers.back().reset(CreateThread(nullptr, 0, worker, parameter, 0, nullptr));
    if (g_workers.back()) return true;
    g_workers.pop_back();
    return false;
}

static void StopWorkers() {
    g_thrRunning = false;
    std::vector<WinHandle> threads;
    {
        const std::lock_guard lock(g_workersMutex);
        threads.swap(g_workers);
    }
    for (const auto& thread : threads) WaitForSingleObject(thread.get(), INFINITE);
}

static void LogMsg(const wchar_t *fmt, ...) {
    wchar_t line[160]{};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(line, 159, fmt, ap);
    va_end(ap);
    const std::lock_guard lock(g_logCS);
    wchar_t ts[16];
    SYSTEMTIME st; GetLocalTime(&st);
    swprintf(ts, 16, L"[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    swprintf(g_logBuf[g_logHead], 160, L"%ls%ls", ts, line);
    g_logHead = (g_logHead + 1) % 64;
    if (g_logCount < 64) g_logCount++;
    else g_logStart = (g_logStart + 1) % 64;
    if (const auto log = g_hwndLog.load(); g_logOpen && log) PostMessageW(log, WM_APP_LOG, 0, 0);
}

static BOOL IsWowName(const wchar_t *n) {
    return _wcsicmp(n, L"wow.exe") == 0 || _wcsicmp(n, L"wow") == 0 ||
           _wcsicmp(n, L"wowclassic.exe") == 0 || _wcsicmp(n, L"wowclassic") == 0;
}
static BOOL IsBnetName(const wchar_t *n) {
    return _wcsicmp(n, L"battle.net.exe") == 0 || _wcsicmp(n, L"battle.net") == 0 ||
           _wcsicmp(n, L"battle.net launcher.exe") == 0 || _wcsicmp(n, L"battle.net launcher") == 0;
}

// 客户端类型：按安装目录名区分。经典系（经典旧世/周年服/时光服/怀旧服）
// 的进程是 WowClassic.exe，正式服与无限服是 Wow.exe。
typedef enum { CK_RETAIL, CK_FOREVER, CK_CLASSIC_ERA, CK_ANNIVERSARY, CK_CLASSIC_TITAN, CK_CLASSIC, CK_NONE } ClientKind;
// 反和谐状态（按客户端类型）：0=处理中 1=已生效 3=非国服 4=验证失败 5=窗口已过 6=等待服务对象
static std::atomic<LONG> g_kindAnti[8];
static void AntiSetKind(ClientKind k, LONG st) { if ((int)k >= 0 && (int)k < 8) g_kindAnti[k] = st; }
// 大小写不敏感的子串查找：安装目录可能是 _Retail_、_Classic_Era_ 等
// 大小写变体（Windows 路径本身不区分大小写），不能按原样 wcsstr。
static BOOL ContainsNoCase(const wchar_t *hay, const wchar_t *needle) {
    size_t n = wcslen(needle);
    if (!n) return TRUE;
    for (const wchar_t *p = hay; *p; p++)
        if (_wcsnicmp(p, needle, n) == 0) return TRUE;
    return FALSE;
}
static ClientKind KindFromPath(const wchar_t *path) {
    if (!path || !path[0]) return CK_RETAIL;  // 拿不到路径时保持原行为（按正式服）
    if (ContainsNoCase(path, L"_forever_")) return CK_FOREVER;
    if (ContainsNoCase(path, L"_classic_era")) return CK_CLASSIC_ERA;
    if (ContainsNoCase(path, L"_anniversary_")) return CK_ANNIVERSARY;
    if (ContainsNoCase(path, L"_classic_titan_")) return CK_CLASSIC_TITAN;  // 时光服（泰坦重铸）
    if (ContainsNoCase(path, L"_classic_")) return CK_CLASSIC;              // 熊猫人等怀旧服
    if (ContainsNoCase(path, L"_retail_")) return CK_RETAIL;
    return CK_NONE;
}
typedef struct {
    ClientKind kind;
    const wchar_t *dir;      // 安装目录名
    const wchar_t *exe;      // 可执行文件名
    const wchar_t *label;    // 界面/日志名
    const wchar_t *product;  // 战网产品 ID（agent/catalog 用）
    const wchar_t *bnLaunch; // 战网 --exec="launch X" 的启动名（已实测的才填）
} ClientMeta;
static const ClientMeta g_metaClients[] = {
    { CK_RETAIL,        L"_retail_",        L"Wow.exe",        L"正式服",     L"wow",               L"WoW" },
    { CK_FOREVER,       L"_forever_",       L"Wow.exe",        L"无限服",     L"wowf",              L"WoWF" },
    // 经典系共用战网启动名 WoWC，具体启动哪个经典版本由战网启动器里当前
    // 选择的版本决定；战网不可用时回退直接拉起对应 exe。
    { CK_CLASSIC_TITAN, L"_classic_titan_", L"WowClassic.exe", L"时光服",     L"wow_classic_titan", L"WoWC" },
    { CK_CLASSIC,       L"_classic_",       L"WowClassic.exe", L"熊猫人怀旧", L"wow_classic",       L"WoWC" },
    { CK_ANNIVERSARY,   L"_anniversary_",   L"WowClassic.exe", L"周年服",     L"wow_anniversary",   L"WoWC" },
    { CK_CLASSIC_ERA,   L"_classic_era_",   L"WowClassic.exe", L"经典旧世",   L"wow_classic_era",   L"WoWC" },
};
static const ClientMeta *MetaForKind(ClientKind k) {
    for (int i = 0; i < (int)(sizeof(g_metaClients) / sizeof(g_metaClients[0])); i++)
        if (g_metaClients[i].kind == k) return &g_metaClients[i];
    return NULL;
}
// 经典系（WoWC 家族）：战网 --exec 的 WoWC 只是切到经典家族，不直接启动
// 具体版本，必须由用户在战网启动器里选版本后点「进入游戏」。
static BOOL IsClassicFamily(ClientKind k) {
    return k == CK_CLASSIC_TITAN || k == CK_CLASSIC || k == CK_ANNIVERSARY || k == CK_CLASSIC_ERA;
}

// 快速进程枚举：NtQuerySystemInformation(SystemProcessInformation) 单次系统调用，
// 比 Toolhelp 快一个数量级，适合 100ms 级轮询。布局只取到 UniqueProcessId（x64）。
typedef struct { USHORT Length, MaximumLength; PWSTR Buffer; } UNI_STR;
typedef struct {
    ULONG NextEntryOffset;
    ULONG NumberOfThreads;
    LARGE_INTEGER WorkingSetPrivateSize;
    ULONG HardFaultCount;
    ULONG NumberOfThreadsHighWatermark;
    ULONGLONG CycleTime;
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    UNI_STR ImageName;
    LONG BasePriority;
    HANDLE UniqueProcessId;
} SPI_HEAD;

static ULONGLONG GetProcStartTime(DWORD pid);

static int FindProcessesFast(BOOL (*match)(const wchar_t*), DWORD *pids, int max, ULONGLONG* startTimes) {
#ifdef _WIN64
    typedef LONG (WINAPI *NtQSI)(ULONG, PVOID, ULONG, PULONG);
    static const auto qsi = reinterpret_cast<NtQSI>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    if (!qsi) return -1;
    ULONG size = 2 << 20;
    std::unique_ptr<BYTE[]> buf;
    for (int tries = 0; tries < 8; tries++) {
        buf.reset(new (std::nothrow) BYTE[size]);
        if (!buf) return -1;
        ULONG ret = 0;
        LONG st = qsi(5, buf.get(), size, &ret);  // SystemProcessInformation
        if (st == 0) break;
        buf.reset();
        if ((ULONG)st != 0xC0000004UL) return -1;  // STATUS_INFO_LENGTH_MISMATCH 之外不重试
        size = ret + 0x10000;
    }
    if (!buf) return -1;
    int n = 0;
    BYTE *p = buf.get();
    for (;;) {
        SPI_HEAD *spi = (SPI_HEAD*)p;
        if (spi->ImageName.Buffer && spi->ImageName.Length >= 2) {
            wchar_t name[64];
            int len = spi->ImageName.Length / (int)sizeof(wchar_t);
            if (len > 63) len = 63;
            memcpy(name, spi->ImageName.Buffer, len * sizeof(wchar_t));
            name[len] = 0;
            if (match(name) && n < max) {
                pids[n] = (DWORD)(ULONG_PTR)spi->UniqueProcessId;
                if (startTimes) startTimes[n] = static_cast<ULONGLONG>(spi->CreateTime.QuadPart);
                ++n;
            }
        }
        if (!spi->NextEntryOffset) break;
        p += spi->NextEntryOffset;
    }
    return n;
#else
    return -1;
#endif
}

static int FindProcesses(BOOL (*match)(const wchar_t*), DWORD *pids, int max, ULONGLONG* startTimes = nullptr) {
    int fast = FindProcessesFast(match, pids, max, startTimes);
    if (fast >= 0) return fast;
    // 兜底：Toolhelp 快照
    int n = 0;
    const WinHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snap.get() == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap.get(), &pe)) {
        do {
            if (match(pe.szExeFile) && n < max) {
                pids[n] = pe.th32ProcessID;
                if (startTimes) startTimes[n] = GetProcStartTime(pids[n]);
                ++n;
            }
        } while (Process32NextW(snap.get(), &pe));
    }
    return n;
}

// 轻量新进程检测：EnumProcesses 只返回 pid 数组（微秒级），只对首次出现的 pid
// 查询进程名。用于 100ms 级监视 Wow 启动，开销远低于每次枚举全部进程名。
static int GetProcessPath(DWORD pid, wchar_t *buf, int cap);
static BOOL GetProcBaseName(DWORD pid, wchar_t *out, int cap) {
    wchar_t path[1024];
    if (!GetProcessPath(pid, path, 1024)) return FALSE;
    const wchar_t *base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    wcsncpy(out, base, cap - 1);
    out[cap - 1] = 0;
    return TRUE;
}
#define SEEN_PIDS_MAX 1024
static DWORD g_seenPids[SEEN_PIDS_MAX];
static int g_seenN = 0;
static int FindNewWowPids(DWORD *out, int max) {
    typedef BOOL (WINAPI *EnumProcFn)(DWORD*, DWORD, DWORD*);
    static const auto enumProc = reinterpret_cast<EnumProcFn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32EnumProcesses"));
    if (!enumProc) return -1;
    DWORD pids[SEEN_PIDS_MAX];
    DWORD needed = 0;
    if (!enumProc(pids, sizeof(pids), &needed)) return -1;
    int np = needed / sizeof(DWORD);
    if (np > SEEN_PIDS_MAX) np = SEEN_PIDS_MAX;
    DWORD cur[SEEN_PIDS_MAX];
    int nc = 0, nout = 0;
    for (int i = 0; i < np; i++) {
        BOOL known = FALSE;
        for (int j = 0; j < g_seenN; j++) if (g_seenPids[j] == pids[i]) { known = TRUE; break; }
        if (!known) {
            wchar_t name[64];
            if (GetProcBaseName(pids[i], name, 64) && IsWowName(name) && nout < max)
                out[nout++] = pids[i];
        }
        if (nc < SEEN_PIDS_MAX) cur[nc++] = pids[i];
    }
    memcpy(g_seenPids, cur, nc * sizeof(DWORD));
    g_seenN = nc;
    return nout;
}

static ULONGLONG StartTime(HANDLE process) {
    FILETIME ct{}, et{}, kt{}, ut{};
    if (!GetProcessTimes(process, &ct, &et, &kt, &ut)) return 0;
    return (static_cast<ULONGLONG>(ct.dwHighDateTime) << 32) | ct.dwLowDateTime;
}

static ULONGLONG GetProcStartTime(DWORD pid) {
    const WinHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    return process ? StartTime(process.get()) : 0;
}

static BOOL BattleNetRunning(void) {
    DWORD pids[16];
    return FindProcesses(IsBnetName, pids, 16) > 0;
}

static int GetProcessPath(DWORD pid, wchar_t *buf, int cap) {
    const WinHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!h) return 0;
    DWORD sz = cap;
    BOOL ok = QueryFullProcessImageNameW(h.get(), 0, buf, &sz);
    return ok ? (int)sz : 0;
}

static wchar_t g_wowPath[1024] = L"";
static wchar_t g_wowPathForever[1024] = L"";
static ClientKind g_launchTarget = CK_RETAIL;  // 启动菜单当前选中的客户端

static BOOL TryWowUnder(const wchar_t *dir, const wchar_t *product, const wchar_t *exe, wchar_t *out) {
    wchar_t cand[1200];
    swprintf(cand, 1200, L"%ls\\%ls\\%ls", dir, product, exe);
    if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) {
        wcscpy(out, cand);
        return TRUE;
    }
    return FALSE;
}

static BOOL ScanInstalledKeysFor(HKEY root, const wchar_t *sub, const wchar_t *product, const wchar_t *exe, wchar_t *out) {
    HKEY k;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ | KEY_ENUMERATE_SUB_KEYS, &k) != ERROR_SUCCESS) return FALSE;
    const RegistryKey key(k);
    wchar_t name[256];
    DWORD idx = 0;
    for (;;) {
        DWORD sz = 256;
        if (RegEnumKeyExW(k, idx++, name, &sz, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        HKEY sk;
        if (RegOpenKeyExW(k, name, 0, KEY_READ, &sk) != ERROR_SUCCESS) continue;
        const RegistryKey subkey(sk);
        wchar_t inst[1024] = L"";
        DWORD isz = sizeof(inst);
        if (RegQueryValueExW(sk, L"InstallLocation", NULL, NULL, (BYTE*)inst, &isz) == ERROR_SUCCESS && inst[0]) {
            if (TryWowUnder(inst, product, exe, out)) return TRUE;
        }
        isz = sizeof(inst);
        if (RegQueryValueExW(sk, L"InstallPath", NULL, NULL, (BYTE*)inst, &isz) == ERROR_SUCCESS && inst[0]) {
            if (TryWowUnder(inst, product, exe, out)) return TRUE;
        }
    }
    return FALSE;
}

static BOOL ScanSiblingsFor(const wchar_t *knownWowPath, const wchar_t *product, const wchar_t *exe, wchar_t *out) {
    wchar_t dir[1024];
    wcscpy(dir, knownWowPath);
    wchar_t *s = wcsrchr(dir, L'\\'); if (!s) return FALSE; *s = 0;
    s = wcsrchr(dir, L'\\'); if (!s) return FALSE; *s = 0;
    s = wcsrchr(dir, L'\\'); if (!s) return FALSE; *s = 0;
    wchar_t pat[1300];
    swprintf(pat, 1300, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    const FindHandle hf(FindFirstFileW(pat, &fd));
    if (hf.get() == INVALID_HANDLE_VALUE) return FALSE;
    BOOL found = FALSE;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            wchar_t sub[1400];
            swprintf(sub, 1400, L"%ls\\%ls", dir, fd.cFileName);
            if (TryWowUnder(sub, product, exe, out)) { found = TRUE; break; }
        }
    } while (FindNextFileW(hf.get(), &fd));
    return found;
}

static void DetectWowPath(void) {
    g_wowPath[0] = 0;
    DWORD pids[16];
    int n = FindProcesses(IsWowName, pids, 16);
    for (int i = 0; i < n; i++) {
        wchar_t buf[1024];
        if (GetProcessPath(pids[i], buf, 1024) && KindFromPath(buf) == CK_RETAIL && GetFileAttributesW(buf) != INVALID_FILE_ATTRIBUTES) {
            wcscpy(g_wowPath, buf);
            return;
        }
    }
    if (ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", L"_retail_", L"Wow.exe", g_wowPath) ||
        ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", L"_retail_", L"Wow.exe", g_wowPath) ||
        ScanInstalledKeysFor(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", L"_retail_", L"Wow.exe", g_wowPath) ||
        ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Blizzard Entertainment", L"_retail_", L"Wow.exe", g_wowPath) ||
        ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Blizzard Entertainment", L"_retail_", L"Wow.exe", g_wowPath)) {
        return;
    }
    if (g_wowPathForever[0]) ScanSiblingsFor(g_wowPathForever, L"_retail_", L"Wow.exe", g_wowPath);
}

static void DetectWowPathForever(void) {
    g_wowPathForever[0] = 0;
    DWORD pids[16];
    int n = FindProcesses(IsWowName, pids, 16);
    for (int i = 0; i < n; i++) {
        wchar_t buf[1024];
        if (GetProcessPath(pids[i], buf, 1024) && KindFromPath(buf) == CK_FOREVER && GetFileAttributesW(buf) != INVALID_FILE_ATTRIBUTES) {
            wcscpy(g_wowPathForever, buf);
            return;
        }
    }
    if (ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", L"_forever_", L"Wow.exe", g_wowPathForever) ||
        ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", L"_forever_", L"Wow.exe", g_wowPathForever) ||
        ScanInstalledKeysFor(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", L"_forever_", L"Wow.exe", g_wowPathForever) ||
        ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Blizzard Entertainment", L"_forever_", L"Wow.exe", g_wowPathForever) ||
        ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Blizzard Entertainment", L"_forever_", L"Wow.exe", g_wowPathForever)) {
        return;
    }
    DetectWowPath();
    if (g_wowPath[0]) ScanSiblingsFor(g_wowPath, L"_forever_", L"Wow.exe", g_wowPathForever);
}

// 通用客户端路径检测（经典旧世/周年服/时光服/怀旧服）：运行中进程 → 注册表 → 同级安装目录
static BOOL DetectClientPath(ClientKind kind, wchar_t *out, int cap) {
    const ClientMeta *cm = MetaForKind(kind);
    out[0] = 0;
    if (!cm) return FALSE;
    DWORD pids[16];
    int n = FindProcesses(IsWowName, pids, 16);
    for (int i = 0; i < n; i++) {
        wchar_t buf[1024];
        if (GetProcessPath(pids[i], buf, 1024) && KindFromPath(buf) == kind && GetFileAttributesW(buf) != INVALID_FILE_ATTRIBUTES) {
            wcsncpy(out, buf, cap - 1); out[cap - 1] = 0;
            return TRUE;
        }
    }
    if (ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", cm->dir, cm->exe, out) ||
        ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", cm->dir, cm->exe, out) ||
        ScanInstalledKeysFor(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", cm->dir, cm->exe, out) ||
        ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Blizzard Entertainment", cm->dir, cm->exe, out) ||
        ScanInstalledKeysFor(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Blizzard Entertainment", cm->dir, cm->exe, out)) {
        return TRUE;
    }
    wchar_t base[1024] = L"";
    DetectWowPath();
    if (g_wowPath[0]) wcscpy(base, g_wowPath);
    if (!base[0]) {
        DetectWowPathForever();
        if (g_wowPathForever[0]) wcscpy(base, g_wowPathForever);
    }
    return base[0] && ScanSiblingsFor(base, cm->dir, cm->exe, out);
}

// ---- 反和谐: overrideArchive 默认值锁定 ----
// Each client has optional, read-only RVA hints in the INI.
static ClientOffsets g_offRetail  = { 0, 0, 0, 0, 0 };
static ClientOffsets g_offForever = { 0, 0, 0, 0, 0 };
static ClientOffsets g_offClassicEra   = { 0, 0, 0, 0, 0 };  // _classic_era_  永久 60
static ClientOffsets g_offAnniversary  = { 0, 0, 0, 0, 0 };  // _anniversary_  周年服（TBC）
static ClientOffsets g_offClassicTitan = { 0, 0, 0, 0, 0 };  // _classic_titan_ 时光服
static ClientOffsets g_offClassic      = { 0, 0, 0, 0, 0 };  // _classic_      熊猫人怀旧
static const ClientOffsets *OffForKind(ClientKind k) {
    switch (k) {
    case CK_RETAIL: return &g_offRetail;
    case CK_FOREVER: return &g_offForever;
    case CK_CLASSIC_ERA: return &g_offClassicEra;
    case CK_ANNIVERSARY: return &g_offAnniversary;
    case CK_CLASSIC_TITAN: return &g_offClassicTitan;
    case CK_CLASSIC: return &g_offClassic;
    default: return NULL;
    }
}

static BYTE* FindWowModuleBase(HANDLE process, DWORD pid) {
    struct ProcessBasicInfo {
        PVOID reserved1;
        PVOID peb;
        PVOID reserved2[2];
        ULONG_PTR pid;
        PVOID reserved3;
    };
    using QueryProcess = LONG (WINAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static const auto query = reinterpret_cast<QueryProcess>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    if (query) {
        ProcessBasicInfo info{};
        BYTE* base = nullptr;
        if (query(process, 0, &info, sizeof(info), nullptr) >= 0 && info.peb &&
            ReadProcessMemory(process, static_cast<BYTE*>(info.peb) + 0x10, &base, sizeof(base), nullptr) && base)
            return base;
    }
    const WinHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid));
    MODULEENTRY32W module{sizeof(module)};
    if (snapshot.get() != INVALID_HANDLE_VALUE && Module32FirstW(snapshot.get(), &module))
        return module.modBaseAddr;
    return nullptr;
}

static void PinLog(const char *fmt, ...) {
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    static File file([] {
        wchar_t path[MAX_PATH]{};
        const auto len = GetTempPathW(MAX_PATH, path);
        constexpr wchar_t filename[] = L"cnwow_pin.log";
        if (!len || len + std::size(filename) > MAX_PATH) return static_cast<FILE*>(nullptr);
        wcscpy(path + len, filename);
        return _wfopen(path, L"a");
    }());
    if (!file) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(file.get(), "%02d:%02d:%02d.%03d ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(file.get(), fmt, ap);
    va_end(ap);
    fputc('\n', file.get());
    fflush(file.get());
}

// ---- 偏移配置（exe 同目录 CN-WoW Patcher.ini） ----
// INI 只提供 RVA 线索，空值和非法值当作未配置。
// 0 = 明确未配置（placeholder）；RVA 的 1..0xFFFF 视为写错，回退默认。
static DWORD IniRead(const wchar_t *ini, const wchar_t *section, const wchar_t *key, DWORD def, BOOL objectOffset) {
    wchar_t buf[64] = L"";
    GetPrivateProfileStringW(section, key, L"", buf, 64, ini);
    if (!buf[0]) return def;
    wchar_t *end = NULL;
    unsigned long v = wcstoul(buf, &end, 0);
    while (end && (*end == L' ' || *end == L'\t' || *end == L'\r' || *end == L'\n')) end++;
    if (!end || *end || v >= 0x80000000UL || (!objectOffset && v != 0 && v < 0x10000UL)) {
        PinLog("ini ignore %ls/%ls=%ls", section, key, buf);
        return def;
    }
    return (DWORD)v;
}
static DWORD IniRva(const wchar_t *ini, const wchar_t *section, const wchar_t *key, DWORD def) {
    return IniRead(ini, section, key, def, FALSE);
}
// svc_value_off 是对象内相对偏移，可以很小（如 0x120），不能套用 RVA 的最小值检查。
static DWORD IniU32(const wchar_t *ini, const wchar_t *section, const wchar_t *key, DWORD def) {
    return IniRead(ini, section, key, def, TRUE);
}

static void LoadOffsets(void) {
    wchar_t path[1200];
    DWORD n = GetModuleFileNameW(NULL, path, 1200);
    if (!n || n >= std::size(path)) return;
    wchar_t *slash = wcsrchr(path, L'\\');
    constexpr wchar_t iniName[] = L"CN-WoW Patcher.ini";
    if (!slash || slash + 1 - path + std::size(iniName) > std::size(path)) return;
    wcscpy(slash + 1, iniName);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return;
    static const struct { const wchar_t *sec; ClientOffsets *off; } sections[] = {
        { L"retail",        &g_offRetail },
        { L"forever",       &g_offForever },
        { L"classic_era",   &g_offClassicEra },
        { L"anniversary",   &g_offAnniversary },
        { L"classic_titan", &g_offClassicTitan },
        { L"classic",       &g_offClassic },
    };
    for (int i = 0; i < (int)(sizeof(sections) / sizeof(sections[0])); i++) {
        ClientOffsets *o = sections[i].off;
        o->uncensor_rva  = IniRva(path, sections[i].sec, L"uncensor_rva", 0);
        o->svc_rva       = IniRva(path, sections[i].sec, L"svc_rva", 0);
        o->region_rva    = IniRva(path, sections[i].sec, L"region_rva", 0);
        o->sig_rva       = IniRva(path, sections[i].sec, L"sig_rva", 0);
        o->svc_value_off = IniU32(path, sections[i].sec, L"svc_value_off", 0);
    }
    PinLog("ini loaded retail(u=0x%lX svc=0x%lX region=0x%lX sig=0x%lX) forever(u=0x%lX svc=0x%lX region=0x%lX sig=0x%lX)",
           (unsigned long)g_offRetail.uncensor_rva, (unsigned long)g_offRetail.svc_rva,
           (unsigned long)g_offRetail.region_rva, (unsigned long)g_offRetail.sig_rva,
           (unsigned long)g_offForever.uncensor_rva, (unsigned long)g_offForever.svc_rva,
           (unsigned long)g_offForever.region_rva, (unsigned long)g_offForever.sig_rva);
    PinLog("ini clients classic_era=%d anniversary=%d classic_titan=%d classic=%d (1=已配置)",
           !!g_offClassicEra.sig_rva, !!g_offAnniversary.sig_rva,
           !!g_offClassicTitan.sig_rva, !!g_offClassic.sig_rva);
}

// 从客户端自己的 WTF/Config.wtf 里读指定 SET 项的值；找到返回 TRUE
static BOOL ReadWtfValue(const wchar_t *exePath, const char *key, wchar_t *out, int cap) {
    constexpr wchar_t suffix[] = L"\\WTF\\Config.wtf";
    const auto* slash = wcsrchr(exePath, L'\\');
    if (!slash) return FALSE;
    wchar_t path[1200]{};
    const auto length = static_cast<std::size_t>(slash - exePath);
    if (length + std::size(suffix) > std::size(path)) return FALSE;
    std::copy_n(exePath, length, path);
    wcscpy(path + length, suffix);
    const File file(_wfopen(path, L"rb"));
    if (!file) return FALSE;
    const auto keyLength = strlen(key);
    char line[1024]{};
    while (fgets(line, sizeof(line), file.get())) {
        const auto* begin = line + strspn(line, " \t");
        if (_strnicmp(begin, key, keyLength) || (begin[keyLength] != ' ' && begin[keyLength] != '\t')) continue;
        begin += keyLength;
        begin += strspn(begin, " \t");
        if (*begin++ != '"') continue;
        const auto* end = strchr(begin, '"');
        if (!end || end - begin >= cap) continue;
        *std::copy(begin, end, out) = 0;
        return TRUE;
    }
    return FALSE;
}
static BOOL ReadWtfPortal(const wchar_t *exePath, wchar_t *out, int cap) {
    return ReadWtfValue(exePath, "SET portal", out, cap);
}

static constexpr DWORD readAccess = PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE;
static constexpr DWORD writeAccess = readAccess | PROCESS_VM_WRITE | PROCESS_VM_OPERATION;

static ULONGLONG AgeMs(ULONGLONG start) {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    const auto now = (static_cast<ULONGLONG>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return now >= start ? (now - start) / 10000 : 0;
}

static void SetImageReady(DWORD pid, ULONGLONG start, bool ready) {
    const std::lock_guard lock(g_pinCS);
    for (int i = 0; i < g_pinN; ++i)
        if (g_pinPids[i].pid == pid && g_pinPids[i].start == start)
            g_pinPids[i].imageReady = ready;
}

static bool ImageReady(DWORD pid, ULONGLONG start) {
    const std::lock_guard lock(g_pinCS);
    for (int i = 0; i < g_pinN; ++i)
        if (g_pinPids[i].pid == pid && g_pinPids[i].start == start)
            return g_pinPids[i].imageReady;
    return false;
}

static bool ReadMemory(HANDLE process, std::uintptr_t address, void* buffer, std::size_t size) {
    SIZE_T got = 0;
    return ReadProcessMemory(process, reinterpret_cast<const void*>(address), buffer, size, &got) && got == size;
}

static bool WriteMemory(HANDLE process, std::uintptr_t address, const void* buffer, std::size_t size) {
    SIZE_T got = 0;
    return WriteProcessMemory(process, reinterpret_cast<void*>(address), buffer, size, &got) && got == size;
}

static bool PrivateWritablePage(DWORD protect) {
    return !(protect & PAGE_GUARD) && (protect & (PAGE_READWRITE | PAGE_WRITECOPY));
}

static bool WritableAddress(HANDLE process, std::uintptr_t address, std::size_t size) {
    MEMORY_BASIC_INFORMATION page{};
    return VirtualQueryEx(process, reinterpret_cast<const void*>(address), &page, sizeof(page)) == sizeof(page) &&
           page.State == MEM_COMMIT && PrivateWritablePage(page.Protect) &&
           size <= page.RegionSize && address - reinterpret_cast<std::uintptr_t>(page.BaseAddress) <= page.RegionSize - size;
}

static std::uintptr_t ServiceObject(HANDLE process, std::uintptr_t base, std::uint32_t rva) {
    std::uintptr_t object{};
    constexpr char name[] = "overrideArchive";
    char actual[sizeof(name)]{};
    if (rva && ReadMemory(process, base + rva, &object, sizeof(object)) && object &&
        ReadMemory(process, object + 0x88, actual, sizeof(actual)) && !memcmp(actual, name, sizeof(name)))
        return object;
    return 0;
}

struct ServiceState {
    std::uintptr_t object{};
    std::uintptr_t zeroString{};
    std::uint32_t valueOffset{};
    bool allocatedString{};
};

enum class ServiceResult { pending, applied, ambiguous };

static std::expected<std::uintptr_t, ServiceLiteralError> SharedServiceZero(HANDLE process, std::uintptr_t one) {
    MEMORY_BASIC_INFORMATION page{};
    if (VirtualQueryEx(process, reinterpret_cast<const void*>(one), &page, sizeof(page)) != sizeof(page) ||
        page.State != MEM_COMMIT || (page.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return std::unexpected(ServiceLiteralError::no_match);
    const auto base = reinterpret_cast<std::uintptr_t>(page.BaseAddress);
    constexpr std::uintptr_t radius = 0x2000;
    const auto before = std::min(one - base, radius);
    const auto after = std::min(page.RegionSize - (one - base), radius);
    std::array<std::uint8_t, 2 * radius> buffer;
    const auto start = one - before;
    if (!ReadMemory(process, start, buffer.data(), before + after))
        return std::unexpected(ServiceLiteralError::no_match);
    const auto match = FindServiceZero(std::span(buffer).first(before + after), before);
    if (!match) return std::unexpected(match.error());
    return start + *match;
}

static ServiceResult NormalizeService(HANDLE process, std::uintptr_t base,
                                      const ResolvedOffsets& resolved, ServiceState& state) {
    const auto& offsets = resolved.offsets;
    const auto derived = ServiceObject(process, base, offsets.svc_rva);
    const auto fallback = ServiceObject(process, base, resolved.fallback_svc_rva);
    if (derived && fallback && derived != fallback) return ServiceResult::ambiguous;
    const auto object = derived ? derived : fallback;
    std::array<std::uint32_t, 0x168 / 4> snapshot{};
    if (!object || !ReadMemory(process, object, snapshot.data(), sizeof(snapshot)))
        return ServiceResult::pending;
    if (state.object != object) {
        state.object = object;
        state.valueOffset = 0;
    }

    constexpr std::array<std::uint32_t, 4> slots{0x08, 0x50, 0x118, 0x160};
    std::array<char, slots.size()> slotValues{};
    std::uintptr_t onePointer = 0;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        std::uintptr_t pointer{};
        memcpy(&pointer, reinterpret_cast<const char*>(snapshot.data()) + slots[i], sizeof(pointer));
        char literal[2]{};
        if (!pointer || !ReadMemory(process, pointer, literal, sizeof(literal)) || literal[1] ||
            (literal[0] != '0' && literal[0] != '1'))
            return ServiceResult::pending;
        slotValues[i] = literal[0];
        if (literal[0] == '1') {
            if (onePointer && pointer != onePointer) return ServiceResult::ambiguous;
            onePointer = pointer;
        }
    }

    auto value = [&](std::size_t off) { return std::span(snapshot).subspan(off / 4).first<serviceOne.size()>(); };
    std::uint32_t discovered = 0;
    for (std::uint32_t off = 0x98; off + sizeof(serviceOne) <= slots.back(); off += 4) {
        if (!std::ranges::equal(value(off), serviceOne)) continue;
        if (discovered) return ServiceResult::ambiguous;
        discovered = off;
    }
    // The version-checked layout also identifies partially re-registered values.
    const auto hinted = offsets.svc_value_off == slots[2] + sizeof(std::uintptr_t) &&
        IsServiceBoolean(value(offsets.svc_value_off)) ? offsets.svc_value_off : 0u;
    if (discovered && ((state.valueOffset && discovered != state.valueOffset) || (hinted && discovered != hinted)))
        return ServiceResult::ambiguous;
    if (!state.valueOffset) state.valueOffset = discovered ? discovered : hinted;
    if (!state.valueOffset || !IsServiceBoolean(value(0x10)) || !IsServiceBoolean(value(state.valueOffset)) ||
        !WritableAddress(process, object, sizeof(snapshot)))
        return ServiceResult::pending;

    constexpr char zeroLiteral[] = "0";
    if (onePointer && state.zeroString) {
        char actual[sizeof(zeroLiteral)]{};
        if (!ReadMemory(process, state.zeroString, actual, sizeof(actual)) ||
            std::memcmp(actual, zeroLiteral, sizeof(actual)) != 0)
            state.zeroString = 0;
    }
    void* allocation = nullptr;
    if (onePointer && !state.zeroString) {
        state.allocatedString = false;
        const auto shared = SharedServiceZero(process, onePointer);
        if (shared) {
            state.zeroString = *shared;
        } else if (shared.error() == ServiceLiteralError::ambiguous) {
            return ServiceResult::ambiguous;
        } else {
            allocation = VirtualAllocEx(process, nullptr, sizeof(zeroLiteral), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!allocation) return ServiceResult::pending;
            state.zeroString = reinterpret_cast<std::uintptr_t>(allocation);
            if (!WriteMemory(process, state.zeroString, zeroLiteral, sizeof(zeroLiteral))) {
                VirtualFreeEx(process, allocation, 0, MEM_RELEASE);
                state.zeroString = 0;
                return ServiceResult::pending;
            }
        }
    }
    bool published = false;
    bool complete = true;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (slotValues[i] != '1') continue;
        if (WriteMemory(process, object + slots[i], &state.zeroString, sizeof(state.zeroString))) published = true;
        else complete = false;
    }
    // Once a slot references the fallback string, it must live with the client.
    if (allocation && !published) {
        VirtualFreeEx(process, allocation, 0, MEM_RELEASE);
        state.zeroString = 0;
    }
    if (allocation && published) state.allocatedString = true;
    if (!complete) return ServiceResult::pending;
    for (auto off : {0x10u, state.valueOffset})
        if (!std::ranges::equal(value(off), serviceZero) &&
            !WriteMemory(process, object + off, serviceZero.data(), sizeof(serviceZero)))
            return ServiceResult::pending;
    return ServiceResult::applied;
}

static const wchar_t* ScanErrorText(ScanError error) {
    switch (error) {
    case ScanError::unreadable: return L"无法完整读取客户端映像";
    case ScanError::invalid_image: return L"PE 映像或函数表无效";
    case ScanError::no_match: return L"未找到通过语义验证的注册代码";
    case ScanError::ambiguous: return L"找到多个通过语义验证的注册位置";
    }
    return L"偏移扫描失败";
}

struct PinJob { DWORD pid; ULONGLONG start; };

static bool PatchUncensor(const PinJob& job) {
    const auto pid = job.pid;
    const WinHandle reader(OpenProcess(readAccess, FALSE, pid));
    if (!reader) return false;
    const auto created = StartTime(reader.get());
    if (created != job.start) return false;

    wchar_t path[1024]{};
    DWORD pathSize = std::size(path);
    if (!QueryFullProcessImageNameW(reader.get(), 0, path, &pathSize)) return false;
    const auto kind = KindFromPath(path);
    const auto* fallback = OffForKind(kind);
    if (!fallback) return false;
    if (AgeMs(created) >= PATCH_ACTIVE_MS) {
        AntiSetKind(kind, 5);
        return false;
    }

    wchar_t portal[32]{};
    const bool knownPortal = ReadWtfPortal(path, portal, std::size(portal));
    const bool cn = knownPortal && _wcsicmp(portal, L"CN") == 0;
    wchar_t locale[32]{};
    const bool needsLocale = kind == CK_RETAIL &&
        ReadWtfValue(path, "SET textLocale", locale, std::size(locale)) && !_wcsicmp(locale, L"zhCN");
    if (!cn) {
        AntiSetKind(kind, knownPortal ? 3 : 4);
        if (!knownPortal) LogMsg(L"pid %lu: 无法确认国服 portal，跳过反和谐", pid);
        if (!needsLocale) return false;
    } else {
        AntiSetKind(kind, 0);
    }

    std::array<std::uint8_t, 0x12000> fileHeaders;
    std::size_t headerSize = 0;
    if (const File exe(_wfopen(path, L"rb")); exe)
        headerSize = fread(fileHeaders.data(), 1, fileHeaders.size(), exe.get());
    if (!headerSize) {
        if (cn) AntiSetKind(kind, 4);
        LogMsg(L"pid %lu: 无法读取客户端文件的 PE 头", pid);
        PinLog("PE headers unavailable pid=%lu", pid);
        return false;
    }

    // Code sections become readable in stages during startup.
    if (const auto age = AgeMs(created); age < 200) {
        if (WaitForSingleObject(reader.get(), 200 - static_cast<DWORD>(age)) != WAIT_TIMEOUT) return false;
    }

    std::expected<ResolvedOffsets, ScanError> scanned = std::unexpected(ScanError::unreadable);
    std::uintptr_t base = 0;
    const auto scanEnd = GetTickCount64() + 2500;
    const MemoryReader read = [&](auto address, auto bytes) {
        return ReadMemory(reader.get(), address, bytes.data(), bytes.size());
    };
    try {
        do {
            if (!g_thrRunning) return false;
            base = reinterpret_cast<std::uintptr_t>(FindWowModuleBase(reader.get(), pid));
            if (base) scanned = ScanOffsets(read, base, *fallback, std::span(fileHeaders).first(headerSize));
            if (scanned) break;
            const auto error = scanned.error();
            const bool starting = error == ScanError::no_match && AgeMs(created) < 1000;
            if (error != ScanError::unreadable && !starting) break;
        } while (GetTickCount64() < scanEnd && WaitForSingleObject(reader.get(), 25) == WAIT_TIMEOUT);
    } catch (const std::bad_alloc&) {
        scanned = std::unexpected(ScanError::unreadable);
    }
    if (!scanned) {
        if (cn) AntiSetKind(kind, 4);
        LogMsg(L"pid %lu: %ls", pid, ScanErrorText(scanned.error()));
        PinLog("PE scan pid=%lu failed status=%d", pid, static_cast<int>(scanned.error()));
        return false;
    }
    const auto& offsets = scanned->offsets;
    if (!cn) {
        SetImageReady(pid, created, true);
        return false;
    }
    const auto elapsed = AgeMs(created);
    if (elapsed >= PATCH_ACTIVE_MS) {
        AntiSetKind(kind, 5);
        return false;
    }

    const WinHandle writer(OpenProcess(writeAccess, FALSE, pid));
    const auto address = base + offsets.uncensor_rva;
    BYTE current = 0;
    if (!writer || StartTime(writer.get()) != created || !WritableAddress(writer.get(), address, 1) ||
        !ReadMemory(reader.get(), address, &current, sizeof(current)) || current > 1) {
        AntiSetKind(kind, 4);
        LogMsg(L"pid %lu: 默认值地址无法安全写入", pid);
        return false;
    }

    // Keep service-object reads and writes off the startup byte writer.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    const auto end = GetTickCount64() + (PATCH_ACTIVE_MS - elapsed);
    std::atomic_bool ambiguousService{false};
    bool serviceSynchronized = false;
    std::jthread service;
    auto normalize = [&](std::stop_token stop, ULONGLONG firstWrite) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        ServiceState state;
        bool firstCheck = true;
        while (!stop.stop_requested() && g_thrRunning && GetTickCount64() < end) {
            const auto result = NormalizeService(writer.get(), base, *scanned, state);
            const auto checkedAt = AgeMs(created);
            if (result == ServiceResult::ambiguous) ambiguousService = true;
            if (firstCheck) {
                firstCheck = false;
                if (!ambiguousService) SetImageReady(pid, created, true);
                PinLog("pin pid=%lu sig=0x%lX default=0x%lX service=0x%lX scan_age_ms=%llu first_write_ms=%llu initial=%u",
                       pid, static_cast<unsigned long>(offsets.sig_rva), static_cast<unsigned long>(offsets.uncensor_rva),
                       static_cast<unsigned long>(offsets.svc_rva), elapsed, firstWrite, static_cast<unsigned>(current));
                if (offsets.region_rva) {
                    DWORD region{};
                    if (ReadMemory(reader.get(), base + offsets.region_rva, &region, sizeof(region)))
                        PinLog("region probe=%lu pid=%lu", region, pid);
                }
            }
            if (ambiguousService) return;
            if (result == ServiceResult::applied && !serviceSynchronized) {
                serviceSynchronized = true;
                AntiSetKind(kind, 1);
                PinLog("service synchronized pid=%lu age_ms=%llu zero=%s", pid, checkedAt,
                       !state.zeroString ? "already-zero" : state.allocatedString ? "allocated" : "shared");
                LogMsg(L"pid %lu: 反和谐服务对象已同步", pid);
            }
            if (WaitForSingleObject(writer.get(), 10) != WAIT_TIMEOUT) return;
        }
        if (!serviceSynchronized && !stop.stop_requested() && g_thrRunning) {
            AntiSetKind(kind, 4);
            PinLog("service not synchronized pid=%lu age_ms=%llu", pid, AgeMs(created));
            LogMsg(L"pid %lu: 窗口内未能同步反和谐服务对象", pid);
        }
    };

    unsigned writes = 0;
    bool writerFailed = false;
    const BYTE zero = 0;
    for (int failures = 0; g_thrRunning && !ambiguousService && GetTickCount64() < end;) {
        if (!WriteMemory(writer.get(), address, &zero, sizeof(zero))) {
            if (++failures > 64) {
                writerFailed = true;
                break;
            }
            continue;
        }
        failures = 0;
        if (++writes == 1) {
            const auto firstWrite = AgeMs(created);
            AntiSetKind(kind, 6);
            try {
                service = std::jthread(normalize, firstWrite);
            } catch (const std::exception&) {
                SetImageReady(pid, created, true);
                AntiSetKind(kind, 4);
                LogMsg(L"pid %lu: 无法启动服务对象线程", pid);
            }
        }
        if ((writes & 0xFFF) == 0 && WaitForSingleObject(writer.get(), 0) == WAIT_OBJECT_0) break;
    }
    const bool finishedWindow = GetTickCount64() >= end;
    if (service.joinable()) {
        if (!finishedWindow) service.request_stop();
        service.join();
    }
    if (ambiguousService) {
        SetImageReady(pid, created, false);
        AntiSetKind(kind, 4);
        PinLog("service ambiguous pid=%lu", pid);
        LogMsg(L"pid %lu: 服务对象、字段或字符串有歧义，已停止反和谐", pid);
    } else if (!writes) {
        AntiSetKind(kind, 4);
        LogMsg(L"pid %lu: 写入 overrideArchive 默认值失败", pid);
    }
    return g_thrRunning && finishedWindow && !writerFailed && !ambiguousService && serviceSynchronized;
}

static DWORD WINAPI UncensorPinThread(LPVOID param) {
    const std::unique_ptr<PinJob> job(static_cast<PinJob*>(param));
    const bool applied = PatchUncensor(*job);
    const std::lock_guard lock(g_pinCS);
    for (int i = 0; i < g_pinN; ++i) {
        auto& pin = g_pinPids[i];
        if (pin.pid == job->pid && pin.start == job->start) {
            pin.running = false;
            pin.applied = applied;
            break;
        }
    }
    return 0;
}

// 只保留仍在运行（且 pid 未被复用）的 Wow 进程去重记录。v1.15.0 之前
// 每轮按存活 pid 清理；改成按"最早加入"驱逐后，表满时会把仍在运行的客户端
// 挤掉，看门狗随后重新 PinOnce，重复叠加出多条永不退出的写线程。
// 注意不能用进程名快照判断存活：快照偶发失败会被误判成全部退出。
static void PrunePinPids(void) {
    const std::lock_guard lock(g_pinCS);
    int w = 0;
    for (int i = 0; i < g_pinN; i++) {
        BOOL keep = TRUE;
        const WinHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, g_pinPids[i].pid));
        if (!h) {
            // ERROR_INVALID_PARAMETER = pid 已不存在；其他失败（权限/瞬态）保守保留
            if (GetLastError() == ERROR_INVALID_PARAMETER) keep = FALSE;
        } else {
            const auto start = StartTime(h.get());
            if (start && start != g_pinPids[i].start) keep = FALSE;
        }
        if (keep) g_pinPids[w++] = g_pinPids[i];
    }
    g_pinN = w;
}

static BOOL PinOnce(DWORD pid) {
    // 按 pid + 进程启动时间去重：pid 复用时新进程仍会被重新锁定
    ULONGLONG st = GetProcStartTime(pid);
    if (!st) return FALSE;  // 拿不到启动时间（刚退出/权限不足）：下一轮再看，避免 0 与有效值不匹配导致重复 pin
    const std::lock_guard lock(g_pinCS);
    for (int i = 0; i < g_pinN; i++) {
        if (g_pinPids[i].pid == pid && g_pinPids[i].start == st) { return FALSE; }
    }
    if (g_pinN >= MAX_PROC) return FALSE;
    auto job = std::unique_ptr<PinJob>(new (std::nothrow) PinJob{pid, st});
    if (!job || !StartWorker(UncensorPinThread, job.get())) return FALSE;
    job.release();
    g_pinPids[g_pinN++] = {pid, st, false, true, false};
    return TRUE;
}

static DWORD WINAPI UncensorWatchThread(LPVOID) {
    // HIGHEST 足够；监视线程不能和写线程一起用 TIME_CRITICAL，否则系统线程被饿死
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (g_thrRunning) {
        PrunePinPids();
        DWORD pids[16];
        int n = FindNewWowPids(pids, 16);
        if (n < 0)
            n = FindProcesses(IsWowName, pids, 16);  // 轻量 API 不可用时退回全量
        for (int i = 0; i < n; i++) {
            PinOnce(pids[i]);  // 内部按 pid+启动时间去重
        }
        Sleep(100);  // 100ms 轮询：Wow 启动 ~759ms 就要注册默认值，需要尽快 pin
    }
    return 0;
}

struct LocaleCandidate {
    std::uintptr_t address{};
    std::uintptr_t region{};
    std::size_t regionSize{};
};

struct LocalePlan {
    LocaleCandidate raw;
    LocaleCandidate parsed;
};

static bool MatchLocale(std::span<const BYTE> bytes, std::size_t at, bool parsed, DWORD& value) {
    const auto entry = bytes.subspan(at);
    if (entry.size() < (parsed ? 12u : sizeof(RAW_CDE)) || memcmp(entry.data(), RAW_CDE, 4))
        return false;
    memcpy(&value, entry.data() + 4, sizeof(value));
    if (value > 11) return false;
    if (!parsed) return memcmp(entry.data() + 8, RAW_CDE + 8, sizeof(RAW_CDE) - 8) == 0;
    if (memcmp(entry.data() + 8, SENTINEL, sizeof(SENTINEL))) return false;
    const auto lo = at > 0x100 ? at - 0x100 : 0;
    const auto hi = std::min(at + 0x100, bytes.size());
    const auto context = bytes.subspan(lo, hi - lo);
    return ContainsBytes(context.data(), context.size(), PAIR_65, sizeof(PAIR_65)) &&
           ContainsBytes(context.data(), context.size(), PAIR_84, sizeof(PAIR_84));
}

static bool WritableRegion(const MEMORY_BASIC_INFORMATION& page) {
    return page.State == MEM_COMMIT && PrivateWritablePage(page.Protect) &&
           (page.Type == MEM_PRIVATE || (page.Type == MEM_MAPPED && (page.Protect & PAGE_WRITECOPY)));
}

struct LocaleRange {
    std::uintptr_t address;
    std::size_t size;
};

static std::expected<LocalePlan, LocaleResult> FindLocalePlan(HANDLE process, ULONGLONG deadline) {
    std::vector<LocaleRange> ranges;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto maxAddr = reinterpret_cast<std::uintptr_t>(system.lpMaximumApplicationAddress);
    for (std::uintptr_t addr = 0; addr <= maxAddr;) {
        MEMORY_BASIC_INFORMATION page{};
        if (VirtualQueryEx(process, reinterpret_cast<const void*>(addr), &page, sizeof(page)) != sizeof(page))
            return std::unexpected(LocaleResult::unreadable);
        const auto start = reinterpret_cast<std::uintptr_t>(page.BaseAddress);
        if (WritableRegion(page)) ranges.push_back({start, page.RegionSize});
        if (!page.RegionSize || start + page.RegionSize <= addr)
            return std::unexpected(LocaleResult::unreadable);
        addr = start + page.RegionSize;
    }

    constexpr std::size_t chunkSize = 4 * 1024 * 1024;
    constexpr std::size_t context = 0x100;
    std::atomic_size_t next{};
    std::atomic_bool ambiguous{false}, unreadable{false};
    std::mutex matches;
    LocalePlan plan;
    auto record = [&](LocaleCandidate& slot, LocaleCandidate candidate) {
        const std::lock_guard lock(matches);
        if (slot.address) ambiguous = true;
        else slot = candidate;
    };
    auto scan = [&] {
        try {
            std::vector<BYTE> buffer(chunkSize + 2 * context);
            while (g_thrRunning && GetTickCount64() < deadline && !ambiguous && !unreadable) {
                const auto i = next.fetch_add(1);
                if (i >= ranges.size()) break;
                const auto [address, length] = ranges[i];
                for (std::size_t off = 0; off < length && GetTickCount64() < deadline &&
                     g_thrRunning && !ambiguous && !unreadable; off += chunkSize) {
                    const auto chunk = std::min(chunkSize, length - off);
                    const auto lo = off > context ? off - context : 0;
                    const auto hi = off + chunk + std::min(context, length - off - chunk);
                    const auto bytes = std::span(buffer).first(hi - lo);
                    if (!ReadMemory(process, address + lo, bytes.data(), bytes.size())) {
                        unreadable = true;
                        break;
                    }
                    const BYTE* cursor = bytes.data() + (off - lo);
                    const BYTE* end = cursor + chunk;
                    while (cursor < end && !ambiguous) {
                        const auto* anchor = static_cast<const BYTE*>(memchr(cursor, 0x06, end - cursor));
                        if (!anchor) break;
                        cursor = anchor + 1;
                        const auto at = static_cast<std::size_t>(anchor - bytes.data());
                        const auto entry = address + lo + at;
                        DWORD value{};
                        if (MatchLocale(bytes, at, false, value)) record(plan.raw, {entry, address, length});
                        if (entry % alignof(DWORD) == 0 && MatchLocale(bytes, at, true, value))
                            record(plan.parsed, {entry, address, length});
                    }
                }
            }
        } catch (const std::bad_alloc&) {
            unreadable = true;
        }
    };
    {
        const auto count = std::min<std::size_t>(ranges.size(), 8);
        std::vector<std::jthread> workers;
        workers.reserve(count);
        for (std::size_t i = 0; i < count; ++i) workers.emplace_back(scan);
    }
    if (ambiguous) return std::unexpected(LocaleResult::ambiguous);
    if (!g_thrRunning || GetTickCount64() >= deadline) return std::unexpected(LocaleResult::stopped);
    if (unreadable) return std::unexpected(LocaleResult::unreadable);
    if (!plan.parsed.address) return std::unexpected(LocaleResult::no_match);
    return plan;
}

struct FullScanJob { DWORD pid; ULONGLONG start; DWORD target; };
static bool g_fullScanBusy = false;

static std::optional<DWORD> ReadLocaleCandidate(HANDLE process, const LocaleCandidate& candidate, bool parsed) {
    const auto offset = candidate.address - candidate.region;
    const auto lo = offset > 0x100 ? offset - 0x100 : 0;
    const auto length = (offset - lo) + std::min<std::size_t>(0x100, candidate.regionSize - offset);
    std::array<BYTE, 0x200> buffer{};
    DWORD value{};
    if (!ReadMemory(process, candidate.region + lo, buffer.data(), length) ||
        !MatchLocale(std::span(buffer).first(length), offset - lo, parsed, value) ||
        !WritableAddress(process, candidate.address + sizeof(DWORD), sizeof(DWORD)))
        return std::nullopt;
    return value;
}

static LocaleResult ApplyLocale(const FullScanJob& job) {
    const WinHandle reader(OpenProcess(readAccess, FALSE, job.pid));
    if (!reader || StartTime(reader.get()) != job.start) return LocaleResult::stopped;
    const auto age = AgeMs(job.start);
    if (age >= PATCH_ACTIVE_MS) return LocaleResult::stopped;
    const auto deadline = GetTickCount64() + (PATCH_ACTIVE_MS - age);
    const auto plan = FindLocalePlan(reader.get(), deadline);
    if (!plan) return plan.error();

    const WinHandle writer(OpenProcess(writeAccess, FALSE, job.pid));
    if (!writer || StartTime(writer.get()) != job.start) return LocaleResult::unreadable;
    const auto parsed = ReadLocaleCandidate(writer.get(), plan->parsed, true);
    const auto raw = plan->raw.address ? ReadLocaleCandidate(writer.get(), plan->raw, false) :
                                         std::optional<DWORD>{job.target};
    if (!parsed || !raw) return LocaleResult::unreadable;
    if (!g_thrRunning || GetTickCount64() >= deadline || !ImageReady(job.pid, job.start)) return LocaleResult::stopped;
    auto apply = [&](const LocaleCandidate& candidate, DWORD current) {
        return current == job.target || WriteMemory(writer.get(), candidate.address + sizeof(DWORD),
                                                    &job.target, sizeof(job.target));
    };
    if (!apply(plan->parsed, *parsed)) return LocaleResult::write_error;
    if (!apply(plan->raw, *raw))
        LogMsg(L"pid %lu: 已修正载入界面运行时表，原始副本写入失败", job.pid);
    return LocaleResult::applied;
}

static DWORD WINAPI FullScanThread(LPVOID parameter) {
    const std::unique_ptr<FullScanJob> job(static_cast<FullScanJob*>(parameter));
    LocaleResult result;
    try {
        result = ApplyLocale(*job);
    } catch (const std::exception&) {
        result = LocaleResult::unreadable;
    }
    const std::lock_guard lock(g_patchCS);
    g_fullScanBusy = false;
    for (int i = 0; i < g_targetCount; ++i) {
        auto& target = g_targets[i];
        if (target.pid != job->pid || target.startTime != job->start) continue;
        if (result != target.lastResult) {
            switch (result) {
            case LocaleResult::no_match: LogMsg(L"pid %lu: 尚未找到载入界面运行时表", job->pid); break;
            case LocaleResult::ambiguous: LogMsg(L"pid %lu: 找到多个载入界面候选，已停止处理", job->pid); break;
            case LocaleResult::unreadable: LogMsg(L"pid %lu: 载入界面候选无法完整读取或复核", job->pid); break;
            case LocaleResult::write_error: LogMsg(L"pid %lu: 载入界面写入失败", job->pid); break;
            case LocaleResult::applied: LogMsg(L"pid %lu: 载入界面运行时表已修正", job->pid); break;
            default: break;
            }
        }
        target.lastResult = result;
        target.parsedDone = result == LocaleResult::applied;
        break;
    }
    return 0;
}

static int TakePendingTarget(DWORD pid, int *target) {
    for (int i = 0; i < g_pendingN; i++) {
        if (g_pending[i].pid == pid) {
            *target = g_pending[i].target;
            g_pending[i] = g_pending[--g_pendingN];
            return 1;
        }
    }
    return 0;
}
static void ExpirePending(void) {
    ULONGLONG now = GetTickCount64();
    int w = 0;
    for (int i = 0; i < g_pendingN; i++) {
        if (now - g_pending[i].time < 60000) g_pending[w++] = g_pending[i];
    }
    g_pendingN = w;
}
// 初始化/重置一个扫描目标（新进程或 pid 复用）。quiet = 非国服门户。
static void ResetTarget(int slot, DWORD pid, ULONGLONG st) {
    int pendingTarget;
    g_targets[slot].pid = pid;
    g_targets[slot].startTime = st;
    g_targets[slot].target = TakePendingTarget(pid, &pendingTarget) ? pendingTarget : TargetForProcess(st);
    g_targets[slot].lastScan = 0;
    g_targets[slot].parsedDone = FALSE;
    g_targets[slot].lastResult = LocaleResult::pending;
    wchar_t pp[1024], po[32] = L"";
    g_targets[slot].quiet = GetProcessPath(pid, pp, 1024) &&
        ReadWtfPortal(pp, po, 32) && _wcsicmp(po, L"CN") != 0;
    if (g_targets[slot].quiet) PinLog("locale quiet portal=%ls pid=%lu", po, (unsigned long)pid);
}
static void PatchAll(void) {
    const std::lock_guard lock(g_patchCS);
    DWORD all[16];
    int na = FindProcesses(IsWowName, all, 16);
    DWORD pids[16];
    int n = 0;
    BOOL anyRetail = FALSE;
    BOOL anyOther = FALSE;
    BOOL anyOtherReady = FALSE;
    ClientKind otherKind = CK_RETAIL;
    // 界面修复只针对正式服（_retail_），且载入界面跟着语言走：textLocale=zhCN 才修。
    // 美服简体客户端同样是 7.0 载入图，也需要修复；非 zhCN 正式服只做反和谐。
    for (int i = 0; i < na; i++) {
        // 已处理过的进程不再读路径/WTF：只监视有没有新的客户端启动。
        BOOL known = FALSE;
        for (int j = 0; j < g_targetCount; j++) if (g_targets[j].pid == all[i]) { known = TRUE; break; }
        if (!known)
            for (int j = 0; j < g_doneN; j++) if (g_done[j] == all[i]) { known = TRUE; break; }
        if (known) {
            anyRetail = TRUE;
            pids[n++] = all[i];
            continue;
        }
        wchar_t path[1024];
        BOOL have = GetProcessPath(all[i], path, 1024);
        ClientKind kind = have ? KindFromPath(path) : CK_RETAIL;
        if (kind == CK_RETAIL) {
            anyRetail = TRUE;
        } else if (kind != CK_FOREVER) {
            anyOther = TRUE;  // 经典系：界面修复只做正式服
            if (MetaForKind(kind)) { anyOtherReady = TRUE; otherKind = kind; }
            continue;
        }
        if (kind != CK_RETAIL) continue;
        if (!have) continue;
        {
            wchar_t tl[32] = L"";
            if (!ReadWtfValue(path, "SET textLocale", tl, 32) || _wcsicmp(tl, L"zhCN") != 0) {
                static ULONGLONG lastSkipLog = 0;
                ULONGLONG nowt = GetTickCount64();
                if (nowt - lastSkipLog > 10000) {
                    lastSkipLog = nowt;
                    PinLog("locale skip textLocale=%ls pid=%lu", tl, (unsigned long)all[i]);
                }
                continue;
            }
        }
        pids[n++] = all[i];
    }
    g_retailAny = anyRetail;
    g_otherClient = anyOther;
    g_otherReady = anyOtherReady;
    g_otherKind = (int)otherKind;
    if (n == 0) {
        g_gameRunning = na > 0;
        g_retailRunning = FALSE;
        g_localeAmbiguous = false;
        g_targetCount = 0;
        g_doneN = 0;
        return;
    }
    g_gameRunning = TRUE;
    g_retailRunning = TRUE;
    ExpirePending();
    int w = 0;
    for (int i = 0; i < g_targetCount; i++) {
        BOOL alive = FALSE;
        for (int j = 0; j < n; j++) if (g_targets[i].pid == pids[j]) { alive = TRUE; break; }
        if (alive) g_targets[w++] = g_targets[i];
    }
    g_targetCount = w;
    w = 0;
    for (int i = 0; i < g_doneN; i++) {
        BOOL alive = FALSE;
        for (int j = 0; j < n; j++) if (g_done[i] == pids[j]) { alive = TRUE; break; }
        if (alive) g_done[w++] = g_done[i];
    }
    g_doneN = w;
    for (int i = 0; i < n; i++) {
        ULONGLONG st = GetProcStartTime(pids[i]);
        // 启动已超过 2 分钟窗口的客户端：不再扫描、不再写，直接放手。
        // （重启 patcher 时已在游戏中的进程就属于这一类。）
        if (st) {
            if (AgeMs(st) >= PATCH_ACTIVE_MS) {
                BOOL doneAlready = FALSE;
                for (int d = 0; d < g_doneN; d++) if (g_done[d] == pids[i]) { doneAlready = TRUE; break; }
                if (!doneAlready && g_doneN < MAX_PROC) {
                    g_done[g_doneN++] = pids[i];
                    PinLog("skip old process pid=%lu", (unsigned long)pids[i]);
                }
                continue;
            }
        }
        int j;
        for (j = 0; j < g_targetCount; j++) if (g_targets[j].pid == pids[i]) break;
        if (j == g_targetCount) {
            if (g_targetCount < MAX_PROC) {
                // pid 被新进程复用时清掉旧的 done 记录，否则新进程会被误跳过
                for (int d = 0; d < g_doneN; d++) if (g_done[d] == pids[i]) { g_done[d] = g_done[--g_doneN]; break; }
                LogMsg(L"检测到游戏进程 (pid %lu)", (unsigned long)pids[i]);
                ResetTarget(g_targetCount, pids[i], st);
                g_targetCount++;
                PinOnce(pids[i]);
            }
        } else if (g_targets[j].startTime != st) {
            ResetTarget(j, pids[i], st);
            PinOnce(pids[i]);
            for (int d = 0; d < g_doneN; d++) if (g_done[d] == pids[i]) { g_done[d] = g_done[--g_doneN]; break; }
        }
    }
    int lastVal = 11, jackpot = 0;
    BOOL localeDone = FALSE, localeExpired = FALSE;
    bool localeAmbiguous = false;
    for (int i = 0; i < g_targetCount; i++) {
        BOOL done = FALSE;
        for (int d = 0; d < g_doneN; d++) if (g_done[d] == g_targets[i].pid) { done = TRUE; break; }
        auto& target = g_targets[i];
        const auto age = AgeMs(target.startTime);
        if (!done && target.startTime) {
            const auto now = GetTickCount64();
            const bool expired = age >= PATCH_ACTIVE_MS || (target.quiet && target.parsedDone && age > 25000);
            if (expired || target.lastResult == LocaleResult::ambiguous) {
                if (g_doneN < MAX_PROC) g_done[g_doneN++] = target.pid;
                done = TRUE;
            } else if (!g_fullScanBusy && (!target.lastScan || now - target.lastScan >= (age < 15000 ? 1000 : 15000)) &&
                       ImageReady(target.pid, target.startTime)) {
                target.lastScan = now;
                auto job = std::unique_ptr<FullScanJob>(
                    new (std::nothrow) FullScanJob{target.pid, target.startTime, static_cast<DWORD>(target.target)});
                if (job && StartWorker(FullScanThread, job.get())) {
                    job.release();
                    g_fullScanBusy = true;
                }
            }
        }
        if (target.lastResult == LocaleResult::ambiguous) localeAmbiguous = true;
        if (target.parsedDone) localeDone = TRUE;
        else if (done && age >= PATCH_ACTIVE_MS) localeExpired = TRUE;
        if (g_targets[i].target == 6) jackpot = 1;
        else if (g_targets[i].target == 2) jackpot = 2;
        else if (g_targets[i].target == 1) jackpot = 3;
        lastVal = g_targets[i].target;
    }
    g_lastValue = lastVal;
    g_localeDone = localeDone;
    g_localeAmbiguous = localeAmbiguous;
    g_localeExpired = localeExpired;
    if (jackpot == 1) LogMsg(L"你中奖了！扎昆守护着你！");
    if (jackpot == 2) LogMsg(L"龙飞走了，堡垒化了…");
    if (jackpot == 3) LogMsg(L"光源远征了…");
}

static bool AutoExitReady() {
    const std::unique_lock patchLock(g_patchCS, std::try_to_lock);
    if (!patchLock) return false;
    const std::unique_lock pinLock(g_pinCS, std::try_to_lock);
    if (!pinLock) return false;

    const bool hasApplied = std::ranges::any_of(std::span(g_pinPids).first(g_pinN),
                                               [](const auto& pin) { return pin.applied; });
    if (!hasApplied && std::ranges::none_of(std::span(g_targets).first(g_targetCount),
                                           [](const auto& target) { return target.parsedDone; }))
        return false;

    // Take a fresh snapshot so a newly launched client can keep the app open.
    std::array<DWORD, MAX_PROC + 1> pids{};
    std::array<ULONGLONG, MAX_PROC + 1> starts{};
    const int count = FindProcesses(IsWowName, pids.data(), static_cast<int>(pids.size()), starts.data());
    if (count <= 0 || count > MAX_PROC) return false;
    std::array<ClientPatchProgress, MAX_PROC> progress{};
    for (int i = 0; i < count; ++i) {
        const auto pid = pids[i];
        const auto start = starts[i];
        if (!start || AgeMs(start) < PATCH_ACTIVE_MS) {
            progress[i] = ClientPatchProgress::waiting;
            continue;
        }
        const auto pins = std::span(g_pinPids).first(g_pinN);
        const auto pin = std::ranges::find_if(pins, [&](const auto& entry) {
            return entry.pid == pid && entry.start == start;
        });
        if (pin != pins.end() && pin->running) {
            progress[i] = ClientPatchProgress::waiting;
            continue;
        }
        const bool localeApplied = std::ranges::any_of(std::span(g_targets).first(g_targetCount),
            [&](const auto& target) { return target.pid == pid && target.startTime == start && target.parsedDone; });
        progress[i] = localeApplied || (pin != pins.end() && pin->applied) ?
            ClientPatchProgress::applied : ClientPatchProgress::finished;
    }
    return ShouldAutoExit(std::span(progress).first(count), g_fullScanBusy);
}

static constexpr wchar_t SETTINGS_KEY[] = L"Software\\CNWoWPatcher";
static constexpr wchar_t AUTO_EXIT_VALUE[] = L"AutoExit";

static bool LoadAutoExit() {
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, SETTINGS_KEY, AUTO_EXIT_VALUE, RRF_RT_REG_DWORD,
                       nullptr, &value, &size) == ERROR_SUCCESS && value == 1;
}

static bool SaveAutoExit(bool enabled) {
    HKEY rawKey{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, SETTINGS_KEY, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &rawKey, nullptr) != ERROR_SUCCESS)
        return false;
    const RegistryKey key(rawKey);
    const DWORD value = enabled ? 1u : 0u;
    return RegSetValueExW(key.get(), AUTO_EXIT_VALUE, 0, REG_DWORD,
                         reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
}

static void TrayShow(void) { Shell_NotifyIconW(NIM_ADD, &g_nid); }
static void TrayHide(void) { Shell_NotifyIconW(NIM_DELETE, &g_nid); }

static LRESULT WINAPI OnCtlColor(HWND hwnd, HDC hdc, HWND child, int) {
    int id = GetDlgCtrlID(child);
    SetBkMode(hdc, TRANSPARENT);
    if (id == IDC_STATUS_LBL || id == IDC_BNET_LBL || id == IDC_HINT_LBL || id == IDC_TOP_LBL) {
        if (id == IDC_HINT_LBL) SetTextColor(hdc, g_hintColor);
        else if (id == IDC_TOP_LBL) SetTextColor(hdc, COL_MUTED);
        else SetTextColor(hdc, COL_TEXT);
        return (LRESULT)g_brBG.get();
    }
    if (id == IDC_CHAOS || id == IDC_AUTO_EXIT) {
        SetTextColor(hdc, COL_TEXT);
        return (LRESULT)g_brBG.get();
    }
    return DefWindowProcW(hwnd, WM_CTLCOLORBTN, (WPARAM)hdc, (LPARAM)child);
}
static COLORREF g_bnetColor = COL_GRAY, g_statusColor = COL_GRAY;
static BOOL g_btnHover = FALSE;
static void SetDot(HWND dot, COLORREF *store, COLORREF c) {
    if (*store == c) return;
    *store = c;
    InvalidateRect(dot, NULL, TRUE);
}
static void SetTextIfChanged(HWND h, const wchar_t *s) {
    wchar_t cur[256];
    GetWindowTextW(h, cur, 256);
    if (wcscmp(cur, s) != 0) SetWindowTextW(h, s);
}
// 不做运行期校验：补丁只在进程启动后的 2 分钟窗口内有效，
// 窗口外的进程完全放手，只保留新进程监视。
static DWORD WINAPI PollThread(LPVOID) {
    while (g_thrRunning) {
        PatchAll();
        Sleep(500);
    }
    return 0;
}
// 取运行中 Wow 的区域（portal）：返回 TRUE 表示需要反和谐（portal=CN 或读取失败），
// 非 CN 时把 portal 名写入 out（状态栏显示“US 服无需反和谐”这类文案）。
static BOOL GetRunningPortal(wchar_t *out, size_t cap) {
    out[0] = 0;
    DWORD pids[16];
    int n = FindProcesses(IsWowName, pids, 16);
    for (int i = 0; i < n; i++) {
        wchar_t path[1024], portal[32] = L"";
        if (!GetProcessPath(pids[i], path, 1024)) continue;
        ClientKind kind = KindFromPath(path);
        if (!MetaForKind(kind)) continue;
        if (!ReadWtfPortal(path, portal, 32)) return TRUE;
        if (!out[0]) { wcsncpy(out, portal, cap - 1); out[cap - 1] = 0; }
        if (_wcsicmp(portal, L"CN") == 0) return TRUE;
    }
    return FALSE;
}
static const wchar_t *AntiStateText(LONG st) {
    if (st == 3) return L"非国服无需反和谐";
    if (st == 4) return L"反和谐验证失败";
    if (st == 5) return L"反和谐已过窗口";
    if (st == 6) return L"等待反和谐服务对象";
    return st == 1 ? L"反和谐" : L"反和谐处理中";
}
static void UpdateUI(void) {
    if (!g_hwnd) return;
    // 进程快照 + WTF 读取每 5 秒一次即可，窗口刷新由 1 秒 timer 驱动
    static ULONGLONG lastProbe = 0;
    static BOOL bnetCached = FALSE, antiCached = TRUE;
    static wchar_t portalCached[32] = L"";
    ULONGLONG probeNow = GetTickCount64();
    if (probeNow - lastProbe >= 5000) {
        lastProbe = probeNow;
        bnetCached = BattleNetRunning();
        portalCached[0] = 0;
        antiCached = GetRunningPortal(portalCached, 32);
    }
    BOOL bnet = bnetCached;
    SetTextIfChanged(g_lblBnet, bnet ? L"战网：运行中" : L"战网：未运行");
    SetDot(g_dotBnet, &g_bnetColor, bnet ? COL_GREEN : COL_GRAY);
    // 经典系必须从战网启动：按钮画成禁用样式（左键点会弹提示），但保持窗口
    // 启用——真禁用会让右键切换客户端的菜单也收不到鼠标消息，直接锁死。
    BOOL classicTarget = IsClassicFamily(g_launchTarget);
    if (classicTarget) {
        SetTextIfChanged(g_lblHint, L"请从战网启动（版本在战网启动器里选择）");
        g_hintColor = COL_GOLD;
    } else if (bnet) {
        SetTextIfChanged(g_lblHint, L"多开/重开后若未生效，请反馈");
        g_hintColor = COL_GOLD;
    } else {
        SetTextIfChanged(g_lblHint, L"⚠ 战网未运行，仅可查看登录界面");
        g_hintColor = COL_ORANGE;
    }
    if (g_gameRunning) {
        BOOL anti = antiCached;
        wchar_t *portal = portalCached;
        wchar_t noAnti[48] = L"非国服无需反和谐";
        if (!anti && portal[0])
            swprintf(noAnti, 48, L"%ls 服无需反和谐", portal);
        BOOL did = FALSE;
        wchar_t buf[128];
        if (g_retailRunning) {
            LONG st = g_kindAnti[CK_RETAIL];
            BOOL locale = g_localeDone;
            const wchar_t *antiText = anti ? AntiStateText(st) : noAnti;
            const wchar_t *head = g_localeAmbiguous ? L"载入界面匹配有歧义"
                                  : locale ? L"已生效"
                                  : g_localeExpired ? L"已过处理窗口" : L"处理中";
            swprintf(buf, 128, L"%ls · %ls → %d.0 · %ls", head,
                     ChaosChecked() ? L"混乱模式" : L"载入界面版本",
                     g_lastValue + 1, antiText);
            SetTextIfChanged(g_lblStatus, buf);
            did = locale && !g_localeAmbiguous && (!anti || st == 1);
        } else if (g_retailAny) {
            // 正式服但 textLocale 不是 zhCN：只做反和谐，载入界面跟着语言走不用管
            LONG st = g_kindAnti[CK_RETAIL];
            if (!anti) {
                swprintf(buf, 128, L"游戏运行中 · %ls", noAnti);
                SetTextIfChanged(g_lblStatus, buf);
            } else if (st != 1) {
                swprintf(buf, 128, L"游戏运行中 · %ls（正式服）", AntiStateText(st));
                SetTextIfChanged(g_lblStatus, buf);
            } else {
                SetTextIfChanged(g_lblStatus, L"已生效 · 反和谐（正式服）");
                did = TRUE;
            }
        } else if (g_otherClient) {
            LONG st = (LONG)g_kindAnti[g_otherKind];
            if (!g_otherReady) {
                SetTextIfChanged(g_lblStatus, L"游戏运行中 · 该客户端尚未适配");
            } else {
                const ClientMeta *cm = MetaForKind(static_cast<ClientKind>(g_otherKind.load()));
                const wchar_t *label = cm ? cm->label : L"客户端";
                if (!anti) {
                    swprintf(buf, 128, L"游戏运行中 · %ls · %ls", label, noAnti);
                    SetTextIfChanged(g_lblStatus, buf);
                } else if (st != 1) {
                    swprintf(buf, 128, L"游戏运行中 · %ls · %ls", label, AntiStateText(st));
                    SetTextIfChanged(g_lblStatus, buf);
                } else {
                    swprintf(buf, 128, L"已生效 · 反和谐（%ls）", label);
                    SetTextIfChanged(g_lblStatus, buf);
                    did = TRUE;
                }
            }
        } else {
            LONG st = g_kindAnti[CK_FOREVER];
            if (!anti) {
                swprintf(buf, 128, L"游戏运行中 · %ls（无限服）", noAnti);
                SetTextIfChanged(g_lblStatus, buf);
            } else if (st != 1) {
                swprintf(buf, 128, L"游戏运行中 · %ls（无限服）", AntiStateText(st));
                SetTextIfChanged(g_lblStatus, buf);
            } else {
                SetTextIfChanged(g_lblStatus, L"已生效 · 反和谐（无限服）");
                did = TRUE;
            }
        }
        SetDot(g_dotStatus, &g_statusColor, did ? COL_GREEN : COL_GRAY);
    } else {
        SetTextIfChanged(g_lblStatus, L"等待游戏启动…");
        SetDot(g_dotStatus, &g_statusColor, COL_GRAY);
    }
}

static void OpenLogWindow(void);
// 追加一个按键并维护序列前缀；凑满目标序列返回 TRUE（ci = 不区分大小写）。
static BOOL FeedKey(wchar_t *buf, int *len, const wchar_t *want, wchar_t ch, BOOL ci) {
    int n = (int)wcslen(want);
    buf[(*len)++] = ch;
    if (*len > n) { memmove(buf, buf + 1, (size_t)n * sizeof(wchar_t)); *len = n; }
    int match = ci ? _wcsnicmp(buf, want, *len) : wcsncmp(buf, want, *len);
    if (match != 0) *len = 0;
    if (*len == n && (ci ? _wcsicmp(buf, want) : wcscmp(buf, want)) == 0) { *len = 0; return TRUE; }
    return FALSE;
}
static void HandleKey(const wchar_t *k) {
    if (g_logOpen) return;
    static const wchar_t *KEY_WANT = L"uuddlrlrba";
    static const wchar_t *WORD_WANT = L"whosyourdaddy";
    BOOL isDir = (_wcsicmp(k, L"up") == 0 || _wcsicmp(k, L"down") == 0 ||
                  _wcsicmp(k, L"left") == 0 || _wcsicmp(k, L"right") == 0);
    if (isDir) {
        if (FeedKey(g_keyBuf, &g_keyBufLen, KEY_WANT, k[0], FALSE)) {
            g_wordBufLen = 0;
            OpenLogWindow();
        }
        g_wordBufLen = 0;
        return;
    }
    if (k[0] == L'b' || k[0] == L'a') {
        if (FeedKey(g_keyBuf, &g_keyBufLen, KEY_WANT, k[0], FALSE)) {
            g_wordBufLen = 0;
            OpenLogWindow();
            return;
        }
    } else {
        g_keyBufLen = 0;
    }
    if (FeedKey(g_wordBuf, &g_wordBufLen, WORD_WANT, k[0], TRUE)) {
        g_keyBufLen = 0;
        OpenLogWindow();
    }
}

static HWND g_logEdit;
static void LoadLogText() {
    const std::lock_guard lock(g_logCS);
    wchar_t text[64 * 162 + 1]{};
    auto* line = text;
    for (int i = 0; i < g_logCount; ++i) {
        const auto* message = g_logBuf[(g_logStart + i) % 64];
        line = std::copy_n(message, wcslen(message), line);
        *line++ = L'\r';
        *line++ = L'\n';
    }
    SetWindowTextW(g_logEdit, text);
}
// 深色标题栏（Win10 1809+ 的 DWMWA_USE_IMMERSIVE_DARK_MODE）。
static void SetDarkTitle(HWND hwnd) {
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    HRESULT (WINAPI *dwa)(HWND, DWORD, const void*, DWORD) =
        (HRESULT(WINAPI*)(HWND,DWORD,const void*,DWORD))(void*)GetProcAddress(dwm, "DwmSetWindowAttribute");
    if (dwa) { int pref = 2; dwa(hwnd, 33, &pref, sizeof(pref)); }
    FreeLibrary(dwm);
}
static void OpenLogWindow(void) {
    if (g_logOpen) return;
    g_logOpen = TRUE;
    g_hwndLog = CreateWindowExW(0, L"CNWoWPatcherLog", L"CN-WoW Patcher · Log",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 675, 525, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_hwndLog) { g_logOpen = FALSE; return; }
    SetDarkTitle(g_hwndLog);
    RECT cr; GetClientRect(g_hwndLog, &cr);
    g_logEdit = CreateWindowExW(0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL,
        0, 0, cr.right, cr.bottom, g_hwndLog, NULL, GetModuleHandleW(NULL), NULL);
    SendMessageW(g_logEdit, WM_SETFONT, (WPARAM)g_fontMono.get(), TRUE);

    RECT r; GetWindowRect(g_hwnd, &r);
    SetWindowPos(g_hwndLog, NULL, r.right + 8, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(g_hwndLog, SW_SHOW);

    LoadLogText();
    LogMsg(L"秘籍生效！Log 模式开启");
}

static void RefreshLog(void) {
    LoadLogText();
    SendMessageW(g_logEdit, EM_SETSEL, -1, -1);
}

static void ShowChaosMenu(HWND h);
static void ShowLaunchMenu(HWND h);

static LRESULT CALLBACK FwdProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    WNDPROC old = (WNDPROC)GetPropW(h, L"OLDPROC");
    if (h == g_chkChaos && (m == WM_RBUTTONUP || m == WM_CONTEXTMENU)) {
        ShowChaosMenu(h);
        return 0;
    }
    if (h == g_btnStart) {
        if (m == WM_RBUTTONUP || m == WM_CONTEXTMENU) {
            ShowLaunchMenu(h);
            return 0;
        }
        if (m == WM_MOUSEMOVE) {
            if (!g_btnHover) {
                g_btnHover = TRUE;
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, h, 0 };
                TrackMouseEvent(&tme);
                InvalidateRect(h, NULL, TRUE);
            }
        } else if (m == WM_MOUSELEAVE) {
            if (g_btnHover) {
                g_btnHover = FALSE;
                InvalidateRect(h, NULL, TRUE);
            }
        }
    }
    if ((m == WM_CHAR || m == WM_KEYDOWN) && g_hwnd && !g_logOpen)
        SendMessageW(g_hwnd, m, w, l);
    return CallWindowProcW(old, h, m, w, l);
}
static void Subclass(HWND ctl) {
    WNDPROC old = (WNDPROC)SetWindowLongPtrW(ctl, GWLP_WNDPROC, (LONG_PTR)FwdProc);
    SetPropW(ctl, L"OLDPROC", (HANDLE)old);
}

static void UpdateChaosLabel(void) {
    if (!ChaosChecked() || g_chaosFixed < 1 || g_chaosFixed > 12) {
        SetWindowTextW(g_chkChaos, L"混乱模式");
    } else {
        wchar_t label[16];
        swprintf(label, 16, L"%d.0", g_chaosFixed.load());
        SetWindowTextW(g_chkChaos, label);
    }
}
static void ApplyChaosSelection(int id) {
    if (id == IDM_CHAOS_RANDOM) {
        g_chaosFixed = 0;
    } else if (id > IDM_CHAOS_RANDOM && id <= IDM_CHAOS_RANDOM + 12) {
        g_chaosFixed = id - IDM_CHAOS_RANDOM;
    } else {
        return;
    }
    SendMessageW(g_chkChaos, BM_SETCHECK, BST_CHECKED, 0);
    g_chaosOn = TRUE;
    UpdateChaosLabel();
    RecordMode();
}
static void ShowChaosMenu(HWND h) {
    (void)h;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    UINT flags = MF_STRING | (g_chaosFixed == 0 ? MF_CHECKED : 0);
    AppendMenuW(menu, flags, IDM_CHAOS_RANDOM, L"混乱模式");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    for (int n = 1; n <= 12; n++) {
        wchar_t label[16];
        swprintf(label, 16, L"%d.0", n);
        UINT f = MF_STRING | (g_chaosFixed == n ? MF_CHECKED : 0);
        AppendMenuW(menu, f, IDM_CHAOS_RANDOM + n, label);
    }
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, NULL);
    DestroyMenu(menu);
}

static BOOL FindBattleNetPath(wchar_t *out, int cap) {
    DWORD pids[16];
    int n = FindProcesses(IsBnetName, pids, 16);
    for (int i = 0; i < n; i++) {
        if (GetProcessPath(pids[i], out, cap) && GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return TRUE;
    }
    const wchar_t *cand[] = {
        L"C:\\Program Files (x86)\\Battle.net\\Battle.net.exe",
        L"C:\\Program Files\\Battle.net\\Battle.net.exe",
    };
    for (int i = 0; i < 2; i++) {
        if (GetFileAttributesW(cand[i]) != INVALID_FILE_ATTRIBUTES) { wcsncpy(out, cand[i], cap - 1); out[cap - 1] = 0; return TRUE; }
    }
    return FALSE;
}
// 走战网的命令行启动（--exec="launch <product>"，带登录会话）。
// 成功返回 TRUE；战网不存在或启动失败返回 FALSE，由调用方回退直接启动。
static BOOL LaunchViaBattleNet(const wchar_t *product, const wchar_t *label) {
    wchar_t bn[1024];
    if (!FindBattleNetPath(bn, 1024)) return FALSE;
    wchar_t cmd[1200];
    swprintf(cmd, 1200, L"\"%ls\" --exec=\"launch %ls\"", bn, product);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        const WinHandle thread(pi.hThread), process(pi.hProcess);
        LogMsg(L"已通过战网启动%ls", label);
        return TRUE;
    }
    LogMsg(L"战网启动失败，回退直接启动");
    return FALSE;
}
static void LaunchGameEx(const wchar_t *path, const wchar_t *label) {
    if (path[0] == 0) {
        MessageBoxW(g_hwnd, L"找不到游戏，请先启动一次游戏。\n（未检测到运行中的 Wow.exe，注册表也无安装记录）", L"错误", MB_ICONWARNING);
        return;
    }
    int launchTarget = TargetForMode();
    wchar_t cmd[1100];
    swprintf(cmd, 1100, L"\"%ls\"", path);
    wchar_t dir[1024]; wcscpy(dir, path);
    wchar_t *slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        const WinHandle thread(pi.hThread), process(pi.hProcess);
        const std::lock_guard lock(g_patchCS);
        if (g_pendingN < MAX_PROC) {
            g_pending[g_pendingN].pid = pi.dwProcessId;
            g_pending[g_pendingN].target = launchTarget;
            g_pending[g_pendingN].time = GetTickCount64();
            g_pendingN++;
        }
        LogMsg(L"启动%ls: %ls", label, path);
    } else {
        MessageBoxW(g_hwnd, L"启动失败", L"错误", MB_ICONERROR);
    }
}
static void LaunchGame(void) {
    DetectWowPath();
    // 正式服优先走战网 --exec（带登录会话）；注意产品名是首字母大写的 WoW，
    // 小写 wow 不会被战网识别（实测只会打开战网、不拉游戏）。
    if (LaunchViaBattleNet(L"WoW", L"正式服")) return;
    LaunchGameEx(g_wowPath, L"正式服");
}
static void LaunchClient(ClientKind kind) {
    const ClientMeta *cm = MetaForKind(kind);
    if (!cm) return;
    if (kind == CK_RETAIL) { LaunchGame(); return; }
    if (IsClassicFamily(kind)) {
        // 经典系共用 WoWC 启动名，它只切家族不启动具体版本，必须走战网界面
        MessageBoxW(g_hwnd, L"请从战网启动。\n\n具体版本在战网启动器里选择后，点「进入游戏」。", L"CN-WoW Patcher", MB_OK | MB_ICONINFORMATION);
        return;
    }
    wchar_t path[1024] = L"";
    if (kind == CK_FOREVER) {
        DetectWowPathForever();
        wcscpy(path, g_wowPathForever);
    } else {
        DetectClientPath(kind, path, 1024);
    }
    // 已实测过战网启动名的客户端（无限服 WoWF）走 --exec，带登录会话；
    // 其余产品名未验证，写错会静默失败，直接拉起 exe 更可靠。
    if (cm->bnLaunch && LaunchViaBattleNet(cm->bnLaunch, cm->label)) return;
    if (!path[0]) {
        wchar_t msg[256];
        swprintf(msg, 256, L"找不到%ls，请先启动一次游戏。", cm->label);
        MessageBoxW(g_hwnd, msg, L"错误", MB_ICONWARNING);
        return;
    }
    LaunchGameEx(path, cm->label);
}
static void ShowLaunchMenu(HWND h) {
    POINT pt;
    GetCursorPos(&pt);
    HMENU m = CreatePopupMenu();
    int count = (int)(sizeof(g_metaClients) / sizeof(g_metaClients[0]));
    for (int i = 0; i < count; i++) {
        const ClientMeta *cm = &g_metaClients[i];
        // 已适配的始终显示；其余只在 ini 里填好 4 个 RVA 后出现
        UINT f = MF_STRING;
        if ((ClientKind)g_launchTarget == cm->kind) f |= MF_CHECKED;
        AppendMenuW(m, f, IDM_LAUNCH_BASE + i, cm->label);
    }
    SetForegroundWindow(g_hwnd);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, NULL);
    DestroyMenu(m);
    if (cmd >= IDM_LAUNCH_BASE && cmd < IDM_LAUNCH_BASE + count) {
        ClientKind k = g_metaClients[cmd - IDM_LAUNCH_BASE].kind;
        g_launchTarget = k;
        ShowWindow(g_chkChaos, k == CK_RETAIL ? SW_SHOW : SW_HIDE);
        InvalidateRect(g_btnStart, NULL, TRUE);
    }
}

static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = hwnd;
        g_brBG.reset(CreateSolidBrush(COL_BG));
        g_brPanel.reset(CreateSolidBrush(COL_PANEL));
        g_fontUI.reset(CreateFontW(-21, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"));
        g_fontTitle.reset(CreateFontW(-24, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"));
        g_fontSmall.reset(CreateFontW(-18, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"));
        g_fontMono.reset(CreateFontW(-20, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"));

        RECT cr;
        GetClientRect(hwnd, &cr);
        int W = cr.right;


        CreateWindowExW(0, L"STATIC", L"通过战网或点击下面按钮启动游戏",
            WS_CHILD | WS_VISIBLE | SS_CENTER, 0, 21, W, 30, hwnd, (HMENU)IDC_TOP_LBL, NULL, NULL);
        HWND topLbl = GetDlgItem(hwnd, IDC_TOP_LBL);
        SendMessageW(topLbl, WM_SETFONT, (WPARAM)g_fontSmall.get(), TRUE);


        g_dotBnet = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
            30, 75, 18, 18, hwnd, (HMENU)IDC_BNET_DOT, NULL, NULL);
        g_lblBnet = CreateWindowExW(0, L"STATIC", L"战网：检测中…", WS_CHILD | WS_VISIBLE,
            60, 69, 300, 30, hwnd, (HMENU)IDC_BNET_LBL, NULL, NULL);
        SendMessageW(g_lblBnet, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);


        int bx = (W - 600) / 2;
        if (bx < 10) bx = 10;
        g_btnStart = CreateWindowExW(0, L"BUTTON", L"▶  进入游戏",
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, bx, 114, 600, 69, hwnd, (HMENU)IDC_START_BTN, NULL, NULL);
        SendMessageW(g_btnStart, WM_SETFONT, (WPARAM)g_fontTitle.get(), TRUE);
        SetClassLongPtrW(g_btnStart, GCLP_HCURSOR, (LONG_PTR)LoadCursorW(NULL, IDC_HAND));


        g_dotStatus = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
            30, 207, 18, 18, hwnd, (HMENU)IDC_STATUS_DOT, NULL, NULL);
        g_lblStatus = CreateWindowExW(0, L"STATIC", L"等待游戏启动…", WS_CHILD | WS_VISIBLE,
            60, 201, 600, 30, hwnd, (HMENU)IDC_STATUS_LBL, NULL, NULL);
        SendMessageW(g_lblStatus, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);


        {
            HDC hdc = GetDC(g_btnStart);
            HFONT old = (HFONT)SelectObject(hdc, g_fontUI.get());
            SIZE sz;
            wchar_t chkText[] = L"混乱模式";
            GetTextExtentPoint32W(hdc, chkText, 4, &sz);
            SelectObject(hdc, old);
            ReleaseDC(g_btnStart, hdc);
            int cw = sz.cx + 30;
            g_chkChaos = CreateWindowExW(0, L"BUTTON", L"混乱模式",
                WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, bx + 600 - cw, 292, cw, 33, hwnd, (HMENU)IDC_CHAOS, NULL, NULL);
        }

        SendMessageW(g_chkChaos, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);
        Subclass(g_chkChaos);
        Subclass(g_btnStart);


        g_lblHint = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
            30, 296, W - 184 - 40, 26, hwnd, (HMENU)IDC_HINT_LBL, NULL, NULL);
        SendMessageW(g_lblHint, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);

        g_autoExit = LoadAutoExit();
        const HWND autoExit = CreateWindowExW(0, L"BUTTON", L"处理完成后自动退出",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            30, 340, 320, 36, hwnd, (HMENU)IDC_AUTO_EXIT, nullptr, nullptr);
        SendMessageW(autoExit, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);
        SendMessageW(autoExit, BM_SETCHECK, g_autoExit ? BST_CHECKED : BST_UNCHECKED, 0);

        const HWND exitButton = CreateWindowExW(0, L"BUTTON", L"彻底退出",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            bx + 600 - 120, 340, 120, 36, hwnd, (HMENU)IDC_EXIT_BTN, nullptr, nullptr);
        SendMessageW(exitButton, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);

        memset(&g_nid, 0, sizeof(g_nid));
        g_nid.cbSize = sizeof(g_nid);
        g_nid.hWnd = hwnd;
        g_nid.uID = 1;
        g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        g_nid.uCallbackMessage = WM_TRAYICON;
        g_nid.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
        wcscpy(g_nid.szTip, L"CN-WoW Patcher   " APP_VER L"   Author: " APP_AUTH);

        {
            HICON hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hIcon);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hIcon);
        }
        RecordMode();
        StartWorker(PollThread);
        StartWorker(UncensorWatchThread);
        SetTimer(hwnd, 1, 1000, NULL);
        return 0;
    }
    case WM_ERASEBKGND:
        if (g_brBG) {
            RECT r; GetClientRect(hwnd, &r);
            FillRect((HDC)wp, &r, g_brBG.get());
            return 1;
        }
        break;
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT*)lp;
        if (di->CtlType == ODT_BUTTON && di->CtlID == IDC_EXIT_BTN) {
            auto r = di->rcItem;
            const GdiObject<HBRUSH> brush(CreateSolidBrush(di->itemState & ODS_SELECTED ? COL_GRAY : COL_PANEL));
            FillRect(di->hDC, &r, brush.get());
            SetBkMode(di->hDC, TRANSPARENT);
            SetTextColor(di->hDC, COL_TEXT);
            wchar_t text[16]{};
            GetWindowTextW(di->hwndItem, text, static_cast<int>(std::size(text)));
            DrawTextW(di->hDC, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            if (di->itemState & ODS_FOCUS) {
                InflateRect(&r, -3, -3);
                DrawFocusRect(di->hDC, &r);
            }
            return TRUE;
        }
        if (di->CtlType == ODT_BUTTON && di->CtlID == IDC_START_BTN) {
            HDC hdc = di->hDC;
            RECT r = di->rcItem;
            // 经典系：按钮画成禁用样式（Windows 层面仍启用，右键菜单才能用）
            BOOL disabled = IsClassicFamily(g_launchTarget) || (di->itemState & ODS_DISABLED) != 0;
            BOOL down = !disabled && (di->itemState & ODS_SELECTED) != 0;
            HBRUSH br = CreateSolidBrush(disabled ? COL_PANEL : (down ? COL_ACCENT_H : (g_btnHover ? COL_ACCENT_HV : COL_ACCENT)));
            FillRect(hdc, &r, br);
            DeleteObject(br);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, disabled ? COL_MUTED : RGB(255,255,255));
            const ClientMeta *lcm = MetaForKind(g_launchTarget);
            wchar_t btnText[96];
            swprintf(btnText, 96, L"▶  进入游戏（%ls）", lcm ? lcm->label : L"正式服");
            DrawTextW(hdc, btnText, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return TRUE;
        }
        if (di->CtlType == ODT_STATIC && (di->CtlID == IDC_BNET_DOT || di->CtlID == IDC_STATUS_DOT)) {
            HDC hdc = di->hDC;
            RECT r = di->rcItem;
            COLORREF c = (di->CtlID == IDC_BNET_DOT) ? g_bnetColor : g_statusColor;
            HBRUSH bg = CreateSolidBrush(COL_BG);
            FillRect(hdc, &r, bg);
            DeleteObject(bg);
            HBRUSH br = CreateSolidBrush(c);
            HPEN pen = CreatePen(PS_NULL, 0, 0);
            HGDIOBJ ob = SelectObject(hdc, br);
            HGDIOBJ op = SelectObject(hdc, pen);
            Ellipse(hdc, r.left, r.top, r.right, r.bottom);
            SelectObject(hdc, ob);
            SelectObject(hdc, op);
            DeleteObject(br);
            DeleteObject(pen);
            return TRUE;
        }
        break;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        return (LRESULT)OnCtlColor(hwnd, (HDC)wp, (HWND)lp, msg);
    case WM_TIMER:
        if (g_autoExit && AutoExitReady()) {
            PinLog("auto exit: patch work completed");
            DestroyWindow(hwnd);
            return 0;
        }
        UpdateUI();
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_EXIT_BTN && HIWORD(wp) == BN_CLICKED) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wp) == IDC_AUTO_EXIT && HIWORD(wp) == BN_CLICKED) {
            g_autoExit = IsDlgButtonChecked(hwnd, IDC_AUTO_EXIT) == BST_CHECKED;
            if (!SaveAutoExit(g_autoExit)) LogMsg(L"无法保存自动退出设置");
            return 0;
        }
        if (LOWORD(wp) == IDC_START_BTN) {
            LaunchClient(g_launchTarget);
            return 0;
        }
        if (LOWORD(wp) == IDC_CHAOS) {
            g_chaosOn = (SendMessageW(g_chkChaos, BM_GETCHECK, 0, 0) == BST_CHECKED);
            UpdateChaosLabel();
            RecordMode();
            return 0;
        }
        if (LOWORD(wp) >= IDM_CHAOS_RANDOM && LOWORD(wp) <= IDM_CHAOS_RANDOM + 12) {
            ApplyChaosSelection(LOWORD(wp));
            return 0;
        }
        return 0;
    case WM_KEYDOWN: {

        const wchar_t *k = NULL;
        switch (wp) {
            case VK_UP: k = L"up"; break;
            case VK_DOWN: k = L"down"; break;
            case VK_LEFT: k = L"left"; break;
            case VK_RIGHT: k = L"right"; break;
        }
        if (k) HandleKey(k);
        return 0;
    }
    case WM_CHAR: {
        wchar_t c = (wchar_t)wp;
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')) {
            wchar_t buf[2] = { towlower(c), 0 };
            HandleKey(buf);
        }
        return 0;
    }
    case WM_ACTIVATE:

        if (LOWORD(wp) != WA_INACTIVE) SetFocus(hwnd);
        return 0;
    case WM_LBUTTONDOWN:

        SetFocus(hwnd);
        break;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 700; mmi->ptMinTrackSize.y = 420;
        return 0;
    }
    case WM_TRAYICON:
        if (LOWORD(lp) == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, 1, L"显示窗口");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, 2, L"彻底退出");
            POINT pt; GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
            DestroyMenu(menu);
            if (r == 1) { ShowWindow(hwnd, SW_SHOW); SetForegroundWindow(hwnd); TrayHide(); }
            else if (r == 2) { DestroyWindow(hwnd); }
        } else if (LOWORD(lp) == WM_LBUTTONDBLCLK) {
            ShowWindow(hwnd, SW_SHOW); SetForegroundWindow(hwnd); TrayHide();
        }
        return 0;
    case WM_CLOSE:

        ShowWindow(hwnd, SW_HIDE);
        TrayShow();
        return 0;
    case WM_DESTROY:
        g_thrRunning = FALSE;
        TrayHide();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK LogWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        if (g_brPanel) {
            RECT r; GetClientRect(hwnd, &r);
            FillRect((HDC)wp, &r, g_brPanel.get());
            return 1;
        }
        break;
    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;
        SetBkColor(hdc, COL_PANEL);
        SetTextColor(hdc, COL_TEXT);
        return (LRESULT)g_brPanel.get();
    }
    case WM_APP_LOG:
        RefreshLog();
        return 0;
    case WM_SIZE:
        if (g_logEdit) {
            RECT cr; GetClientRect(hwnd, &cr);
            MoveWindow(g_logEdit, 0, 0, cr.right, cr.bottom, TRUE);
        }
        return 0;
    case WM_CLOSE:
        g_logOpen = FALSE;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        g_hwndLog = NULL;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {

    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        BOOL (WINAPI *sda)(void*) = (BOOL(WINAPI*)(void*))(void*)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
        if (sda) sda((void*)-4);
    }
    srand((unsigned)time(NULL) ^ GetCurrentProcessId());
    LoadOffsets();

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"CNWoWPatcherMain";
    RegisterClassW(&wc);

    WNDCLASSW wc2 = {0};
    wc2.lpfnWndProc = LogWndProc;
    wc2.hInstance = hInst;
    wc2.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc2.lpszClassName = L"CNWoWPatcherLog";
    RegisterClassW(&wc2);

    HWND hwnd = CreateWindowExW(0, L"CNWoWPatcherMain", L"CN-WoW Patcher   " APP_VER L"   Author: " APP_AUTH,
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 720, 440, NULL, NULL, hInst, NULL);
    if (!hwnd) return 0;
    SetDarkTitle(hwnd);

    {
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        RECT wr{}, client{};
        GetWindowRect(hwnd, &wr);
        GetClientRect(hwnd, &client);
        const int w = wr.right - wr.left;
        // The footer is laid out in client pixels. Reserve its space after measuring the native frame.
        const int h = wr.bottom - wr.top + std::max<LONG>(0, 400 - client.bottom);
        SetWindowPos(hwnd, nullptr, (sw - w) / 2, (sh - h) / 2, w, h, SWP_NOZORDER);
    }
    ShowWindow(hwnd, SW_SHOW);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB && IsDialogMessageW(hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    StopWorkers();
    return (int)msg.wParam;
}
