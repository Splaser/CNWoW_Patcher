
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <winreg.h>
#include <shellapi.h>
#include <io.h>
#include <share.h>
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
#include "locale_layout.hpp"
#include "offset_scan.hpp"
#include "pin_log.hpp"
#include "pin_timing.hpp"
#include "service_values.hpp"
#include "win_resources.hpp"
#include "wtf_config.hpp"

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
#define APP_VER  L"v1.29.0"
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

#define WM_TRAYICON  (WM_APP + 1)
#define WM_APP_LOG   (WM_APP + 3)
#define WM_SHOW_EXISTING (WM_APP + 4)

static HWND g_hwnd;
static std::atomic<HWND> g_hwndLog{};
static HWND g_btnStart, g_lblStatus, g_dotStatus, g_lblBnet, g_dotBnet, g_chkChaos, g_lblHint;
static bool g_autoExit = false;
static bool g_autoExitCancelled = false;
static std::optional<LocalePrefixes> g_localePrefixes;
static bool g_slideDragging = false, g_slideMoved = false, g_slideWaiting = false;
static int g_slidePos = 0, g_slideDown = 0;
static ULONGLONG g_slideCloseAt = 0;
static constexpr UINT_PTR SLIDE_TIMER = 2;
static constexpr ULONGLONG SLIDE_CLOSE_MS = 20000;
static const wchar_t* g_notice = nullptr;
static ULONGLONG g_noticeUntil = 0;
static GdiObject<HFONT> g_fontUI, g_fontTitle, g_fontSmall, g_fontMono;
static GdiObject<HBRUSH> g_brBG, g_brPanel;
static NOTIFYICONDATAW g_nid;
static std::atomic<BOOL> g_gameRunning{FALSE};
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

#define MAX_PROC 16
// 进程启动窗口结束后只保留新进程监视。
static constexpr ULONGLONG PATCH_ACTIVE_MS = patchWindowMs;
enum class LocaleResult { pending, no_match, ambiguous, unreadable, write_error, readback_unreadable, readback_mismatch, applied, stopped };
struct LocaleTarget {
    DWORD pid;
    ULONGLONG startTime;
    std::optional<int> target;
    ULONGLONG lastScan{};
    std::uintptr_t focusedAddress{};
    bool focusActive{};
    bool parsedDone{};
    LocaleResult lastResult{LocaleResult::pending};
};
static LocaleTarget g_targets[MAX_PROC];
static int g_targetCount = 0;
typedef enum { CK_RETAIL, CK_FOREVER, CK_CLASSIC_ERA, CK_ANNIVERSARY, CK_CLASSIC_TITAN, CK_CLASSIC, CK_NONE } ClientKind;

enum class AntiState { non_cn, unsupported, expired, access_failed, checked };
enum class Readback { unreadable, mismatch, verified };
struct UncensorReport {
    AntiState state{AntiState::unsupported};
    Readback defaultValue{Readback::unreadable};
    Readback cvar{Readback::unreadable};
    DWORD error{};
    bool retryable{};
};

struct PinRecord {
    DWORD pid;
    ULONGLONG start;
    bool imageReady{};
    bool running{};
    bool applied{};
    ULONGLONG lastAttempt{};
    ClientKind kind{CK_NONE};
    UncensorReport report;
};
static PinRecord g_pinPids[MAX_PROC];
static int g_pinN = 0;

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
    const wchar_t *label;
} ClientMeta;
static const ClientMeta g_metaClients[] = {
    { CK_RETAIL,        L"正式服" },
    { CK_FOREVER,       L"无限服" },
    { CK_CLASSIC_TITAN, L"时光服" },
    { CK_CLASSIC,       L"熊猫人怀旧" },
    { CK_ANNIVERSARY,   L"周年服" },
    { CK_CLASSIC_ERA,   L"经典旧世" },
};
static const ClientMeta *MetaForKind(ClientKind k) {
    for (int i = 0; i < (int)(sizeof(g_metaClients) / sizeof(g_metaClients[0])); i++)
        if (g_metaClients[i].kind == k) return &g_metaClients[i];
    return NULL;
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

static void TrimPinLog(const wchar_t* path) {
    // Leave the log alone if another instance currently has it open for writing.
    const File file(_wfsopen(path, L"r+b", _SH_DENYWR));
    if (!file || _fseeki64(file.get(), 0, SEEK_END) != 0) return;
    const auto length = _ftelli64(file.get());
    if (length <= 0) return;
    // Leave room for this launch's session marker.
    const auto bytes = static_cast<std::size_t>(std::min<long long>(length, pinLogMaxBytes - 128));
    const auto start = length - bytes;
    try {
        std::string tail(bytes, '\0');
        if (_fseeki64(file.get(), start, SEEK_SET) != 0 ||
            fread(tail.data(), 1, bytes, file.get()) != bytes)
            return;
        const auto keep = PinLogKeepOffset(tail, start > 0);
        if ((!start && !keep) || _fseeki64(file.get(), 0, SEEK_SET) != 0) return;
        const auto retained = tail.size() - keep;
        if (fwrite(tail.data() + keep, 1, retained, file.get()) == retained && fflush(file.get()) == 0)
            _chsize_s(_fileno(file.get()), retained);
    } catch (const std::bad_alloc&) {
        // Logging remains available if the history cannot be loaded.
    }
}

static bool GetLogDirectory(wchar_t (&path)[MAX_PATH]) {
    constexpr wchar_t directory[] = L"CN-WoW Patcher";
    const auto length = GetTempPathW(MAX_PATH, path);
    if (!length || length + std::size(directory) > MAX_PATH) return false;
    wcscpy(path + length, directory);
    return CreateDirectoryW(path, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static void PinLog(const char *fmt, ...) {
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    static File file([] {
        wchar_t path[MAX_PATH]{};
        constexpr wchar_t filename[] = L"\\cnwow_pin.log";
        if (!GetLogDirectory(path)) return static_cast<FILE*>(nullptr);
        const auto len = wcslen(path);
        if (len + std::size(filename) > MAX_PATH) return static_cast<FILE*>(nullptr);
        wcscpy(path + len, filename);
        TrimPinLog(path);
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
    wchar_t prefixes[128]{};
    const auto length = GetPrivateProfileStringW(L"retail", L"expan_pairs", L"", prefixes, std::size(prefixes), path);
    if (length < std::size(prefixes) - 1) g_localePrefixes = ParseLocalePrefixes(prefixes);
    if (g_localePrefixes)
        PinLog("expan_pairs t2=%02X%02X desc=%02X%02X",
               (*g_localePrefixes)[0][0], (*g_localePrefixes)[0][1],
               (*g_localePrefixes)[1][0], (*g_localePrefixes)[1][1]);
    else
        PinLog("expan_pairs missing/invalid; using byte scan");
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
    if (cap <= 0) return FALSE;
    *out = 0;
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
    std::array<char, 65536> config;
    const auto size = fread(config.data(), 1, config.size(), file.get());
    if (ferror(file.get()) || (size == config.size() && fgetc(file.get()) != EOF)) return FALSE;
    const auto value = FindWtfValue(std::string_view(config.data(), size), key);
    if (!value || value->size() >= static_cast<std::size_t>(cap)) return FALSE;
    *std::ranges::transform(*value, out, [](unsigned char ch) { return static_cast<wchar_t>(ch); }).out = 0;
    return TRUE;
}
static BOOL ReadWtfPortal(const wchar_t *exePath, wchar_t *out, int cap) {
    return ReadWtfValue(exePath, "portal", out, cap);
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

static bool UserPointer(std::uintptr_t address) {
    return address >= 0x10000 && address < 0x0001000000000000ULL && address % alignof(std::uintptr_t) == 0;
}

static std::size_t ReadObjectPrefix(HANDLE process, std::uintptr_t object, void* buffer, std::size_t length) {
    if (ReadMemory(process, object, buffer, length)) return length;
    MEMORY_BASIC_INFORMATION page{};
    if (VirtualQueryEx(process, reinterpret_cast<const void*>(object), &page, sizeof(page)) != sizeof(page) ||
        page.State != MEM_COMMIT)
        return 0;
    const auto end = reinterpret_cast<std::uintptr_t>(page.BaseAddress) + page.RegionSize;
    if (end <= object || end - object >= length) return 0;
    length = end - object;
    return ReadMemory(process, object, buffer, length) ? length : 0;
}

static bool ServiceHasName(HANDLE process, std::uintptr_t object) {
    constexpr char name[] = "overrideArchive";
    std::array<char, sizeof(name)> actual{};
    const auto matches = [&](std::uintptr_t address) {
        return ReadMemory(process, address, actual.data(), actual.size()) &&
               std::memcmp(actual.data(), name, sizeof(name)) == 0;
    };
    if (matches(object + 0x88)) return true;

    std::array<char, 0x400> prefix;
    auto length = ReadObjectPrefix(process, object, prefix.data(), prefix.size());
    const auto identifier = [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
    };
    for (std::size_t i = 0; i + sizeof(name) <= length; ++i)
        if (prefix[i] == name[0] && (!i || !identifier(prefix[i - 1])) &&
            std::memcmp(prefix.data() + i, name, sizeof(name)) == 0)
            return true;
    length = std::min<std::size_t>(length, 0x200);
    for (std::size_t i = 0; i + sizeof(std::uintptr_t) <= length; i += sizeof(std::uintptr_t)) {
        std::uintptr_t pointer{};
        std::memcpy(&pointer, prefix.data() + i, sizeof(pointer));
        if (UserPointer(pointer) && matches(pointer)) return true;
    }
    return false;
}

static std::uintptr_t ServiceObject(HANDLE process, std::uintptr_t base, std::uint32_t rva,
                                    std::uintptr_t* candidate = nullptr) {
    std::uintptr_t object{};
    if (!rva || !ReadMemory(process, base + rva, &object, sizeof(object))) return 0;
    if (candidate) *candidate = object;
    return UserPointer(object) && ServiceHasName(process, object) ? object : 0;
}

struct ServiceState {
    std::uintptr_t object{};
    std::uintptr_t candidate{};
    std::uintptr_t zeroString{};
    std::uint32_t valueOffset{};
    bool tupleReady{};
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
                                      const ResolvedOffsets& resolved, bool fullViews, ServiceState& state) {
    const auto& offsets = resolved.offsets;
    std::uintptr_t primaryCandidate{}, fallbackCandidate{};
    const auto derived = ServiceObject(process, base, offsets.svc_rva, &primaryCandidate);
    const auto fallback = ServiceObject(process, base, resolved.fallback_svc_rva, &fallbackCandidate);
    if (derived && fallback && derived != fallback) return ServiceResult::ambiguous;
    const auto object = derived ? derived : fallback;
    state.candidate = object ? object : primaryCandidate ? primaryCandidate : fallbackCandidate;
    state.tupleReady = false;
    if (state.object != object) {
        state.object = object;
        state.valueOffset = 0;
    }
    std::array<std::uint32_t, 0x168 / sizeof(std::uint32_t)> snapshot{};
    if (!object) return ServiceResult::pending;
    const auto available = ReadObjectPrefix(process, object, snapshot.data(),
        fullViews ? sizeof(snapshot) : serviceValueEnd + sizeof(serviceOne));
    if (!available || (fullViews && available != sizeof(snapshot))) return ServiceResult::pending;
    const auto fields = std::span(snapshot).first(available / sizeof(snapshot[0]));
    const auto offset = FindServiceValueOffset(fields, state.valueOffset ? state.valueOffset : offsets.svc_value_off);
    if (!offset)
        return offset.error() == ServiceValueError::ambiguous ? ServiceResult::ambiguous : ServiceResult::pending;
    state.valueOffset = *offset;
    state.tupleReady = true;

    const auto objectRva = derived ? offsets.svc_rva : resolved.fallback_svc_rva;
    const auto defaultAddress = object + *offset;
    using ServiceTuple = std::array<std::uint32_t, serviceOne.size()>;
    const auto readDefault = [&](ServiceTuple& tuple) {
        state.tupleReady = ServiceObject(process, base, objectRva) == object &&
            WritableAddress(process, defaultAddress, sizeof(tuple)) &&
            ReadMemory(process, defaultAddress, tuple.data(), sizeof(tuple)) && IsStableServiceBoolean(tuple);
        return state.tupleReady;
    };
    const auto syncDefault = [&] {
        ServiceTuple tuple{};
        if (!readDefault(tuple)) return ServiceResult::pending;
        if (!std::ranges::equal(tuple, serviceZero) &&
            !WriteMemory(process, defaultAddress, serviceZero.data(), sizeof(serviceZero)))
            return ServiceResult::pending;
        return ServiceResult::applied;
    };

    // Classic clients can have pointers in the extra Retail/Forever views.
    if (!fullViews) return syncDefault();

    const auto currentView = std::span(snapshot).subspan(0x10 / sizeof(std::uint32_t)).first<serviceOne.size()>();
    if (!IsServiceBoolean(currentView) || !WritableAddress(process, object, sizeof(snapshot)))
        return ServiceResult::pending;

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

    ServiceTuple tuple{};
    if (!readDefault(tuple)) return ServiceResult::pending;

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
    if (!std::ranges::equal(currentView, serviceZero) &&
        !WriteMemory(process, object + 0x10, serviceZero.data(), sizeof(serviceZero)))
        return ServiceResult::pending;
    return syncDefault();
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

static bool PatchUncensor(const PinJob& job, UncensorReport& report) {
    const auto pid = job.pid;
    const auto accessFailure = [&](const char* stage, DWORD error) {
        report.state = AntiState::access_failed;
        report.error = error;
        report.retryable = true;
        PinLog("pin access failed pid=%lu stage=%s error=%lu", pid, stage, error);
        return false;
    };
    const WinHandle reader(OpenProcess(readAccess, FALSE, pid));
    if (!reader) return accessFailure("open-read", GetLastError());
    const auto created = StartTime(reader.get());
    if (!created) return accessFailure("creation-time", GetLastError());
    if (created != job.start) return false;

    wchar_t path[1024]{};
    DWORD pathSize = std::size(path);
    if (!QueryFullProcessImageNameW(reader.get(), 0, path, &pathSize))
        return accessFailure("image-path", GetLastError());
    const auto kind = KindFromPath(path);
    {
        const std::lock_guard lock(g_pinCS);
        for (auto& pin : std::span(g_pinPids).first(g_pinN))
            if (pin.pid == pid && pin.start == created) pin.kind = kind;
    }
    const auto* fallback = OffForKind(kind);
    if (!fallback) return false;
    const auto initialAge = AgeMs(created);
    if (initialAge >= PATCH_ACTIVE_MS) {
        report.state = AntiState::expired;
        return false;
    }
    const auto end = GetTickCount64() + (PATCH_ACTIVE_MS - initialAge);
    const auto fullEnd = end - (PATCH_ACTIVE_MS - fullWriteWindowMs);

    wchar_t portal[32]{};
    const bool knownPortal = ReadWtfPortal(path, portal, std::size(portal));
    const bool cn = knownPortal && _wcsicmp(portal, L"CN") == 0;
    wchar_t locale[32]{};
    const bool needsLocale = kind == CK_RETAIL &&
        ReadWtfValue(path, "textLocale", locale, std::size(locale)) && !_wcsicmp(locale, L"zhCN");
    if (!cn) {
        if (knownPortal) report.state = AntiState::non_cn;
        if (!knownPortal) LogMsg(L"pid %lu: 无法确认国服 portal，跳过反和谐", pid);
        if (!needsLocale) return false;
    }

    std::array<std::uint8_t, 0x12000> fileHeaders;
    std::size_t headerSize = 0;
    if (const File exe(_wfopen(path, L"rb")); exe)
        headerSize = fread(fileHeaders.data(), 1, fileHeaders.size(), exe.get());
    if (!headerSize) {
        report.retryable = true;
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
    const auto scanEnd = std::min(GetTickCount64() + 2500, end);
    const MemoryReader read = [&](auto address, auto bytes) {
        return g_thrRunning && GetTickCount64() < end &&
               ReadMemory(reader.get(), address, bytes.data(), bytes.size());
    };
    try {
        do {
            if (!g_thrRunning || GetTickCount64() >= end) return false;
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
        if (scanned.error() == ScanError::unreadable) {
            report.retryable = true;
        }
        if (!base) return accessFailure("module-base", ERROR_NOT_READY);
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
    if (GetTickCount64() >= end) {
        report.state = AntiState::expired;
        return false;
    }

    const WinHandle writer(OpenProcess(writeAccess, FALSE, pid));
    if (!writer) return accessFailure("open-write", GetLastError());
    const auto address = base + offsets.uncensor_rva;
    BYTE current = 0;
    if (StartTime(writer.get()) != created || !WritableAddress(writer.get(), address, 1) ||
        !ReadMemory(reader.get(), address, &current, sizeof(current)) || current > 1) {
        LogMsg(L"pid %lu: 默认值地址无法安全写入", pid);
        return false;
    }

    // Keep service-object reads and writes off the startup byte writer.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    std::atomic_bool ambiguousService{false};
    bool serviceSynchronized = false;
    const bool fullViews = kind == CK_RETAIL || kind == CK_FOREVER;
    ServiceState state;
    std::jthread service;
    auto normalize = [&](std::stop_token stop, ULONGLONG firstWrite) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        bool firstCheck = true;
        while (!stop.stop_requested() && g_thrRunning && GetTickCount64() < end) {
            const auto result = NormalizeService(writer.get(), base, *scanned, fullViews, state);
            const auto checkedAt = AgeMs(created);
            if (result == ServiceResult::ambiguous) ambiguousService = true;
            if (firstCheck) {
                firstCheck = false;
                if (!ambiguousService) SetImageReady(pid, created, true);
                PinLog("pin pid=%lu sig=0x%lX default=0x%lX service=0x%lX scan_age_ms=%llu first_write_ms=%llu initial=%u svcptr=0x%llX name=%d tuple=%d",
                       pid, static_cast<unsigned long>(offsets.sig_rva), static_cast<unsigned long>(offsets.uncensor_rva),
                       static_cast<unsigned long>(offsets.svc_rva), elapsed, firstWrite, static_cast<unsigned>(current),
                       static_cast<unsigned long long>(state.candidate), state.object != 0, state.tupleReady);
                if (offsets.region_rva) {
                    DWORD region{};
                    if (ReadMemory(reader.get(), base + offsets.region_rva, &region, sizeof(region)))
                        PinLog("region probe=%lu pid=%lu", region, pid);
                }
            }
            if (ambiguousService) return;
            if (result == ServiceResult::applied && !serviceSynchronized) {
                serviceSynchronized = true;
                PinLog("service synchronized pid=%lu age_ms=%llu zero=%s voff=0x%lX", pid, checkedAt,
                       !fullViews ? "default-only" :
                       !state.zeroString ? "already-zero" : state.allocatedString ? "allocated" : "shared",
                       static_cast<unsigned long>(state.valueOffset));
                LogMsg(L"pid %lu: 反和谐服务对象已同步", pid);
            }
            const auto now = GetTickCount64();
            if (now >= end) break;
            const auto interval = now < fullEnd ? 10u : slowWriteIntervalMs;
            if (WaitForSingleObject(writer.get(), static_cast<DWORD>(std::min(end - now, interval))) != WAIT_TIMEOUT)
                return;
        }
        if (!serviceSynchronized && !stop.stop_requested() && g_thrRunning) {
                PinLog("service not synchronized pid=%lu age_ms=%llu svcptr=0x%llX name=%d tuple=%d",
                   pid, AgeMs(created), static_cast<unsigned long long>(state.candidate),
                   state.object != 0, state.tupleReady);
            LogMsg(L"pid %lu: 窗口内未能同步反和谐服务对象", pid);
        }
    };

    unsigned writes = 0;
    DWORD writerError = ERROR_SUCCESS;
    bool writerFailed = false;
    const BYTE zero = 0;
    for (int failures = 0; g_thrRunning && !ambiguousService && GetTickCount64() < end;) {
        if (!WriteMemory(writer.get(), address, &zero, sizeof(zero))) {
            if (++failures > 64) {
                writerError = GetLastError();
                writerFailed = true;
                break;
            }
            continue;
        }
        failures = 0;
        if (++writes == 1) {
            const auto firstWrite = AgeMs(created);
            try {
                service = std::jthread(normalize, firstWrite);
            } catch (const std::exception&) {
                SetImageReady(pid, created, true);
                        LogMsg(L"pid %lu: 无法启动服务对象线程", pid);
            }
        }
        if ((writes & 0xFFF) == 0 && WaitForSingleObject(writer.get(), 0) == WAIT_OBJECT_0) break;
        const auto now = GetTickCount64();
        if (now >= fullEnd && now < end &&
            WaitForSingleObject(writer.get(), static_cast<DWORD>(std::min(end - now, slowWriteIntervalMs))) != WAIT_TIMEOUT)
            break;
    }
    const bool finishedWindow = GetTickCount64() >= end;
    if (service.joinable()) {
        if (!finishedWindow) service.request_stop();
        service.join();
    }
    if (ambiguousService) {
        SetImageReady(pid, created, false);
        PinLog("service ambiguous pid=%lu", pid);
        LogMsg(L"pid %lu: 服务对象、字段或字符串有歧义，已停止反和谐", pid);
    } else if (!writes) {
        LogMsg(L"pid %lu: 写入 overrideArchive 默认值失败", pid);
    }
    if (!g_thrRunning) return false;
    if (writerFailed && !finishedWindow && WaitForSingleObject(writer.get(), 0) == WAIT_TIMEOUT)
        return accessFailure("write-default", writerError);

    BYTE defaultValue{};
    if (ReadMemory(reader.get(), address, &defaultValue, sizeof(defaultValue)))
        report.defaultValue = defaultValue == 0 ? Readback::verified : Readback::mismatch;
    std::array<std::uint32_t, serviceZero.size()> cvar{};
    if (!ambiguousService && state.object && state.valueOffset &&
        (ServiceObject(reader.get(), base, offsets.svc_rva) == state.object ||
         ServiceObject(reader.get(), base, scanned->fallback_svc_rva) == state.object) &&
        ReadMemory(reader.get(), state.object + state.valueOffset, cvar.data(), sizeof(cvar)))
        report.cvar = cvar == serviceZero ? Readback::verified : Readback::mismatch;
    report.state = AntiState::checked;
    PinLog("verify pid=%lu default=%d cvar=%d val=%u/%u/%u", pid,
           static_cast<int>(report.defaultValue), static_cast<int>(report.cvar), cvar[0], cvar[1], cvar[2]);
    return finishedWindow && writes && !writerFailed && !ambiguousService &&
           report.defaultValue == Readback::verified && report.cvar == Readback::verified;
}

static DWORD WINAPI UncensorPinThread(LPVOID param) {
    const std::unique_ptr<PinJob> job(static_cast<PinJob*>(param));
    UncensorReport report;
    const bool applied = PatchUncensor(*job, report);
    const std::lock_guard lock(g_pinCS);
    for (int i = 0; i < g_pinN; ++i) {
        auto& pin = g_pinPids[i];
        if (pin.pid == job->pid && pin.start == job->start) {
            pin.running = false;
            pin.applied = applied;
            pin.report = report;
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
        const WinHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, g_pinPids[i].pid));
        if (!h) {
            // ERROR_INVALID_PARAMETER = pid 已不存在；其他失败（权限/瞬态）保守保留
            if (GetLastError() == ERROR_INVALID_PARAMETER) keep = FALSE;
        } else {
            const auto start = StartTime(h.get());
            if ((start && start != g_pinPids[i].start) || WaitForSingleObject(h.get(), 0) == WAIT_OBJECT_0)
                keep = FALSE;
        }
        if (keep) g_pinPids[w++] = g_pinPids[i];
    }
    g_pinN = w;
}

static BOOL PinOnce(DWORD pid, ULONGLONG start) {
    if (!start) return FALSE;
    const auto age = AgeMs(start);
    const auto now = GetTickCount64();
    const std::lock_guard lock(g_pinCS);
    const auto records = std::span(g_pinPids).first(g_pinN);
    auto found = std::ranges::find_if(records, [&](const auto& record) {
        return record.pid == pid && record.start == start;
    });
    PinRecord* pin = found == records.end() ? nullptr : &*found;
    if (pin) {
        if (!ShouldRetryPin(pin->running, pin->report.retryable, now - pin->lastAttempt, age))
            return FALSE;
    } else {
        const auto reused = std::ranges::find(records, pid, &PinRecord::pid);
        if (reused != records.end()) {
            pin = &*reused;
        } else {
            if (g_pinN >= MAX_PROC) return FALSE;
            pin = &g_pinPids[g_pinN++];
        }
        *pin = PinRecord{pid, start};
        if (age >= PATCH_ACTIVE_MS) {
            wchar_t path[1024]{};
            if (GetProcessPath(pid, path, std::size(path))) pin->kind = KindFromPath(path);
            pin->report.state = AntiState::expired;
            return FALSE;
        }
    }
    pin->lastAttempt = now;
    auto job = std::unique_ptr<PinJob>(new (std::nothrow) PinJob{pid, start});
    if (!job || !StartWorker(UncensorPinThread, job.get())) {
        pin->report.retryable = true;
        return FALSE;
    }
    job.release();
    pin->running = true;
    pin->imageReady = false;
    return TRUE;
}

static DWORD WINAPI UncensorWatchThread(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (g_thrRunning) {
        PrunePinPids();
        DWORD pids[MAX_PROC];
        ULONGLONG starts[MAX_PROC];
        const auto count = FindProcesses(IsWowName, pids, MAX_PROC, starts);
        for (int i = 0; i < count; ++i) PinOnce(pids[i], starts[i]);
        Sleep(100);
    }
    return 0;
}

struct LocaleCandidate {
    std::uintptr_t entry;
    std::uintptr_t evidence;
    std::uintptr_t region;
    std::size_t regionSize;
    LocaleLayout layout;
};

struct LocalePlan {
    std::vector<LocaleCandidate> raw;
    std::vector<LocaleCandidate> parsed;
};

struct LocaleChunk {
    std::uintptr_t region;
    std::size_t regionSize;
    std::size_t begin;
    std::size_t end;
};

static constexpr std::size_t localeChunkSize = 8 * 1024 * 1024;
static constexpr std::size_t localeBufferSize = localeChunkSize + 2 * localeWideRadius;
static constexpr std::uintptr_t localeFocusRadius = 0x1000000;

static auto ReadLocaleDescriptor(HANDLE process, std::span<const BYTE> bytes) {
    return MatchLocaleDescriptor(bytes, [&](auto ptr, auto map) {
        return UserPointer(ptr) && ReadMemory(process, ptr, map.data(), map.size_bytes());
    });
}

static std::expected<LocalePlan, LocaleResult> FindLocalePlan(
    HANDLE process, ULONGLONG deadline, std::span<const std::uintptr_t> centers = {}, std::span<BYTE> focusBuffer = {}) {
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto limit = reinterpret_cast<std::uintptr_t>(system.lpMaximumApplicationAddress) + 1;
    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> windows;
    if (centers.empty()) windows.emplace_back(0, limit);
    for (const auto center : centers) {
        const auto lo = center > localeFocusRadius ? center - localeFocusRadius : 0;
        const auto hi = std::min(center + localeFocusRadius, limit);
        windows.emplace_back(lo, hi);
    }
    std::ranges::sort(windows);

    std::vector<LocaleChunk> privateChunks, mappedChunks;
    std::uintptr_t cursor = 0;
    for (const auto [lo, hi] : windows) {
        for (auto addr = std::max(lo, cursor); addr < hi;) {
            if (!g_thrRunning || GetTickCount64() >= deadline) return std::unexpected(LocaleResult::stopped);
            MEMORY_BASIC_INFORMATION page{};
            if (VirtualQueryEx(process, reinterpret_cast<const void*>(addr), &page, sizeof(page)) != sizeof(page))
                return std::unexpected(LocaleResult::unreadable);
            const auto start = reinterpret_cast<std::uintptr_t>(page.BaseAddress);
            const auto end = start + page.RegionSize;
            if (end <= addr) return std::unexpected(LocaleResult::unreadable);
            if (page.State == MEM_COMMIT && PrivateWritablePage(page.Protect) &&
                (page.Type == MEM_PRIVATE || (page.Type == MEM_MAPPED && (page.Protect & PAGE_WRITECOPY)))) {
                auto& chunks = page.Type == MEM_PRIVATE ? privateChunks : mappedChunks;
                const auto boundary = std::min(end, hi) - start;
                for (auto offset = addr - start; offset < boundary; offset += localeChunkSize)
                    chunks.push_back({start, page.RegionSize, offset, std::min(offset + localeChunkSize, boundary)});
            }
            addr = end;
        }
        cursor = std::max(cursor, hi);
    }

    std::atomic_bool excessiveMatches{false}, readFailed{false}, allocationFailed{false};
    std::mutex matches;
    LocalePlan plan;
    const auto record = [&](std::vector<LocaleCandidate>& candidates, LocaleCandidate candidate) {
        const std::lock_guard lock(matches);
        const auto existing = std::ranges::find(candidates, candidate.entry, &LocaleCandidate::entry);
        if (existing != candidates.end()) {
            if (candidate.layout == LocaleLayout::descriptor) *existing = candidate;
        } else if (candidates.size() < 64) {
            candidates.push_back(candidate);
        } else {
            excessiveMatches = true;
        }
    };
    const auto scanChunks = [&](const std::vector<LocaleChunk>& chunks, const std::optional<LocalePrefixes>& prefixes) {
        std::atomic_size_t next{};
        const auto scan = [&](std::span<BYTE> buffer) {
            try {
                std::vector<BYTE> storage;
                if (buffer.empty()) {
                    storage.resize(localeBufferSize);
                    buffer = storage;
                }
                while (g_thrRunning && GetTickCount64() < deadline && !excessiveMatches && !allocationFailed) {
                    const auto i = next.fetch_add(1);
                    if (i >= chunks.size()) break;
                    const auto [region, length, begin, end] = chunks[i];
                    const auto lo = begin > localeWideRadius ? begin - localeWideRadius : 0;
                    const auto hi = end + std::min(localeWideRadius, length - end);
                    const auto bytes = buffer.first(hi - lo);
                    if (!ReadMemory(process, region + lo, bytes.data(), bytes.size())) {
                        readFailed = true;
                        continue;
                    }
                    VisitLocaleAnchors(bytes.subspan(begin - lo), end - begin, prefixes,
                                       [&](std::size_t index, LocaleAnchor anchor) {
                        if (excessiveMatches) return;
                        const auto at = begin - lo + index;
                        const auto address = region + lo + at;
                        if (anchor == LocaleAnchor::entry) {
                            if (MatchLocaleEntry(bytes, at, LocaleLayout::raw))
                                record(plan.raw, {address, address, region, length, LocaleLayout::raw});
                            if (address % alignof(DWORD) == 0 && MatchLocaleEntry(bytes, at, LocaleLayout::nearby))
                                record(plan.parsed, {address, address, region, length, LocaleLayout::nearby});
                        } else if (at >= 2 && (address - 2) % alignof(std::uintptr_t) == 0) {
                            const auto match = ReadLocaleDescriptor(process, bytes.subspan(at - 2));
                            if (match)
                                record(plan.parsed, {match->first, address - 2, region, length, LocaleLayout::descriptor});
                        }
                    });
                }
            } catch (const std::bad_alloc&) {
                allocationFailed = true;
            }
        };
        if (!focusBuffer.empty()) {
            scan(focusBuffer);
        } else {
            const auto count = std::min<std::size_t>(chunks.size(), 8);
            std::vector<std::jthread> workers;
            workers.reserve(count);
            for (std::size_t i = 0; i < count; ++i) workers.emplace_back(scan, std::span<BYTE>{});
        }
    };

    const auto scan = [&](const std::optional<LocalePrefixes>& prefixes) {
        scanChunks(privateChunks, prefixes);
        if (plan.parsed.empty() || plan.raw.empty()) scanChunks(mappedChunks, prefixes);
    };
    scan(g_localePrefixes);
    if (g_localePrefixes && plan.parsed.empty() && plan.raw.empty() && !excessiveMatches && !allocationFailed &&
        g_thrRunning && GetTickCount64() < deadline)
        scan(std::nullopt);
    if (excessiveMatches) return std::unexpected(LocaleResult::ambiguous);
    if (!g_thrRunning || GetTickCount64() >= deadline) return std::unexpected(LocaleResult::stopped);
    if (allocationFailed || (readFailed && plan.parsed.empty() && plan.raw.empty()))
        return std::unexpected(LocaleResult::unreadable);
    return plan;
}

struct FullScanJob { DWORD pid; ULONGLONG start; DWORD target; };
struct FocusScanJob {
    FullScanJob client;
    std::array<std::uintptr_t, 4> centers;
    std::size_t count;
};

static bool g_fullScanBusy = false;
static int g_focusScans = 0;
static int g_scanTurn = 0;

static void ScheduleLocaleScan();

static std::optional<DWORD> ReadLocaleCandidate(HANDLE process, const LocaleCandidate& candidate) {
    std::array<BYTE, 2 * localeWideRadius> buffer;
    if (candidate.layout == LocaleLayout::descriptor) {
        const auto bytes = std::span(buffer).first(localeDescriptorSize);
        if (!ReadMemory(process, candidate.evidence, bytes.data(), bytes.size())) return std::nullopt;
        const auto match = ReadLocaleDescriptor(process, bytes);
        return match && match->first == candidate.entry ? std::optional<DWORD>(match->second) : std::nullopt;
    }
    const auto offset = candidate.evidence - candidate.region;
    const auto radius = candidate.layout == LocaleLayout::raw ? 24 : localeWideRadius;
    const auto lo = offset > radius ? offset - radius : 0;
    const auto length = (offset - lo) + std::min(radius, candidate.regionSize - offset);
    if (!ReadMemory(process, candidate.region + lo, buffer.data(), length)) return std::nullopt;
    return MatchLocaleEntry(std::span(buffer).first(length), offset - lo, candidate.layout);
}

static LocaleResult ApplyLocalePlan(const FullScanJob& job, const LocalePlan& plan, ULONGLONG deadline) {
    if (plan.raw.empty() && plan.parsed.empty()) return LocaleResult::no_match;
    if (!g_thrRunning || !ImageReady(job.pid, job.start) || GetTickCount64() >= deadline) return LocaleResult::stopped;
    const WinHandle writer(OpenProcess(writeAccess, FALSE, job.pid));
    if (!writer || StartTime(writer.get()) != job.start) return LocaleResult::unreadable;

    const auto apply = [&](const LocaleCandidate& candidate) {
        const auto address = candidate.entry + sizeof(DWORD);
        const auto current = ReadLocaleCandidate(writer.get(), candidate);
        if (!current || !WritableAddress(writer.get(), address, sizeof(DWORD))) return LocaleResult::unreadable;
        if (!g_thrRunning || GetTickCount64() >= deadline || !ImageReady(job.pid, job.start))
            return LocaleResult::stopped;
        if (*current == job.target) return LocaleResult::applied;
        if (!WriteMemory(writer.get(), address, &job.target, sizeof(job.target))) return LocaleResult::write_error;
        DWORD back{};
        const auto read = ReadMemory(writer.get(), address, &back, sizeof(back));
        PinLog("locale write pid=%lu address=0x%llX layout=%d old=%u target=%lu read=%d back=%lu",
               job.pid, static_cast<unsigned long long>(address), static_cast<int>(candidate.layout),
               *current, job.target, read, back);
        if (!read) return LocaleResult::readback_unreadable;
        return back == job.target ? LocaleResult::applied : LocaleResult::readback_mismatch;
    };

    for (const auto& candidate : plan.raw) apply(candidate);
    auto result = LocaleResult::no_match;
    for (const auto& candidate : plan.parsed) {
        const auto current = apply(candidate);
        if (current == LocaleResult::applied) result = current;
        else if (result != LocaleResult::applied &&
                 (current == LocaleResult::write_error || result == LocaleResult::no_match ||
                  (result == LocaleResult::unreadable && current != LocaleResult::stopped)))
            result = current;
    }
    return result;
}

static void RecordLocaleResult(LocaleTarget& target, LocaleResult result) {
    if (result == target.lastResult || target.parsedDone) return;
    switch (result) {
    case LocaleResult::no_match: LogMsg(L"pid %lu: 尚未找到载入界面运行时表", target.pid); break;
    case LocaleResult::ambiguous: LogMsg(L"pid %lu: 载入界面候选过多，已停止处理", target.pid); break;
    case LocaleResult::unreadable: LogMsg(L"pid %lu: 无法读取或复核载入界面候选", target.pid); break;
    case LocaleResult::write_error: LogMsg(L"pid %lu: 载入界面写入失败", target.pid); break;
    case LocaleResult::readback_unreadable: LogMsg(L"pid %lu: 载入界面写入后未读回", target.pid); break;
    case LocaleResult::readback_mismatch: LogMsg(L"pid %lu: 载入界面回读值不符", target.pid); break;
    case LocaleResult::applied: LogMsg(L"pid %lu: 载入界面运行时表已验证", target.pid); break;
    default: break;
    }
    if (result == LocaleResult::no_match || result == LocaleResult::stopped) {
        if (target.lastResult != LocaleResult::pending) return;
    }
    target.lastResult = result;
    target.parsedDone = result == LocaleResult::applied;
}

static DWORD WINAPI FocusScanThread(LPVOID parameter) {
    const std::unique_ptr<FocusScanJob> job(static_cast<FocusScanJob*>(parameter));
    const auto pid = job->client.pid;
    const auto start = job->client.start;
    const WinHandle reader(OpenProcess(readAccess, FALSE, pid));
    const auto age = AgeMs(start);
    if (reader && StartTime(reader.get()) == start && age < PATCH_ACTIVE_MS) {
        const auto windowEnd = GetTickCount64() + (PATCH_ACTIVE_MS - age);
        auto deadline = std::min(windowEnd, GetTickCount64() + 5000);
        bool verified = false;
        try {
            std::vector<BYTE> buffer(localeBufferSize);
            const auto centers = std::span(job->centers).first(job->count);
            while (g_thrRunning && GetTickCount64() < deadline && ImageReady(pid, start)) {
                const auto plan = FindLocalePlan(reader.get(), deadline, centers, buffer);
                const auto result = plan ? ApplyLocalePlan(job->client, *plan, deadline) : plan.error();
                if (!verified && result == LocaleResult::applied) {
                    verified = true;
                    deadline = std::min(windowEnd, GetTickCount64() + 1500);
                }
                {
                    const std::lock_guard lock(g_patchCS);
                    for (auto& target : std::span(g_targets).first(g_targetCount))
                        if (target.pid == pid && target.startTime == start) RecordLocaleResult(target, result);
                }
                if (result == LocaleResult::ambiguous || result == LocaleResult::stopped ||
                    WaitForSingleObject(reader.get(), verified ? 50 : 20) != WAIT_TIMEOUT) break;
            }
        } catch (const std::exception&) {
            // The next full scan can retry while the startup window is open.
        }
    }
    const std::lock_guard lock(g_patchCS);
    --g_focusScans;
    for (auto& target : std::span(g_targets).first(g_targetCount)) {
        if (target.pid != pid || target.startTime != start) continue;
        target.focusActive = false;
        target.lastScan = 0;
        break;
    }
    ScheduleLocaleScan();
    return 0;
}

static DWORD WINAPI FullScanThread(LPVOID parameter) {
    const std::unique_ptr<FullScanJob> job(static_cast<FullScanJob*>(parameter));
    LocaleResult result = LocaleResult::stopped;
    FocusScanJob focus{*job, {}, 0};
    const auto age = AgeMs(job->start);
    if (age < PATCH_ACTIVE_MS) {
        const auto deadline = GetTickCount64() + (PATCH_ACTIVE_MS - age);
        const WinHandle reader(OpenProcess(readAccess, FALSE, job->pid));
        if (reader && StartTime(reader.get()) == job->start) {
            try {
                auto plan = FindLocalePlan(reader.get(), deadline);
                result = plan ? ApplyLocalePlan(*job, *plan, deadline) : plan.error();
                if (plan && result != LocaleResult::applied && result != LocaleResult::stopped) {
                    std::ranges::sort(plan->raw, {}, &LocaleCandidate::entry);
                    focus.count = std::min(focus.centers.size(), plan->raw.size());
                    for (std::size_t i = 0; i < focus.count; ++i) focus.centers[i] = plan->raw[i].entry;
                }
            } catch (const std::exception&) {
                result = LocaleResult::unreadable;
            }
        }
    }
    const std::lock_guard lock(g_patchCS);
    g_fullScanBusy = false;
    for (auto& target : std::span(g_targets).first(g_targetCount)) {
        if (target.pid != job->pid || target.startTime != job->start) continue;
        RecordLocaleResult(target, result);
        if (focus.count && focus.centers[0] != target.focusedAddress && AgeMs(job->start) < PATCH_ACTIVE_MS) {
            auto worker = std::unique_ptr<FocusScanJob>(new (std::nothrow) FocusScanJob(focus));
            if (worker && StartWorker(FocusScanThread, worker.get())) {
                worker.release();
                target.focusedAddress = focus.centers[0];
                target.focusActive = true;
                ++g_focusScans;
            }
        }
        break;
    }
    ScheduleLocaleScan();
    return 0;
}

// Called with g_patchCS held to serialize full scans across clients.
static void ScheduleLocaleScan() {
    if (g_fullScanBusy || !g_thrRunning) return;
    const auto now = GetTickCount64();
    for (int offset = 0; offset < g_targetCount; ++offset) {
        const int i = (g_scanTurn + offset) % g_targetCount;
        auto& target = g_targets[i];
        if (!target.target || target.parsedDone || target.focusActive || target.lastResult == LocaleResult::ambiguous ||
            AgeMs(target.startTime) >= PATCH_ACTIVE_MS || (target.lastScan && now - target.lastScan < 1000) ||
            !ImageReady(target.pid, target.startTime))
            continue;
        target.lastScan = now;
        auto job = std::unique_ptr<FullScanJob>(
            new (std::nothrow) FullScanJob{target.pid, target.startTime, static_cast<DWORD>(*target.target)});
        if (job && StartWorker(FullScanThread, job.get())) {
            job.release();
            g_fullScanBusy = true;
            g_scanTurn = (i + 1) % g_targetCount;
            break;
        }
    }
}

static void PatchAll(void) {
    const std::lock_guard lock(g_patchCS);
    DWORD pids[MAX_PROC];
    ULONGLONG starts[MAX_PROC];
    const int count = FindProcesses(IsWowName, pids, MAX_PROC, starts);

    int alive = 0;
    for (const auto& target : std::span(g_targets).first(g_targetCount)) {
        for (int i = 0; i < count; ++i) {
            if (target.pid != pids[i] || target.startTime != starts[i]) continue;
            g_targets[alive++] = target;
            break;
        }
    }
    g_targetCount = alive;

    for (int i = 0; i < count; ++i) {
        const auto pid = pids[i];
        const auto start = starts[i];
        PinOnce(pid, start);
        if (!start || std::ranges::any_of(std::span(g_targets).first(g_targetCount), [&](const auto& target) {
                return target.pid == pid && target.startTime == start;
            })) continue;

        wchar_t path[1024], locale[32]{};
        if (!GetProcessPath(pid, path, std::size(path)) || KindFromPath(path) != CK_RETAIL ||
            !ReadWtfValue(path, "textLocale", locale, std::size(locale)) || _wcsicmp(locale, L"zhCN"))
            continue;
        if (AgeMs(start) >= PATCH_ACTIVE_MS) {
            g_targets[g_targetCount++] = {pid, start, std::nullopt};
        } else {
            LogMsg(L"检测到游戏进程 (pid %lu)", pid);
            g_targets[g_targetCount++] = {pid, start, TargetForProcess(start)};
        }
    }

    ScheduleLocaleScan();
    g_gameRunning = count > 0;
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
    return ShouldAutoExit(std::span(progress).first(count), g_fullScanBusy || g_focusScans != 0);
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
// 不做运行期校验：补丁只在进程启动后的 20 秒窗口内有效，
// 窗口外的进程完全放手，只保留新进程监视。
static DWORD WINAPI PollThread(LPVOID) {
    while (g_thrRunning) {
        PatchAll();
        Sleep(500);
    }
    return 0;
}
static COLORREF BuildLatestClientStatus(wchar_t* out, std::size_t cap) {
    PinRecord client{};
    std::optional<LocaleTarget> locale;
    {
        const std::lock_guard patchLock(g_patchCS);
        const std::lock_guard pinLock(g_pinCS);
        const auto records = std::span(g_pinPids).first(g_pinN);
        const auto latest = std::ranges::max_element(records, {}, &PinRecord::start);
        if (latest == records.end()) {
            wcscpy(out, L"游戏运行中");
            return COL_GRAY;
        }
        client = *latest;
        const auto targets = std::span(g_targets).first(g_targetCount);
        const auto target = std::ranges::find_if(targets, [&](const auto& item) {
            return item.pid == client.pid && item.startTime == client.start;
        });
        if (target != targets.end()) locale = *target;
    }

    wchar_t ui[64]{};
    const wchar_t* anti = L"";
    bool verified = false, issue = false;
    if (locale) {
        const wchar_t* status = L"";
        switch (locale->lastResult) {
        case LocaleResult::applied:
            swprintf(ui, std::size(ui), L" · 界面√ %d.0", locale->target.value_or(11) + 1);
            verified = true;
            break;
        case LocaleResult::write_error: status = L"界面写入失败"; break;
        case LocaleResult::readback_unreadable: status = L"界面未读回"; break;
        case LocaleResult::readback_mismatch: status = L"界面值不对"; break;
        case LocaleResult::unreadable: status = L"界面候选无法复核"; break;
        case LocaleResult::ambiguous: status = L"界面匹配有歧义"; break;
        default:
            if (AgeMs(client.start) >= PATCH_ACTIVE_MS) status = L"界面窗口已过";
            break;
        }
        if (*status) {
            issue = true;
            swprintf(ui, std::size(ui), L" · %ls", status);
        }
    }
    if (!client.running || client.report.state == AntiState::access_failed) {
        const auto& report = client.report;
        switch (report.state) {
        case AntiState::non_cn: anti = L" · 非国服"; break;
        case AntiState::unsupported: anti = L" · 反和谐未适配"; issue = true; break;
        case AntiState::expired: anti = L" · 反和谐窗口已过"; issue = true; break;
        case AntiState::access_failed:
            anti = report.error == ERROR_ACCESS_DENIED ?
                L" · 反和谐无法访问（需管理员）" : L" · 反和谐无法访问";
            issue = true;
            break;
        case AntiState::checked: {
            const int checks = (report.defaultValue == Readback::verified) + (report.cvar == Readback::verified);
            verified |= checks > 0;
            issue |= checks < 2;
            if (checks == 2) anti = L" · 反和谐√";
            else if (checks == 1) anti = L" · 反和谐部分验证";
            else if (report.defaultValue == Readback::mismatch || report.cvar == Readback::mismatch)
                anti = L" · 反和谐值不对";
            else anti = L" · 反和谐未读回";
            break;
        }
        }
    }
    const auto* meta = MetaForKind(client.kind);
    swprintf(out, cap, L"%ls%ls%ls", meta ? meta->label : L"游戏运行中", ui, anti);
    return issue ? COL_ORANGE : verified ? COL_GREEN : COL_GRAY;
}

static void UpdateUI(void) {
    if (!g_hwnd) return;
    // 进程快照 + WTF 读取每 5 秒一次即可，窗口刷新由 1 秒 timer 驱动
    static ULONGLONG lastProbe = 0;
    static BOOL bnetCached = FALSE;
    ULONGLONG probeNow = GetTickCount64();
    if (probeNow - lastProbe >= 5000) {
        lastProbe = probeNow;
        bnetCached = BattleNetRunning();
    }
    BOOL bnet = bnetCached;
    SetTextIfChanged(g_lblBnet, bnet ? L"战网：运行中" : L"战网：未运行");
    SetDot(g_dotBnet, &g_bnetColor, bnet ? COL_GREEN : COL_GRAY);
    POINT mouse{};
    RECT window{};
    const bool hovering = IsWindowVisible(g_hwnd) && GetCursorPos(&mouse) &&
                          GetWindowRect(g_hwnd, &window) && PtInRect(&window, mouse);
    const bool notice = g_notice && probeNow < g_noticeUntil;
    g_hintColor = notice ? COL_ORANGE : COL_MUTED;
    SetTextIfChanged(g_lblHint, notice ? g_notice : hovering ? L"如有问题请右击此处反馈" : L"");
    if (g_gameRunning) {
        wchar_t status[256];
        const auto color = BuildLatestClientStatus(status, std::size(status));
        SetTextIfChanged(g_lblStatus, status);
        SetDot(g_dotStatus, &g_statusColor, color);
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
    if (dwa) {
        const BOOL dark = TRUE;
        if (FAILED(dwa(hwnd, 20, &dark, sizeof(dark)))) dwa(hwnd, 19, &dark, sizeof(dark));
        const int rounded = 2;
        dwa(hwnd, 33, &rounded, sizeof(rounded));
    }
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
    if (const auto theme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        using SetTheme = HRESULT (WINAPI*)(HWND, LPCWSTR, LPCWSTR);
        if (const auto set = reinterpret_cast<SetTheme>(GetProcAddress(theme, "SetWindowTheme")))
            set(g_logEdit, L"DarkMode_Explorer", nullptr);
        FreeLibrary(theme);
    }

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

static bool SlideArmed() {
    return g_slideWaiting || g_slideCloseAt != 0;
}

static int SlideLimit(HWND button) {
    RECT rect{};
    GetClientRect(button, &rect);
    return std::max(1, static_cast<int>(rect.right) - 36);
}

static void CancelSlide() {
    if (SlideArmed()) g_autoExitCancelled = true;
    g_slideWaiting = false;
    g_slideCloseAt = 0;
    SetWindowTextW(g_btnStart, L"▶  打开战网");
    InvalidateRect(g_btnStart, nullptr, FALSE);
}

static void ShowFeedbackMenu(HWND parent) {
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 1, L"新建 GitHub Issue");
    AppendMenuW(menu, MF_STRING, 2, L"复制 QQ 群号 339651215");
    AppendMenuW(menu, MF_STRING, 3, L"打开日志目录");
    POINT pt{};
    GetCursorPos(&pt);
    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, parent, nullptr);
    DestroyMenu(menu);
    if (command == 1) {
        ShellExecuteW(parent, L"open", L"https://github.com/adavak/CNWoW_Patcher/issues/new", nullptr, nullptr, SW_SHOWNORMAL);
    } else if (command == 2 && OpenClipboard(parent)) {
        constexpr wchar_t group[] = L"339651215";
        if (HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, sizeof(group)); data) {
            if (auto* memory = GlobalLock(data)) {
                std::memcpy(memory, group, sizeof(group));
                GlobalUnlock(data);
                if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data)) data = nullptr;
            }
            if (data) GlobalFree(data);
        }
        CloseClipboard();
    } else if (command == 3) {
        wchar_t path[MAX_PATH]{};
        if (GetLogDirectory(path)) ShellExecuteW(parent, L"open", path, nullptr, nullptr, SW_SHOWNORMAL);
    }
}

static LRESULT CALLBACK FwdProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    WNDPROC old = (WNDPROC)GetPropW(h, L"OLDPROC");
    if (h == g_chkChaos && (m == WM_RBUTTONUP || m == WM_CONTEXTMENU)) {
        ShowChaosMenu(h);
        return 0;
    }
    if (h == g_lblHint && (m == WM_RBUTTONUP || m == WM_CONTEXTMENU)) {
        ShowFeedbackMenu(g_hwnd);
        return 0;
    }
    if (h == g_btnStart) {
        if (m == WM_LBUTTONDOWN && (SlideArmed() || GET_X_LPARAM(l) <= 38)) {
            g_slideDragging = true;
            g_slideMoved = false;
            g_slideDown = GET_X_LPARAM(l);
            SetCapture(h);
            return 0;
        }
        if (m == WM_LBUTTONUP && g_slideDragging) {
            g_slideDragging = false;
            ReleaseCapture();
            if (g_slideMoved && g_slidePos >= SlideLimit(h) - 8) {
                g_slidePos = SlideLimit(h);
                g_slideWaiting = true;
                g_slideCloseAt = 0;
                SetWindowTextW(h, L"游戏成功运行后关闭…");
            } else if (g_slideMoved || SlideArmed()) {
                CancelSlide();
            } else {
                SendMessageW(g_hwnd, WM_COMMAND, IDC_START_BTN, reinterpret_cast<LPARAM>(h));
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (m == WM_CAPTURECHANGED && g_slideDragging) {
            g_slideDragging = false;
            CancelSlide();
        }
        if (m == WM_MOUSEMOVE && g_slideDragging) {
            const auto x = GET_X_LPARAM(l);
            if (abs(x - g_slideDown) > 4) g_slideMoved = true;
            if (g_slideMoved) g_slidePos = std::clamp(x - 17, 0, SlideLimit(h));
            InvalidateRect(h, nullptr, FALSE);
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
    InvalidateRect(g_chkChaos, nullptr, FALSE);
}
static void ApplyChaosSelection(int id) {
    if (id == IDM_CHAOS_RANDOM) {
        g_chaosFixed = 0;
    } else if (id > IDM_CHAOS_RANDOM && id <= IDM_CHAOS_RANDOM + 12) {
        g_chaosFixed = id - IDM_CHAOS_RANDOM;
    } else {
        return;
    }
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
static void ShowLauncherError(const wchar_t* text) {
    g_notice = text;
    g_noticeUntil = GetTickCount64() + 15000;
    LogMsg(L"%ls", text);
    UpdateUI();
}

static void OpenBattleNet(void) {
    wchar_t bn[1024];
    if (!FindBattleNetPath(bn, 1024)) {
        ShowLauncherError(L"找不到战网，请确认已安装 Battle.net。");
        return;
    }
    if ((INT_PTR)ShellExecuteW(g_hwnd, L"open", bn, NULL, NULL, SW_SHOWNORMAL) > 32)
        LogMsg(L"已打开战网");
    else
        ShowLauncherError(L"打开战网失败");
}

static void PaintCapsule(HDC dc, RECT rect, COLORREF color) {
    const GdiObject<HBRUSH> brush(CreateSolidBrush(color));
    const auto oldBrush = SelectObject(dc, brush.get());
    const auto oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    const auto radius = std::min(rect.right - rect.left, rect.bottom - rect.top);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
}

static void PaintLauncherButton(const DRAWITEMSTRUCT& draw) {
    const auto width = draw.rcItem.right - draw.rcItem.left;
    const auto height = draw.rcItem.bottom - draw.rcItem.top;
    const HDC memory = CreateCompatibleDC(draw.hDC);
    const GdiObject<HBITMAP> bitmap(memory ? CreateCompatibleBitmap(draw.hDC, width, height) : nullptr);
    const bool buffered = bitmap != nullptr;
    const HDC dc = buffered ? memory : draw.hDC;
    const auto oldBitmap = buffered ? SelectObject(memory, bitmap.get()) : nullptr;
    RECT bounds = buffered ? RECT{0, 0, width, height} : draw.rcItem;
    const auto background = draw.itemState & ODS_SELECTED ? COL_ACCENT_H :
                            g_btnHover ? COL_ACCENT_HV : COL_ACCENT;
    const GdiObject<HBRUSH> brush(CreateSolidBrush(background));
    FillRect(dc, &bounds, brush.get());
    const auto oldFont = SelectObject(dc, g_fontTitle.get());
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, COL_TEXT);
    wchar_t text[64]{};
    if (!SlideArmed() && g_slidePos > SlideLimit(draw.hwndItem) / 2)
        wcscpy(text, L"彻底关闭");
    else
        GetWindowTextW(draw.hwndItem, text, static_cast<int>(std::size(text)));
    DrawTextW(dc, text, -1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    const auto phase = GetTickCount64() % 10000;
    if (g_btnHover || g_slideDragging || g_slidePos || SlideArmed() || phase < 2000) {
        const int glow = g_btnHover || g_slideDragging || g_slidePos || SlideArmed() ?
                         1 : phase < 1000 ? static_cast<int>(phase) : static_cast<int>(2000 - phase);
        const COLORREF color = g_btnHover || g_slideDragging || g_slidePos || SlideArmed() ? RGB(160, 210, 255) :
                               RGB(30 + glow / 8, 128 + glow / 13, 230 + glow / 45);
        const auto x = bounds.left + 10 + g_slidePos;
        const auto y = bounds.top + (height - 30) / 2;
        PaintCapsule(dc, {x, y, x + 16, y + 30}, color);
    }
    SelectObject(dc, oldFont);
    if (buffered) {
        BitBlt(draw.hDC, draw.rcItem.left, draw.rcItem.top, width, height, memory, 0, 0, SRCCOPY);
        SelectObject(memory, oldBitmap);
    }
    if (memory) DeleteDC(memory);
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
        g_btnStart = CreateWindowExW(0, L"BUTTON", L"▶  打开战网",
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
            int cw = sz.cx + 46;
            g_chkChaos = CreateWindowExW(0, L"BUTTON", L"混乱模式",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                bx + 600 - cw, 292, cw, 33, hwnd, (HMENU)IDC_CHAOS, NULL, NULL);
        }

        SendMessageW(g_chkChaos, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);
        Subclass(g_chkChaos);
        Subclass(g_btnStart);


        g_lblHint = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOTIFY,
            30, 296, W - 184 - 40, 26, hwnd, (HMENU)IDC_HINT_LBL, NULL, NULL);
        SendMessageW(g_lblHint, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);
        Subclass(g_lblHint);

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
        SetTimer(hwnd, SLIDE_TIMER, 40, nullptr);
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
            PaintLauncherButton(*di);
            return TRUE;
        }
        if (di->CtlType == ODT_BUTTON && di->CtlID == IDC_CHAOS) {
            auto r = di->rcItem;
            FillRect(di->hDC, &r, g_brBG.get());
            const bool on = ChaosChecked();
            const auto top = (r.bottom + r.top - 18) / 2;
            PaintCapsule(di->hDC, {r.left, top, r.left + 34, top + 18}, on ? COL_ACCENT : COL_GRAY);
            const auto thumb = r.left + (on ? 18 : 2);
            PaintCapsule(di->hDC, {thumb, top + 2, thumb + 14, top + 16}, COL_TEXT);
            r.left += 42;
            SetBkMode(di->hDC, TRANSPARENT);
            SetTextColor(di->hDC, COL_TEXT);
            wchar_t text[16]{};
            GetWindowTextW(di->hwndItem, text, static_cast<int>(std::size(text)));
            DrawTextW(di->hDC, text, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            if (di->itemState & ODS_FOCUS) DrawFocusRect(di->hDC, &di->rcItem);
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
    case WM_TIMER: {
        const auto now = GetTickCount64();
        if (wp == SLIDE_TIMER) {
            static bool wasPulsing = false;
            const bool pulsing = now % 10000 < 2000;
            const bool returning = !SlideArmed() && !g_slideDragging && g_slidePos > 0;
            if (returning) g_slidePos -= std::max(1, g_slidePos / 4);
            if (IsWindowVisible(hwnd) && (returning || pulsing || wasPulsing))
                InvalidateRect(g_btnStart, nullptr, FALSE);
            wasPulsing = pulsing;
            return 0;
        }
        const bool autoExit = g_autoExit && !g_autoExitCancelled;
        const bool ready = (g_slideWaiting || autoExit) && AutoExitReady();
        if (g_slideWaiting && ready) {
            g_slideWaiting = false;
            g_slideCloseAt = now + SLIDE_CLOSE_MS;
        }
        if (g_slideCloseAt && now < g_slideCloseAt) {
            wchar_t label[32]{};
            swprintf(label, std::size(label), L"%llu 秒后关闭", (g_slideCloseAt - now + 999) / 1000);
            SetTextIfChanged(g_btnStart, label);
        }
        if ((g_slideCloseAt && now >= g_slideCloseAt) ||
            (autoExit && ready && !SlideArmed() && !g_slideDragging)) {
            PinLog("auto exit: patch work completed");
            DestroyWindow(hwnd);
            return 0;
        }
        UpdateUI();
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_EXIT_BTN && HIWORD(wp) == BN_CLICKED) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wp) == IDC_AUTO_EXIT && HIWORD(wp) == BN_CLICKED) {
            g_autoExit = IsDlgButtonChecked(hwnd, IDC_AUTO_EXIT) == BST_CHECKED;
            g_autoExitCancelled = false;
            if (!SaveAutoExit(g_autoExit)) LogMsg(L"无法保存自动退出设置");
            return 0;
        }
        if (LOWORD(wp) == IDC_START_BTN) {
            if (SlideArmed()) CancelSlide();
            else OpenBattleNet();
            return 0;
        }
        if (LOWORD(wp) == IDC_CHAOS) {
            g_chaosOn = !g_chaosOn.load();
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
    case WM_SHOW_EXISTING:
        ShowWindow(hwnd, SW_SHOW);
        ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
        TrayHide();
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
    const WinHandle instance(CreateMutexW(nullptr, TRUE, L"Local\\CNWoWPatcher_SingleInstance"));
    const auto instanceError = GetLastError();
    if (!instance) return 1;
    if (instanceError == ERROR_ALREADY_EXISTS) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (const auto existing = FindWindowW(L"CNWoWPatcherMain", nullptr)) {
                DWORD pid = 0;
                GetWindowThreadProcessId(existing, &pid);
                AllowSetForegroundWindow(pid);
                PostMessageW(existing, WM_SHOW_EXISTING, 0, 0);
                break;
            }
            Sleep(50);
        }
        return 0;
    }
    PinLog("session start pid=%lu", GetCurrentProcessId());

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

    HWND hwnd = CreateWindowExW(0, L"CNWoWPatcherMain", L"CN-WoW Patcher - " APP_AUTH L" " APP_VER,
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
