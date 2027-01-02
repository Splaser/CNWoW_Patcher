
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
#include <winver.h>
#include <shellapi.h>
#include <commctrl.h>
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
#include "offset_config.hpp"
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
#include <system_error>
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
#define APP_VER  L"v1.48.0"
#define APP_AUTH L"Adavak"

#define IDC_START_BTN  1003
#define IDC_STATUS_DOT 1004
#define IDC_STATUS_LBL 1005
#define IDC_CHAOS      1006
#define IDC_ADMIN_HINT 1007
#define IDC_TOP_LBL    1008
#define IDC_AUTO_EXIT  1009
#define IDC_EXIT_BTN   1010
#define IDM_CHAOS_RANDOM 2000

#define WM_TRAYICON  (WM_APP + 1)
#define WM_APP_LOG   (WM_APP + 3)
#define WM_SHOW_EXISTING (WM_APP + 4)

static HWND g_hwnd;
static std::atomic<HWND> g_hwndLog{};
static HWND g_btnStart, g_lblStatus, g_dotStatus, g_chkChaos, g_lblAdminHint, g_chaosTip;
static bool g_autoExit = false;
static bool g_autoExitCancelled = false;
static std::optional<LocalePrefixes> g_localePrefixes;
static std::uint32_t g_localeAnchorRva;
static bool g_slideDragging = false, g_slideMoved = false, g_slideWaiting = false;
static int g_slidePos = 0, g_slideDown = 0;
static ULONGLONG g_slideCloseAt = 0;
static constexpr UINT_PTR SLIDE_TIMER = 2;
static constexpr ULONGLONG SLIDE_CLOSE_MS = 20000;
static constexpr ULONGLONG AUTO_EXIT_DELAY_MS = 120000;
static GdiObject<HFONT> g_fontUI, g_fontTitle, g_fontSmall, g_fontMono;
static GdiObject<HBRUSH> g_brBG, g_brPanel;
static NOTIFYICONDATAW g_nid;
static bool g_inTray = false;
static std::atomic<BOOL> g_logOpen{FALSE};
static std::mutex g_logCS;
static bool g_logRefreshPending = false;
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
// 写入限于进程启动窗口；超时后只读检测。
static constexpr ULONGLONG PATCH_ACTIVE_MS = patchWindowMs;
enum class LocaleResult { pending, no_match, ambiguous, unreadable, write_error, readback_unreadable, readback_mismatch, missed_window, applied, stopped };
struct LocaleTarget {
    DWORD pid;
    ULONGLONG startTime;
    int target;
    ULONGLONG lastScan{};
    std::uintptr_t focusedAddress{};
    bool focusActive{};
    bool parsedDone{};
    bool probeFinished{};
    LocaleResult lastResult{LocaleResult::pending};
};
static LocaleTarget g_targets[MAX_PROC];
static int g_targetCount = 0;
typedef enum { CK_RETAIL, CK_FOREVER, CK_CLASSIC_ERA, CK_ANNIVERSARY, CK_CLASSIC_TITAN, CK_CLASSIC, CK_NONE } ClientKind;

enum class AntiState { non_cn, unsupported, access_failed, checked };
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

static void PinLog(const char* fmt, ...);
static std::string Utf8(const wchar_t* value);

static void LogMsg(const wchar_t *fmt, ...) {
    wchar_t line[std::size(g_logBuf[0])]{};
    SYSTEMTIME st{};
    GetLocalTime(&st);
    const int prefix = swprintf(line, std::size(line), L"[%02u:%02u:%02u] ",
                                unsigned(st.wHour), unsigned(st.wMinute), unsigned(st.wSecond));
    if (prefix < 0 || static_cast<std::size_t>(prefix) >= std::size(line) - 1) return;
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(line + prefix, std::size(line) - prefix - 1, fmt, ap);
    va_end(ap);
    line[std::size(line) - 1] = L'\0';
    PinLog("%s", Utf8(line + prefix).c_str());
    const std::lock_guard lock(g_logCS);
    std::ranges::copy(line, g_logBuf[g_logHead]);
    g_logHead = (g_logHead + 1) % 64;
    if (g_logCount < 64) g_logCount++;
    else g_logStart = (g_logStart + 1) % 64;
    if (const auto log = g_hwndLog.load(); g_logOpen && log && !g_logRefreshPending)
        g_logRefreshPending = PostMessageW(log, WM_APP_LOG, 0, 0) != FALSE;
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
struct ClientMeta {
    ClientKind kind;
    const wchar_t* folder;
    const wchar_t* label;
    const wchar_t* section;
    std::string_view product;
};

static constexpr ClientMeta clients[] = {
    { CK_RETAIL,        L"_retail_",        L"正式服",    L"retail",        "wow" },
    { CK_FOREVER,       L"_forever_",       L"无限服",    L"forever",       "wowf" },
    { CK_CLASSIC_ERA,   L"_classic_era",    L"经典旧世",  L"classic_era",   "wow_classic_era" },
    { CK_ANNIVERSARY,   L"_anniversary_",   L"周年服",    L"anniversary",   "wow_anniversary" },
    { CK_CLASSIC_TITAN, L"_classic_titan_", L"时光服",    L"classic_titan", "wow_classic_titan" },
    { CK_CLASSIC,       L"_classic_",       L"熊猫人怀旧", L"classic",       "wow_classic" },
};
static_assert(std::size(clients) == CK_NONE);
static_assert([] {
    for (std::size_t i = 0; i < std::size(clients); ++i)
        if (clients[i].kind != i) return false;
    return true;
}());

static ClientKind KindFromPath(const wchar_t* path) {
    if (!path || !*path) return CK_RETAIL;
    // Match the specific Classic directories before the generic _classic_ prefix.
    for (const auto& client : clients)
        if (client.kind != CK_RETAIL && ContainsNoCase(path, client.folder)) return client.kind;
    return ContainsNoCase(path, clients[CK_RETAIL].folder) ? CK_RETAIL : CK_NONE;
}

static const ClientMeta* MetaForKind(ClientKind kind) {
    return static_cast<unsigned>(kind) < std::size(clients) ? &clients[kind] : nullptr;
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

static int FindProcessesSnapshot(BOOL (*match)(const wchar_t*), DWORD *pids, int max, ULONGLONG* startTimes) {
    int fast = FindProcessesFast(match, pids, max, startTimes);
    if (fast >= 0) return fast;
    // 兜底：Toolhelp 快照
    int n = 0;
    const WinHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snap.get() == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (!Process32FirstW(snap.get(), &pe)) return -1;
    do {
        if (match(pe.szExeFile) && n < max) {
            pids[n] = pe.th32ProcessID;
            if (startTimes) startTimes[n] = GetProcStartTime(pids[n]);
            ++n;
        }
    } while (Process32NextW(snap.get(), &pe));
    return GetLastError() == ERROR_NO_MORE_FILES ? n : -1;
}

static int FindProcesses(BOOL (*match)(const wchar_t*), DWORD *pids, int max, ULONGLONG* startTimes = nullptr) {
    return std::max(0, FindProcessesSnapshot(match, pids, max, startTimes));
}

// The watchdog owns the cursor. A full snapshot periodically reconciles exits and PID reuse.
static bool RefreshWowSnapshot(WinHandle& cursor) {
    using NextProcess = LONG (NTAPI*)(HANDLE, ACCESS_MASK, ULONG, ULONG, HANDLE*);
    static const auto next = reinterpret_cast<NextProcess>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtGetNextProcess"));
    if (!next) return true;
    constexpr LONG noMoreEntries = static_cast<LONG>(0x8000001A);
    bool refresh = !cursor;
    for (unsigned i = 0; i < 4096; ++i) {
        HANDLE raw{};
        const auto status = next(cursor.get(), PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, 0, 0, &raw);
        if (status == noMoreEntries) return refresh;
        if (status < 0 || !raw) {
            cursor.reset();
            return true;
        }
        cursor.reset(raw);
        if (refresh) continue;
        wchar_t path[1024]{};
        DWORD length = std::size(path);
        if (!QueryFullProcessImageNameW(raw, 0, path, &length)) return true;
        const auto* slash = wcsrchr(path, L'\\');
        if (IsWowName(slash ? slash + 1 : path)) refresh = true;
    }
    return true;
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

static int GetProcessPath(DWORD pid, wchar_t *buf, int cap) {
    const WinHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!h) return 0;
    DWORD sz = cap;
    BOOL ok = QueryFullProcessImageNameW(h.get(), 0, buf, &sz);
    return ok ? (int)sz : 0;
}

// ---- 反和谐: overrideArchive 默认值锁定 ----
static constexpr wchar_t iniFilename[] = L"CN-WoW Patcher.ini";
static std::array<ClientOffsets, CK_NONE> g_offsets;
static std::array<std::optional<ClientVersion>, CK_NONE> g_clientVersions;
static std::mutex g_offsetsMutex;
static std::filesystem::path g_iniCachePath;
static bool g_iniCacheWritable{};
static IniCacheWriter g_iniWriter;

static ClientOffsets OffsetHints(ClientKind kind, const std::optional<ClientVersion>& actual, bool& versionMatches) {
    const std::lock_guard lock(g_offsetsMutex);
    versionMatches = actual && actual == g_clientVersions[kind];
    if (actual && g_clientVersions[kind] && actual != g_clientVersions[kind]) return {};
    return g_offsets[kind];
}

static std::optional<ClientVersion> ReadClientVersion(const wchar_t* path, ClientKind kind) {
    std::optional<ClientVersion> fixedVersion;
    DWORD ignored{};
    const auto length = GetFileVersionInfoSizeW(path, &ignored);
    if (length && length <= 1024 * 1024) {
        const std::unique_ptr<BYTE[]> data(new (std::nothrow) BYTE[length]);
        if (data && GetFileVersionInfoW(path, 0, length, data.get())) {
            struct Translation { WORD language; WORD codePage; };
            void* value = nullptr;
            UINT size = 0;
            if (VerQueryValueW(data.get(), L"\\VarFileInfo\\Translation", &value, &size) && value) {
                const auto entries = std::span(static_cast<const Translation*>(value), size / sizeof(Translation));
                for (const auto& entry : entries) {
                    wchar_t key[64]{};
                    swprintf(key, std::size(key), L"\\StringFileInfo\\%04x%04x\\FileVersion",
                             unsigned(entry.language), unsigned(entry.codePage));
                    if (VerQueryValueW(data.get(), key, &value, &size) && value && size) {
                        const auto* versionText = static_cast<const wchar_t*>(value);
                        const auto version = ParseClientVersion(std::wstring_view(versionText, size - 1));
                        if (version) return version;
                    }
                }
            }
            if (VerQueryValueW(data.get(), L"\\", &value, &size) && value && size >= sizeof(VS_FIXEDFILEINFO)) {
                const auto* info = static_cast<const VS_FIXEDFILEINFO*>(value);
                if (info->dwSignature == 0xFEEF04BD && HIWORD(info->dwFileVersionMS))
                    fixedVersion = ClientVersion{HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                                                 HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS)};
            }
        }
    }

    const auto buildInfo = std::filesystem::path(path).parent_path().parent_path() / L".build.info";
    if (const File file(_wfopen(buildInfo.c_str(), L"rb")); file) {
        std::array<char, 65536> buffer;
        const auto size = fread(buffer.data(), 1, buffer.size(), file.get());
        if (!ferror(file.get()) && size < buffer.size()) {
            const auto version = FindBuildInfoVersion(std::string_view(buffer.data(), size), clients[kind].product);
            if (version) return version;
        }
    }
    return fixedVersion;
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

static void TrimPinLog(const wchar_t* path, std::size_t tailLimit) {
    // Leave the log alone if another instance currently has it open for writing.
    const File file(_wfsopen(path, L"r+b", _SH_DENYWR));
    if (!file || _fseeki64(file.get(), 0, SEEK_END) != 0) return;
    const auto length = _ftelli64(file.get());
    if (length <= 0) return;
    const auto bytes = static_cast<std::size_t>(std::min<long long>(length, tailLimit));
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

static std::filesystem::path PatcherDirectory(const wchar_t* parent) {
    const auto path = std::filesystem::path(parent) / L"CN-WoW Patcher";
    if (CreateDirectoryW(path.c_str(), nullptr)) return path;
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)
        ? path : std::filesystem::path{};
}

static const std::filesystem::path& AppDataDirectory() {
    static const auto directory = [] {
        wchar_t path[MAX_PATH]{};
        const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", path, std::size(path));
        return length && length < std::size(path) ? PatcherDirectory(path) : std::filesystem::path{};
    }();
    return directory;
}

static std::filesystem::path LogDirectory() {
    if (!AppDataDirectory().empty()) return AppDataDirectory();
    wchar_t path[MAX_PATH]{};
    const auto length = GetTempPathW(std::size(path), path);
    return length && length < std::size(path) ? PatcherDirectory(path) : std::filesystem::path{};
}

static void PinLog(const char *fmt, ...) {
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    static const auto path = [] {
        const auto directory = LogDirectory();
        return directory.empty() ? std::filesystem::path{} : directory / L"cnwow_pin.log";
    }();
    if (path.empty()) return;
    static File file([] {
        TrimPinLog(path.c_str(), pinLogMaxBytes - 8192);
        return _wfopen(path.c_str(), L"a");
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
    if (_ftelli64(file.get()) >= static_cast<long long>(pinLogMaxBytes)) {
        file.reset();
        TrimPinLog(path.c_str(), 3 * 1024 * 1024);
        file.reset(_wfopen(path.c_str(), L"a"));
    }
}

static std::string Utf8(const wchar_t* value) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, value, -1, result.data(), size, nullptr, nullptr);
    result.pop_back();
    return result;
}

static std::uint64_t IniFileTime(const std::filesystem::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (path.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes) ||
        (attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    return (static_cast<std::uint64_t>(attributes.ftLastWriteTime.dwHighDateTime) << 32) |
        attributes.ftLastWriteTime.dwLowDateTime;
}

static std::string_view EmbeddedOffsetsIni() {
    const auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(1), RT_RCDATA);
    if (!resource) return {};
    const auto data = LoadResource(nullptr, resource);
    if (!data) return {};
    const auto* bytes = static_cast<const char*>(LockResource(data));
    return bytes ? std::string_view(bytes, SizeofResource(nullptr, resource)) : std::string_view{};
}

// A zero is an explicit placeholder. Object fields can be smaller than an RVA.
static std::optional<std::uint32_t> ParseOffset(const std::wstring& text, bool objectField) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos || text[first] == L'-') return std::nullopt;
    const auto* begin = text.c_str() + first;
    const int radix = text[first] == L'0' && first + 1 < text.size() &&
        (text[first + 1] == L'x' || text[first + 1] == L'X') ? 16 : 10;
    wchar_t* end = nullptr;
    const auto value = wcstoul(begin, &end, radix);
    if (end == begin || value >= 0x80000000UL || (!objectField && value != 0 && value < 0x10000UL))
        return std::nullopt;
    if (text.find_first_not_of(L" \t\r\n", end - text.c_str()) != std::wstring::npos) return std::nullopt;
    return static_cast<std::uint32_t>(value);
}

static bool ProbeIniCache(const std::filesystem::path& path) {
    if (path.empty()) return false;
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)))
        return false;
    wchar_t temporary[MAX_PATH]{};
    if (!GetTempFileNameW(path.parent_path().c_str(), L"ini", 0, temporary)) return false;
    const WinHandle probe(CreateFileW(temporary, GENERIC_WRITE | DELETE, 0, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (probe.get() == INVALID_HANDLE_VALUE) {
        DeleteFileW(temporary);
        return false;
    }
    constexpr char byte = ' ';
    DWORD written{};
    return WriteFile(probe.get(), &byte, sizeof(byte), &written, nullptr) && written == sizeof(byte);
}

static void LoadOffsets() {
    wchar_t modulePath[1200]{};
    const auto length = GetModuleFileNameW(nullptr, modulePath, std::size(modulePath));
    const std::filesystem::path module = length && length < std::size(modulePath)
        ? std::filesystem::path(modulePath) : std::filesystem::path{};
    if (!AppDataDirectory().empty()) g_iniCachePath = AppDataDirectory() / iniFilename;
    g_iniWriter.readable = CanReadIniCache(g_iniCachePath);
    g_iniCacheWritable = g_iniWriter.readable && ProbeIniCache(g_iniCachePath);
    const auto exeTime = IniFileTime(module);
    const auto cacheTime = g_iniWriter.readable ? IniFileTime(g_iniCachePath) : 0;
    if (!g_iniWriter.readable) PinLog("ini unreadable at startup; saving disabled until restart");
    PinLog("ini cache=%s source=%s writable=%d", Utf8(g_iniCachePath.c_str()).c_str(),
           cacheTime ? "cache" : "embedded", g_iniCacheWritable);

    const auto ini = EmbeddedOffsetsIni();
    const auto embeddedValue = [&](const wchar_t* section, const wchar_t* key) {
        const auto value = EmbeddedIniValue(ini, Utf8(section), Utf8(key));
        return std::wstring(value.begin(), value.end());
    };
    const auto fileValue = [&](const wchar_t* section, const wchar_t* key) -> std::optional<std::wstring> {
        wchar_t text[128]{};
        if (!cacheTime) return std::nullopt;
        const auto count = GetPrivateProfileStringW(section, key, L"", text, std::size(text), g_iniCachePath.c_str());
        if (!count) return std::nullopt;
        return count < std::size(text) - 1 ? std::wstring(text, count) : std::wstring{};
    };
    for (std::size_t i = 0; i < std::size(clients); ++i) {
        const auto* section = clients[i].section;
        const auto versionText = fileValue(section, L"version");
        const auto version = versionText ? ParseClientVersion(*versionText) : std::nullopt;
        const bool useOverrides = version || (!versionText && cacheTime >= exeTime);
        bool usedOverride = false;
        for (const auto& [key, member] : offsetIniFields) {
            const bool objectField = member == &ClientOffsets::svc_value_off;
            const auto value = useOverrides ? fileValue(section, key) : std::nullopt;
            const auto offset = value ? ParseOffset(*value, objectField) : std::nullopt;
            if (value && !offset)
                PinLog("ini ignore %s/%s=%s", Utf8(section).c_str(), Utf8(key).c_str(), Utf8(value->c_str()).c_str());
            if (offset) usedOverride = true;
            const auto defaultOffset = ParseOffset(embeddedValue(section, key), objectField)
                .value_or(objectField ? 0x120 : 0);
            g_offsets[i].*member = offset.value_or(defaultOffset);
        }
        g_clientVersions[i] = usedOverride ? version : ParseClientVersion(embeddedValue(section, L"version"));
    }
    g_localeAnchorRva = ParseOffset(fileValue(L"retail", L"locale_db_rva")
        .value_or(embeddedValue(L"retail", L"locale_db_rva")), false).value_or(0);
    g_localePrefixes = ParseLocalePrefixes(fileValue(L"retail", L"expan_pairs")
        .value_or(embeddedValue(L"retail", L"expan_pairs")));
    if (g_localePrefixes)
        PinLog("expan_pairs t2=%02X%02X desc=%02X%02X",
               (*g_localePrefixes)[0][0], (*g_localePrefixes)[0][1],
               (*g_localePrefixes)[1][0], (*g_localePrefixes)[1][1]);
    else
        PinLog("expan_pairs missing/invalid; using byte scan");
    const auto& retail = g_offsets[CK_RETAIL];
    const auto& forever = g_offsets[CK_FOREVER];
    PinLog("ini loaded retail(u=0x%lX svc=0x%lX region=0x%lX sig=0x%lX) forever(u=0x%lX svc=0x%lX region=0x%lX sig=0x%lX)",
           static_cast<unsigned long>(retail.uncensor_rva), static_cast<unsigned long>(retail.svc_rva),
           static_cast<unsigned long>(retail.region_rva), static_cast<unsigned long>(retail.sig_rva),
           static_cast<unsigned long>(forever.uncensor_rva), static_cast<unsigned long>(forever.svc_rva),
           static_cast<unsigned long>(forever.region_rva), static_cast<unsigned long>(forever.sig_rva));
    PinLog("ini clients classic_era=%d anniversary=%d classic_titan=%d classic=%d (1=已配置)",
           !!g_offsets[CK_CLASSIC_ERA].sig_rva, !!g_offsets[CK_ANNIVERSARY].sig_rva,
           !!g_offsets[CK_CLASSIC_TITAN].sig_rva, !!g_offsets[CK_CLASSIC].sig_rva);
}

static void CacheOffsets(ClientKind kind, const ClientOffsets& offsets, const std::optional<ClientVersion>& version) {
    const std::lock_guard lock(g_offsetsMutex);
    auto& hints = g_offsets[kind];
    if (g_iniCachePath.empty() || (g_clientVersions[kind] == version && std::ranges::all_of(offsetIniFields, [&](const auto& field) {
        return hints.*field.member == offsets.*field.member;
    }))) return;
    const auto* section = clients[kind].section;
    if (g_iniWriter.save(g_iniCachePath, APP_VER, [&](const wchar_t* temp) {
            return WriteIniOffsets(temp, section, offsets, version);
        })) {
        hints = offsets;
        g_clientVersions[kind] = version;
        PinLog("ini cache updated section=%s", Utf8(section).c_str());
    } else {
        PinLog("ini cache update failed section=%s", Utf8(section).c_str());
    }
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
    auto* out = static_cast<BYTE*>(buffer);
    std::size_t read = 0;
    while (read < length) {
        const auto address = object + read;
        MEMORY_BASIC_INFORMATION page{};
        if (VirtualQueryEx(process, reinterpret_cast<const void*>(address), &page, sizeof(page)) != sizeof(page) ||
            page.State != MEM_COMMIT || (page.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
            break;
        const auto end = reinterpret_cast<std::uintptr_t>(page.BaseAddress) + page.RegionSize;
        if (end <= address) break;
        const auto chunk = std::min(length - read, end - address);
        if (!ReadMemory(process, address, out + read, chunk)) break;
        read += chunk;
    }
    return read;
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

static auto ValidatedServiceField(HANDLE process, std::span<const std::uint32_t> fields,
                                  std::uint32_t hint, bool fullViews) {
    return FindServiceValueOffset(fields, hint, [&](std::uint32_t offset) {
        if (!fullViews) return true;
        std::uintptr_t pointer{};
        std::memcpy(&pointer, std::as_bytes(fields).data() + offset - sizeof(pointer), sizeof(pointer));
        char literal[2]{};
        return UserPointer(pointer) && ReadMemory(process, pointer, literal, sizeof(literal)) &&
               literal[1] == 0 && (literal[0] == '0' || literal[0] == '1');
    });
}

struct ServiceState {
    std::optional<std::array<std::uint32_t, serviceZero.size()>> initialTuple;
    std::uintptr_t object{};
    std::uintptr_t candidate{};
    std::uintptr_t zeroString{};
    std::uint32_t valueOffset{};
    bool tupleReady{};
    bool allocatedString{};
};

enum class ServiceResult { pending, applied, ambiguous };

using ServiceTuple = std::array<std::uint32_t, serviceOne.size()>;

struct ServiceProbe {
    const char* stage = "object-name";
    std::optional<ServiceTuple> current;
    std::optional<ServiceTuple> configured;
};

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
                                      const ResolvedOffsets& resolved, bool fullViews, ServiceState& state,
                                      ServiceProbe* probe) {
    const auto& offsets = resolved.offsets;
    std::uintptr_t primaryCandidate{}, fallbackCandidate{};
    const auto derived = ServiceObject(process, base, offsets.svc_rva, &primaryCandidate);
    const auto fallback = ServiceObject(process, base, resolved.fallback_svc_rva, &fallbackCandidate);
    if (derived && fallback && derived != fallback) return ServiceResult::ambiguous;
    const auto object = derived ? derived : fallback;
    state.candidate = object ? object : primaryCandidate ? primaryCandidate : fallbackCandidate;
    if (probe && !state.candidate) probe->stage = "object-pointer";
    state.tupleReady = false;
    if (state.object != object) {
        state.object = object;
        state.valueOffset = 0;
    }
    std::array<std::uint32_t, 0x168 / sizeof(std::uint32_t)> snapshot{};
    if (!object) return ServiceResult::pending;
    const auto available = ReadObjectPrefix(process, object, snapshot.data(),
        fullViews ? sizeof(snapshot) : serviceValueEnd + sizeof(serviceOne));
    const auto fields = std::span(snapshot).first(available / sizeof(snapshot[0]));
    if (probe) {
        probe->stage = "object-prefix";
        const auto readTuple = [&](std::uint32_t offset) -> std::optional<ServiceTuple> {
            if (offset % sizeof(std::uint32_t) || offset > available || sizeof(ServiceTuple) > available - offset)
                return std::nullopt;
            ServiceTuple tuple{};
            std::ranges::copy(fields.subspan(offset / sizeof(std::uint32_t), tuple.size()), tuple.begin());
            return tuple;
        };
        probe->current = readTuple(0x10);
        if (offsets.svc_value_off) probe->configured = readTuple(offsets.svc_value_off);
    }
    if (!available || (fullViews && available != sizeof(snapshot))) return ServiceResult::pending;
    if (probe) probe->stage = "default-tuple";
    const auto offset = ValidatedServiceField(process, fields, state.valueOffset ? state.valueOffset : offsets.svc_value_off, fullViews);
    if (!offset)
        return offset.error() == ServiceValueError::ambiguous ? ServiceResult::ambiguous : ServiceResult::pending;
    state.valueOffset = *offset;
    state.tupleReady = true;

    const auto objectRva = derived ? offsets.svc_rva : resolved.fallback_svc_rva;
    const auto defaultAddress = object + *offset;
    const auto readDefault = [&](ServiceTuple& tuple) {
        state.tupleReady = ServiceObject(process, base, objectRva) == object &&
            WritableAddress(process, defaultAddress, sizeof(tuple)) &&
            ReadMemory(process, defaultAddress, tuple.data(), sizeof(tuple)) && IsStableServiceBoolean(tuple);
        if (state.tupleReady && !state.initialTuple) state.initialTuple = tuple;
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
    if (probe) probe->stage = "current-view";
    if (!IsServiceBoolean(currentView) || !WritableAddress(process, object, sizeof(snapshot)))
        return ServiceResult::pending;

    constexpr std::array<std::uint32_t, 4> slots{0x08, 0x50, 0x118, 0x160};
    if (probe) probe->stage = "string-slots";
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
    if (probe) probe->stage = "default-recheck";
    if (!readDefault(tuple)) return ServiceResult::pending;

    if (probe) probe->stage = "synchronize";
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

static std::optional<ClientOffsets> ReadUncensorStatus(
    HANDLE reader, DWORD pid, std::uintptr_t base, const ResolvedOffsets& offsets,
    UncensorReport& report, bool fullViews, const ServiceState* state = nullptr, bool ambiguous = false) {
    BYTE value{};
    if (ReadMemory(reader, base + offsets.offsets.uncensor_rva, &value, sizeof(value)))
        report.defaultValue = value == 0 ? Readback::verified : Readback::mismatch;

    std::array<std::uint32_t, serviceZero.size()> cvar{};
    std::optional<ClientOffsets> verified;
    if (!ambiguous) {
        const auto derived = ServiceObject(reader, base, offsets.offsets.svc_rva);
        const auto fallback = ServiceObject(reader, base, offsets.fallback_svc_rva);
        if (!(derived && fallback && derived != fallback)) {
            const auto object = derived ? derived : fallback;
            auto field = state && state->object == object ? state->valueOffset : 0;
            if (object && !field) {
                std::array<std::uint32_t, 0x160 / sizeof(std::uint32_t)> fields{};
                const auto length = ReadObjectPrefix(reader, object, fields.data(), sizeof(fields));
                const auto snapshot = std::span(fields).first(length / sizeof(fields[0]));
                field = ValidatedServiceField(reader, snapshot, offsets.offsets.svc_value_off, fullViews).value_or(0);
            }
            if (object && field && ReadMemory(reader, object + field, cvar.data(), sizeof(cvar))) {
                report.cvar = cvar == serviceZero ? Readback::verified : Readback::mismatch;
                if (report.cvar == Readback::verified && report.defaultValue == Readback::verified) {
                    verified = offsets.offsets;
                    verified->svc_rva = derived ? offsets.offsets.svc_rva : offsets.fallback_svc_rva;
                    verified->svc_value_off = field;
                }
            }
        }
    }
    report.state = AntiState::checked;
    PinLog("verify pid=%lu default=%d cvar=%d val=%u/%u/%u", pid,
           static_cast<int>(report.defaultValue), static_cast<int>(report.cvar), cvar[0], cvar[1], cvar[2]);
    return verified;
}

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
    if (kind == CK_NONE) return false;
    PinLog("pin exe=%s", Utf8(path).c_str());
    const auto initialAge = AgeMs(created);
    const auto now = GetTickCount64();
    const auto end = initialAge < PATCH_ACTIVE_MS ? now + (PATCH_ACTIVE_MS - initialAge) : now;
    const auto fullEnd = initialAge < fullWriteWindowMs ? now + (fullWriteWindowMs - initialAge) : now;
    const bool verifyOnly = initialAge >= PATCH_ACTIVE_MS;
    const bool forever = kind == CK_FOREVER;
    const bool fullViews = kind == CK_RETAIL || forever;
    constexpr ULONGLONG signatureWaitMs = 2500;
    constexpr ULONGLONG foreverRescanMs = 5000;
    const auto readEnd = verifyOnly ? now + (forever ? signatureWaitMs + foreverRescanMs : standardScanMs) : end;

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

    const auto version = ReadClientVersion(path, kind);
    bool versionMatches = false;
    const auto fallback = OffsetHints(kind, version, versionMatches);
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
    const bool checkConfigured = forever && versionMatches && fallback.sig_rva &&
                                 fallback.uncensor_rva && fallback.svc_rva;
    if (const auto age = AgeMs(created); !checkConfigured && age < 200) {
        if (WaitForSingleObject(reader.get(), 200 - static_cast<DWORD>(age)) != WAIT_TIMEOUT) return false;
    }

    std::expected<ResolvedOffsets, ScanError> scanned = std::unexpected(ScanError::unreadable);
    std::uintptr_t base = 0;
    auto phaseEnd = readEnd;
    const MemoryReader read = [&](auto address, auto bytes) {
        return g_thrRunning && GetTickCount64() < phaseEnd &&
               ReadMemory(reader.get(), address, bytes.data(), bytes.size());
    };
    const auto headers = std::span(fileHeaders).first(headerSize);
    try {
        if (checkConfigured) {
            phaseEnd = std::min(GetTickCount64() + signatureWaitMs, readEnd);
            do {
                if (!g_thrRunning || GetTickCount64() >= phaseEnd) break;
                base = reinterpret_cast<std::uintptr_t>(FindWowModuleBase(reader.get(), pid));
                if (!base) continue;
                // Poll only the signature while the code section is still loading.
                // The decoder must still verify the registration and its destination.
                constexpr std::array<BYTE, 3> expectedSignature{0x0F, 0x94, 0xC3};
                std::array<BYTE, 3> signature{};
                if (!read(base + fallback.sig_rva, std::span(signature)) || signature != expectedSignature)
                    continue;
                scanned = ValidateConfiguredOffsets(read, base, fallback, headers);
                if (scanned || scanned.error() == ScanError::invalid_image || scanned.error() == ScanError::ambiguous)
                    break;
            } while (GetTickCount64() < phaseEnd && WaitForSingleObject(reader.get(), 10) == WAIT_TIMEOUT);
            if (scanned) PinLog("forever configured offsets verified pid=%lu", pid);
            else PinLog("forever configured offsets rejected pid=%lu status=%d", pid, static_cast<int>(scanned.error()));
        }
        if (!scanned) {
            scanned = std::unexpected(ScanError::unreadable);
            const auto scanEnd = readEnd;
            phaseEnd = scanEnd;
            if (forever) PinLog("forever full PE scan pid=%lu", pid);
            unsigned attempts = 0;
            do {
                if (!g_thrRunning) return false;
                if (GetTickCount64() >= phaseEnd) break;
                base = reinterpret_cast<std::uintptr_t>(FindWowModuleBase(reader.get(), pid));
                if (base) {
                    ++attempts;
                    scanned = ScanOffsets(read, base, fallback, headers);
                }
                if (scanned) break;
                if (!ShouldRetryScan(scanned.error(), AgeMs(created))) break;
            } while (GetTickCount64() < scanEnd && WaitForSingleObject(reader.get(), attempts > 3 ? 250 : 25) == WAIT_TIMEOUT);
            if (kind == CK_RETAIL)
                PinLog("retail PE scan pid=%lu attempts=%u age_ms=%llu status=%d", pid, attempts, AgeMs(created),
                       scanned ? -1 : static_cast<int>(scanned.error()));
        }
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
    if (verifyOnly || GetTickCount64() >= end) {
        ReadUncensorStatus(reader.get(), pid, base, *scanned, report, fullViews);
        return false; // Readback updates the status, but this run did not apply a patch.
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
    std::atomic_bool serviceSettled{false};
    bool serviceSynchronized = false;

    ServiceState state;
    std::jthread service;
    auto normalize = [&](std::stop_token stop, ULONGLONG firstWrite) {
        // Catch the service object's first usable values during Forever startup.
        const auto probeStart = GetTickCount64();
        bool probing = fullViews;
        SetThreadPriority(GetCurrentThread(), probing ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_NORMAL);
        bool firstCheck = true;
        std::optional<DWORD> lastRegion;
        ServiceProbe lastProbe;
        unsigned probeLines = 0;
        ULONGLONG synchronizedSince = 0;
        while (!stop.stop_requested() && g_thrRunning && GetTickCount64() < end) {
            const auto previousObject = state.object;
            const auto previousField = state.valueOffset;
            ServiceProbe probe;
            const bool trace = fullViews && !serviceSynchronized && probeLines < 12;
            const bool checkRegion = firstCheck || trace;
            const auto result = NormalizeService(writer.get(), base, *scanned, fullViews, state, trace ? &probe : nullptr);
            const auto checkedAt = AgeMs(created);
            if (trace && (firstCheck || std::string_view(probe.stage) != lastProbe.stage ||
                          probe.current != lastProbe.current || probe.configured != lastProbe.configured ||
                          result == ServiceResult::applied)) {
                const auto currentBefore = probe.current.value_or(ServiceTuple{});
                const auto defaultBefore = probe.configured.value_or(ServiceTuple{});
                PinLog("%s service probe pid=%lu age_ms=%llu stage=%s current_read=%d current=%08X/%u/%u configured_read=%d configured=%08X/%u/%u",
                       forever ? "forever" : "retail", pid, checkedAt, probe.stage, probe.current.has_value(),
                       currentBefore[0], currentBefore[1], currentBefore[2],
                       probe.configured.has_value(), defaultBefore[0], defaultBefore[1], defaultBefore[2]);
                lastProbe = probe;
                ++probeLines;
            }
            if (result == ServiceResult::ambiguous) ambiguousService = true;
            if (firstCheck) {
                firstCheck = false;
                if (!ambiguousService) SetImageReady(pid, created, true);
                PinLog("pin pid=%lu sig=0x%lX default=0x%lX service=0x%lX scan_age_ms=%llu first_write_ms=%llu initial=%u svcptr=0x%llX name=%d tuple=%d",
                       pid, static_cast<unsigned long>(offsets.sig_rva), static_cast<unsigned long>(offsets.uncensor_rva),
                       static_cast<unsigned long>(offsets.svc_rva), elapsed, firstWrite, static_cast<unsigned>(current),
                       static_cast<unsigned long long>(state.candidate), state.object != 0, state.tupleReady);
            }
            if (checkRegion && offsets.region_rva) {
                DWORD region{};
                if (ReadMemory(reader.get(), base + offsets.region_rva, &region, sizeof(region)) && lastRegion != region) {
                    lastRegion = region;
                    PinLog("region probe=%lu pid=%lu age_ms=%llu", region, pid, checkedAt);
                }
            }
            if (ambiguousService) return;
            const auto checkedTick = GetTickCount64();
            if (result != ServiceResult::applied) {
                synchronizedSince = 0;
            } else if (!synchronizedSince || state.object != previousObject || state.valueOffset != previousField) {
                synchronizedSince = checkedTick;
            } else if (checkedTick - synchronizedSince >= serviceSettleMs) {
                UncensorReport settledReport;
                if (ReadUncensorStatus(reader.get(), pid, base, *scanned, settledReport, fullViews, &state)) {
                    serviceSettled = true;
                    return;
                }
                synchronizedSince = 0;
            }
            if (result == ServiceResult::applied && !serviceSynchronized) {
                serviceSynchronized = true;
                PinLog("service synchronized pid=%lu age_ms=%llu zero=%s voff=0x%lX", pid, checkedAt,
                       !fullViews ? "default-only" :
                       !state.zeroString ? "already-zero" : state.allocatedString ? "allocated" : "shared",
                       static_cast<unsigned long>(state.valueOffset));
                if (fullViews && state.initialTuple) {
                    const auto& tuple = *state.initialTuple;
                    PinLog("service initial tuple pid=%lu val=0x%X/%u/%u", pid, tuple[0], tuple[1], tuple[2]);
                }
                LogMsg(L"pid %lu: 反和谐服务对象已同步", pid);
            }
            const auto now = GetTickCount64();
            if (now >= end) break;
            if (probing) {
                const auto probeAge = now - probeStart;
                if (probeAge < serviceProbeMs) {
                    if (TightServiceProbe(probeAge)) SwitchToThread();
                    else if (WaitForSingleObject(writer.get(), 1) != WAIT_TIMEOUT) return;
                    continue;
                }
                probing = false;
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
            }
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
    for (int failures = 0; g_thrRunning && !ambiguousService && !serviceSettled && GetTickCount64() < end;) {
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
    if (serviceSettled) PinLog("anti early stop pid=%lu writes=%u", pid, writes);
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

    const auto verified = ReadUncensorStatus(reader.get(), pid, base, *scanned, report, fullViews, &state, ambiguousService);
    if (fullViews && state.initialTuple && *state.initialTuple != serviceZero &&
        (report.defaultValue == Readback::mismatch || report.cvar == Readback::mismatch)) {
        LogMsg(L"pid %lu: 服务对象首次可读时已非零，最终回读不符，可能已错过启动窗口", pid);
    }
    if ((!finishedWindow && !serviceSettled) || !writes || writerFailed || !verified) return false;
    CacheOffsets(kind, *verified, version);
    return true;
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
    WinHandle cursor;
    DWORD pids[MAX_PROC];
    ULONGLONG starts[MAX_PROC];
    int count = 0;
    ULONGLONG lastRefresh = 0;
    while (g_thrRunning) {
        PrunePinPids();
        const auto now = GetTickCount64();
        if (RefreshWowSnapshot(cursor) || now - lastRefresh >= 1000) {
            count = FindProcessesSnapshot(IsWowName, pids, MAX_PROC, starts);
            lastRefresh = count >= 0 ? now : 0;
        }
        for (int i = 0; i < count; ++i) PinOnce(pids[i], starts[i]);
        Sleep(processPollMs);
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

static bool IsLocaleMetadata(HANDLE process, std::uintptr_t base, std::uintptr_t address) {
    if (!UserPointer(address)) return false;
    MEMORY_BASIC_INFORMATION page{};
    if (!VirtualQueryEx(process, reinterpret_cast<const void*>(address), &page, sizeof(page)) ||
        page.AllocationBase != reinterpret_cast<void*>(base) || page.Type != MEM_IMAGE ||
        page.State != MEM_COMMIT || page.Protect != PAGE_READONLY)
        return false;
    std::array<BYTE, 0x60> metadata{};
    if (!ReadMemory(process, address, metadata.data(), metadata.size()) ||
        LocaleField<DWORD>(metadata, 8) != 0xC3BAA || LocaleField<DWORD>(metadata, 0x5c) != 0x3F85ABB7)
        return false;
    const auto name = LocaleField<std::uintptr_t>(metadata, 0);
    char text[sizeof("Locale")]{};
    return name && ReadMemory(process, name, text, sizeof(text)) && std::memcmp(text, "Locale", sizeof(text)) == 0;
}

static std::vector<std::uintptr_t> FindLocaleAnchors(HANDLE process, std::uintptr_t base, ULONGLONG deadline) {
    std::uintptr_t meta{};
    std::vector<std::uintptr_t> anchors;
    if (g_localeAnchorRva) {
        const auto anchor = base + g_localeAnchorRva;
        MEMORY_BASIC_INFORMATION page{};
        if (VirtualQueryEx(process, reinterpret_cast<const void*>(anchor), &page, sizeof(page)) &&
            page.AllocationBase == reinterpret_cast<void*>(base) && page.Type == MEM_IMAGE &&
            WritableAddress(process, anchor, sizeof(meta)) &&
            ReadMemory(process, anchor, &meta, sizeof(meta)) && IsLocaleMetadata(process, base, meta)) {
            anchors.push_back(anchor);
            return anchors;
        }
    }

    // Calibrate a stale or missing hint within the mapped image. If any read
    // prevents confirming a unique metadata record, the heap scan remains available.
    constexpr std::size_t chunkSize = 1024 * 1024;
    std::vector<BYTE> buffer(chunkSize + sizeof(std::uintptr_t));
    const auto walk = [&](bool writable, auto visit) {
        for (auto address = base; g_thrRunning && GetTickCount64() < deadline;) {
            MEMORY_BASIC_INFORMATION page{};
            if (!VirtualQueryEx(process, reinterpret_cast<const void*>(address), &page, sizeof(page)))
                return false;
            if (page.AllocationBase != reinterpret_cast<void*>(base)) return true;
            const auto begin = reinterpret_cast<std::uintptr_t>(page.BaseAddress);
            const auto end = begin + page.RegionSize;
            if (end <= address) return false;
            const bool eligible = writable ? PrivateWritablePage(page.Protect) : page.Protect == PAGE_READONLY;
            if (page.State == MEM_COMMIT && page.Type == MEM_IMAGE && eligible) {
                for (auto cursor = begin; cursor < end; cursor += chunkSize) {
                    if (!g_thrRunning || GetTickCount64() >= deadline) return false;
                    const auto block = std::span(buffer).first(std::min<std::size_t>(chunkSize, end - cursor));
                    if (!ReadMemory(process, cursor, block.data(), block.size()) || !visit(cursor, block)) return false;
                }
            }
            address = end;
        }
        return false;
    };
    meta = 0;
    if (!walk(false, [&](auto start, auto bytes) {
        for (std::size_t off = 0; off < chunkSize && off + 12 <= bytes.size(); off += sizeof(std::uintptr_t)) {
            if (LocaleField<DWORD>(bytes, off + 8) != 0xC3BAA || !IsLocaleMetadata(process, base, start + off))
                continue;
            if (meta) return false;
            meta = start + off;
        }
        return true;
    }) || !meta) return {};
    if (!walk(true, [&](auto start, auto bytes) {
        for (std::size_t off = 0; off < chunkSize && off + sizeof(meta) <= bytes.size(); off += sizeof(meta)) {
            if (LocaleField<std::uintptr_t>(bytes, off) != meta) continue;
            if (anchors.size() == 16) return false;
            anchors.push_back(start + off);
        }
        return true;
    })) return {};
    return anchors;
}

static LocalePlan FindAnchoredLocalePlan(HANDLE process, std::span<const std::uintptr_t> roots, ULONGLONG deadline) {
    LocalePlan plan;
    std::array<std::uintptr_t, 64> nodes{};
    if (roots.size() > nodes.size()) return {};
    std::ranges::copy(roots, nodes.begin());
    std::size_t count = roots.size();
    for (std::size_t i = 0; i < count && g_thrRunning && GetTickCount64() < deadline; ++i) {
        std::array<BYTE, 4096> buffer{};
        const auto address = nodes[i];
        const auto bytes = std::span(buffer).first(ReadObjectPrefix(process, address, buffer.data(), buffer.size()));
        for (std::size_t offset = 0; offset + localeDescriptorSize <= bytes.size(); offset += alignof(DWORD)) {
            if (bytes[offset + 2] != 0x40 || bytes[offset + 3] != 0x3f) continue;
            const auto match = ReadLocaleDescriptor(process, bytes.subspan(offset));
            if (!match || std::ranges::find(plan.parsed, match->first, &LocaleCandidate::entry) != plan.parsed.end())
                continue;
            if (plan.parsed.size() == nodes.size()) return {};
            plan.parsed.push_back({match->first, address + offset, address, bytes.size(), LocaleLayout::descriptor});
        }
        if (i >= roots.size()) continue;
        const auto prefix = bytes.first(std::min<std::size_t>(bytes.size(), 1024));
        for (std::size_t offset = 0; offset + sizeof(std::uintptr_t) <= prefix.size() && count < nodes.size();
             offset += sizeof(std::uintptr_t)) {
            const auto child = LocaleField<std::uintptr_t>(prefix, offset);
            const auto visited = std::span(nodes).first(count);
            if (UserPointer(child) && std::ranges::find(visited, child) == visited.end()) nodes[count++] = child;
        }
    }
    return plan;
}

static std::expected<LocalePlan, LocaleResult> FindLocalePlan(
    HANDLE process, ULONGLONG deadline, std::span<const std::uintptr_t> centers = {}, std::span<BYTE> focusBuffer = {},
    const std::atomic_bool* anchored = nullptr) {
    const auto active = [&] { return g_thrRunning && (!anchored || !*anchored) && GetTickCount64() < deadline; };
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
            if (!active()) return std::unexpected(LocaleResult::stopped);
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
                while (active() && !excessiveMatches && !allocationFailed) {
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
        active())
        scan(std::nullopt);
    if (excessiveMatches) return std::unexpected(LocaleResult::ambiguous);
    if (!active()) return std::unexpected(LocaleResult::stopped);
    if (allocationFailed || (readFailed && plan.parsed.empty() && plan.raw.empty()))
        return std::unexpected(LocaleResult::unreadable);
    return plan;
}

struct FullScanJob { DWORD pid; ULONGLONG start; DWORD target; bool verifyOnly; };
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

static LocaleResult VerifyLocalePlan(HANDLE reader, const FullScanJob& job, const LocalePlan& plan, ULONGLONG deadline) {
    bool readMismatch = false;
    for (const auto& candidate : plan.parsed) {
        if (!g_thrRunning || GetTickCount64() >= deadline) break;
        const auto current = ReadLocaleCandidate(reader, candidate);
        if (!current) continue;
        if (*current == job.target) return LocaleResult::applied;
        readMismatch = true;
    }
    return readMismatch ? LocaleResult::readback_mismatch : LocaleResult::readback_unreadable;
}

static void RecordLocaleResult(LocaleTarget& target, LocaleResult result, bool verifyOnly = false) {
    if (verifyOnly && result == LocaleResult::readback_mismatch) {
        if (target.lastResult != LocaleResult::pending && target.lastResult != LocaleResult::no_match &&
            target.lastResult != LocaleResult::stopped) return;
        result = LocaleResult::missed_window;
    }
    if (result == target.lastResult || target.parsedDone) return;
    switch (result) {
    case LocaleResult::no_match: LogMsg(L"pid %lu: 尚未找到载入界面运行时表", target.pid); break;
    case LocaleResult::ambiguous: LogMsg(L"pid %lu: 载入界面候选过多，已停止处理", target.pid); break;
    case LocaleResult::unreadable: LogMsg(L"pid %lu: 无法读取或复核载入界面候选", target.pid); break;
    case LocaleResult::write_error: LogMsg(L"pid %lu: 载入界面写入失败", target.pid); break;
    case LocaleResult::readback_unreadable: LogMsg(L"pid %lu: 载入界面写入后未读回", target.pid); break;
    case LocaleResult::readback_mismatch: LogMsg(L"pid %lu: 载入界面回读值不符", target.pid); break;
    case LocaleResult::missed_window: LogMsg(L"pid %lu: 载入界面处理窗口已过，只读回查与目标不符", target.pid); break;
    case LocaleResult::applied: LogMsg(L"pid %lu: 载入界面运行时表已验证", target.pid); break;
    default: break;
    }
    if (result == LocaleResult::no_match || result == LocaleResult::stopped) {
        if (target.lastResult != LocaleResult::pending) return;
    }
    target.lastResult = result;
    target.parsedDone = !verifyOnly && result == LocaleResult::applied;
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
    if (job->verifyOnly || age < PATCH_ACTIVE_MS) {
        const auto budget = job->verifyOnly ? 5000 : PATCH_ACTIVE_MS - age;
        const auto deadline = GetTickCount64() + budget;
        const WinHandle reader(OpenProcess(readAccess, FALSE, job->pid));
        if (reader && StartTime(reader.get()) == job->start) {
            try {
                std::atomic_bool anchored{false};
                std::mutex apply;
                const auto scanAnchor = [&] {
                    try {
                        const auto base = reinterpret_cast<std::uintptr_t>(FindWowModuleBase(reader.get(), job->pid));
                        if (!base) return;
                        const auto probeEnd = deadline;
                        // The metadata pointer is populated during DB2 startup.
                        const auto probeAge = AgeMs(job->start);
                        if (probeAge < 700 &&
                            WaitForSingleObject(reader.get(), static_cast<DWORD>(700 - probeAge)) != WAIT_TIMEOUT)
                            return;
                        std::vector<std::uintptr_t> roots;
                        while (g_thrRunning && !anchored && GetTickCount64() < probeEnd) {
                            roots = FindLocaleAnchors(reader.get(), base, probeEnd);
                            if (!roots.empty()) break;
                            if (WaitForSingleObject(reader.get(), 250) != WAIT_TIMEOUT) return;
                        }
                        if (roots.empty()) return;
                        while (g_thrRunning && !anchored && GetTickCount64() < probeEnd) {
                            const auto plan = FindAnchoredLocalePlan(reader.get(), roots, probeEnd);
                            if (!plan.parsed.empty()) {
                                const std::lock_guard lock(apply);
                                if (anchored) return;
                                const auto status = job->verifyOnly ? VerifyLocalePlan(reader.get(), *job, plan, deadline) :
                                                                    ApplyLocalePlan(*job, plan, deadline);
                                if (status == LocaleResult::applied) {
                                    anchored = true;
                                    PinLog("locale anchor verified pid=%lu", job->pid);
                                    return;
                                }
                            }
                            if (WaitForSingleObject(reader.get(), 25) != WAIT_TIMEOUT) return;
                        }
                    } catch (const std::exception&) {
                        // The regular heap scan remains the fallback.
                    }
                };
                std::jthread anchor;
                try {
                    anchor = std::jthread(scanAnchor);
                } catch (const std::system_error&) {
                    PinLog("locale anchor worker unavailable pid=%lu", job->pid);
                }
                auto plan = FindLocalePlan(reader.get(), deadline, {}, {}, &anchored);
                {
                    const std::lock_guard lock(apply);
                    if (anchored) {
                        result = LocaleResult::applied;
                    } else if (!plan) {
                        result = plan.error();
                    } else if (job->verifyOnly) {
                        result = VerifyLocalePlan(reader.get(), *job, *plan, deadline);
                    } else {
                        result = ApplyLocalePlan(*job, *plan, deadline);
                        if (result != LocaleResult::applied && result != LocaleResult::stopped) {
                            std::ranges::sort(plan->raw, {}, &LocaleCandidate::entry);
                            focus.count = std::min(focus.centers.size(), plan->raw.size());
                            for (std::size_t i = 0; i < focus.count; ++i) focus.centers[i] = plan->raw[i].entry;
                        }
                    }
                    if (result == LocaleResult::applied) anchored = true;
                }
                if (anchor.joinable()) anchor.join();
                if (anchored) {
                    result = LocaleResult::applied;
                    focus.count = 0;
                }
            } catch (const std::exception&) {
                result = LocaleResult::unreadable;
            }
        } else {
            result = LocaleResult::unreadable;
        }
    }
    if (job->verifyOnly && (result == LocaleResult::no_match || result == LocaleResult::unreadable ||
                            result == LocaleResult::stopped))
        result = LocaleResult::readback_unreadable;
    const std::lock_guard lock(g_patchCS);
    g_fullScanBusy = false;
    for (auto& target : std::span(g_targets).first(g_targetCount)) {
        if (target.pid != job->pid || target.startTime != job->start) continue;
        RecordLocaleResult(target, result, job->verifyOnly);
        if (job->verifyOnly) target.probeFinished = true;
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
    // Spend the active write window on newly launched clients first.
    for (const bool verifyOnly : {false, true}) {
        for (int offset = 0; offset < g_targetCount; ++offset) {
            const int i = (g_scanTurn + offset) % g_targetCount;
            auto& target = g_targets[i];
            const auto expired = AgeMs(target.startTime) >= PATCH_ACTIVE_MS;
            if (expired != verifyOnly || target.parsedDone || target.focusActive || target.probeFinished) continue;
            if (!verifyOnly && (target.lastResult == LocaleResult::ambiguous ||
                (target.lastScan && now - target.lastScan < 1000) || !ImageReady(target.pid, target.startTime)))
                continue;
            auto job = std::unique_ptr<FullScanJob>(new (std::nothrow) FullScanJob{
                target.pid, target.startTime, static_cast<DWORD>(target.target), verifyOnly});
            if (!job || !StartWorker(FullScanThread, job.get())) continue;
            job.release();
            target.lastScan = now;
            g_fullScanBusy = true;
            g_scanTurn = (i + 1) % g_targetCount;
            return;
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
        LogMsg(L"检测到游戏进程 (PID %lu)", pid);
        g_targets[g_targetCount++] = {pid, start, TargetForProcess(start)};
    }

    ScheduleLocaleScan();
}

static std::optional<bool> AutoExitReady() {
    const std::unique_lock patchLock(g_patchCS, std::try_to_lock);
    if (!patchLock) return std::nullopt;
    const std::unique_lock pinLock(g_pinCS, std::try_to_lock);
    if (!pinLock) return std::nullopt;

    const bool hasApplied = std::ranges::any_of(std::span(g_pinPids).first(g_pinN),
                                               [](const auto& pin) { return pin.applied; });
    if (!hasApplied && std::ranges::none_of(std::span(g_targets).first(g_targetCount),
                                           [](const auto& target) { return target.parsedDone; }))
        return false;

    // Take a fresh snapshot so a newly launched client can keep the app open.
    std::array<DWORD, MAX_PROC + 1> pids{};
    std::array<ULONGLONG, MAX_PROC + 1> starts{};
    const int count = FindProcessesSnapshot(IsWowName, pids.data(), static_cast<int>(pids.size()), starts.data());
    if (count < 0) return std::nullopt;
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
    if (g_iniWriter.readable) {
        const auto enabled = GetPrivateProfileIntW(L"settings", L"exit_after_game", 2, g_iniCachePath.c_str());
        if (enabled <= 1) return enabled == 1;
    }
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, SETTINGS_KEY, AUTO_EXIT_VALUE, RRF_RT_REG_DWORD,
                       nullptr, &value, &size) == ERROR_SUCCESS && value == 1;
}

static bool SaveAutoExit(bool enabled) {
    const std::lock_guard lock(g_offsetsMutex);
    g_iniWriter.pendingExit = enabled;
    return g_iniWriter.save(g_iniCachePath, APP_VER, [](const wchar_t*) { return true; });
}

static void TrayShow(void) {
    if (!g_inTray) g_inTray = Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
}

static void TrayHide(void) {
    if (g_inTray) Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_inTray = false;
}

static void UpdateTrayStatus(const wchar_t* status) {
    wchar_t tip[std::size(g_nid.szTip)];
    _snwprintf_s(tip, std::size(tip), _TRUNCATE, L"CN-WoW Patcher " APP_VER L"-cpp - %ls", status);
    if (wcscmp(g_nid.szTip, tip) == 0) return;
    wcscpy(g_nid.szTip, tip);
    if (g_inTray) Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

static LRESULT WINAPI OnCtlColor(HWND hwnd, HDC hdc, HWND child, int) {
    int id = GetDlgCtrlID(child);
    SetBkMode(hdc, TRANSPARENT);
    if (id == IDC_STATUS_LBL || id == IDC_ADMIN_HINT || id == IDC_TOP_LBL) {
        if (id == IDC_ADMIN_HINT) SetTextColor(hdc, COL_ORANGE);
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
static COLORREF g_statusColor = COL_GRAY;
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
static COLORREF BuildClientStatus(wchar_t* out, std::size_t cap, bool& requiresAdmin) {
    DWORD livePids[MAX_PROC];
    ULONGLONG liveStarts[MAX_PROC];
    const int liveCount = FindProcesses(IsWowName, livePids, MAX_PROC, liveStarts);
    std::array<PinRecord, MAX_PROC> live{};
    std::array<std::pair<DWORD, ULONGLONG>, MAX_PROC> identities{};
    std::size_t count = 0;
    PinRecord client{};
    std::optional<LocaleTarget> locale;
    {
        const std::lock_guard patchLock(g_patchCS);
        const std::lock_guard pinLock(g_pinCS);
        for (const auto& pin : std::span(g_pinPids).first(g_pinN)) {
            for (int i = 0; i < liveCount; ++i) {
                if (pin.pid != livePids[i] || pin.start != liveStarts[i]) continue;
                requiresAdmin |= pin.report.state == AntiState::access_failed && pin.report.error == ERROR_ACCESS_DENIED;
                live[count++] = pin;
                break;
            }
        }
        const auto clients = std::span(live).first(count);
        std::ranges::sort(clients, std::greater<>{}, [](const auto& pin) { return std::pair{pin.start, pin.pid}; });
        for (std::size_t i = 0; i < count; ++i) identities[i] = {live[i].pid, live[i].start};

        static decltype(identities) previous{};
        static ULONGLONG cycleStart = 0;
        const auto now = GetTickCount64();
        if (previous != identities) {
            previous = identities;
            cycleStart = now;
        }
        if (count == 0) {
            wcscpy(out, liveCount != 0 ? L"游戏运行中" : L"等待游戏启动…");
            return COL_GRAY;
        }
        client = live[((now - cycleStart) / 5000) % count];
        const auto targets = std::span(g_targets).first(g_targetCount);
        const auto target = std::ranges::find_if(targets, [&](const auto& item) {
            return item.pid == client.pid && item.startTime == client.start;
        });
        if (target != targets.end()) locale = *target;
    }

    wchar_t ui[64]{};
    const wchar_t* anti = L"";
    bool verified = false, issue = false;
    bool pending = client.running;
    if (locale) {
        const wchar_t* status = L"";
        const bool probing = !locale->probeFinished && !locale->parsedDone &&
                             AgeMs(client.start) >= PATCH_ACTIVE_MS;
        const auto result = probing ? LocaleResult::pending : locale->lastResult;
        switch (result) {
        case LocaleResult::applied:
            swprintf(ui, std::size(ui), locale->parsedDone ? L" · 界面√ %d.0" : L" · 界面只读回查 %d.0",
                     locale->target + 1);
            verified = locale->parsedDone;
            break;
        case LocaleResult::write_error: status = L"界面写入失败"; break;
        case LocaleResult::readback_unreadable: status = L"界面未读回"; break;
        case LocaleResult::readback_mismatch: status = L"界面值不对"; break;
        case LocaleResult::missed_window: status = L"界面已过处理时限"; break;
        case LocaleResult::unreadable: status = L"界面候选无法复核"; break;
        case LocaleResult::ambiguous: status = L"界面匹配有歧义"; break;
        default:
            status = L"界面检测中…";
            pending = true;
            break;
        }
        if (*status) {
            issue = result != LocaleResult::pending && result != LocaleResult::no_match &&
                    result != LocaleResult::stopped;
            swprintf(ui, std::size(ui), L" · %ls", status);
        }
    }
    if (!client.running || client.report.state == AntiState::access_failed) {
        const auto& report = client.report;
        switch (report.state) {
        case AntiState::non_cn: anti = L" · 非国服"; break;
        case AntiState::unsupported: anti = L" · 反和谐未适配"; issue = true; break;
        case AntiState::access_failed:
            anti = report.error == ERROR_ACCESS_DENIED ?
                L" · 反和谐无法访问（需管理员）" : L" · 反和谐无法访问";
            issue = true;
            break;
        case AntiState::checked: {
            const int checks = (report.defaultValue == Readback::verified) + (report.cvar == Readback::verified);
            verified |= client.applied && checks == 2;
            issue |= checks < 2;
            if (checks == 2) anti = client.applied ? L" · 反和谐回读√" : L" · 反和谐已回读，未确认本轮生效";
            else if (checks == 1) anti = L" · 反和谐部分验证";
            else if (report.defaultValue == Readback::mismatch || report.cvar == Readback::mismatch)
                anti = L" · 反和谐值不对";
            else anti = L" · 反和谐未读回";
            break;
        }
        }
    }
    const auto* meta = MetaForKind(client.kind);
    const auto label = meta ? meta->label : L"客户端";
    if (count > 1) swprintf(out, cap, L"%ls (PID %lu)%ls%ls", label, client.pid, ui, anti);
    else swprintf(out, cap, L"%ls%ls%ls", label, ui, anti);
    return issue ? COL_ORANGE : verified && !pending ? COL_GREEN : COL_GRAY;
}

static void UpdateUI(void) {
    if (!g_hwnd) return;
    wchar_t status[256]{};
    bool requiresAdmin = false;
    const auto color = BuildClientStatus(status, std::size(status), requiresAdmin);
    SetTextIfChanged(g_lblStatus, status);
    SetDot(g_dotStatus, &g_statusColor, color);
    UpdateTrayStatus(status);

    SetTextIfChanged(g_lblAdminHint, requiresAdmin ? L"请以管理员身份重新运行补丁器" :
                     !g_iniWriter.readable ? L"配置无法读取，解除占用后请重启补丁器" :
                     !g_iniCacheWritable ? L"AppData 配置缓存不可写" : L"");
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
    wchar_t text[64 * 162 + 1]{};
    {
        const std::lock_guard lock(g_logCS);
        g_logRefreshPending = false;
        auto* line = text;
        for (int i = 0; i < g_logCount; ++i) {
            const auto* message = g_logBuf[(g_logStart + i) % 64];
            line = std::copy_n(message, wcslen(message), line);
            *line++ = L'\r';
            *line++ = L'\n';
        }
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
    const HWND log = CreateWindowExW(0, L"CNWoWPatcherLog", L"CN-WoW Patcher · Log",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 675, 525, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!log) return;
    SetDarkTitle(log);
    RECT cr; GetClientRect(log, &cr);
    g_logEdit = CreateWindowExW(0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL,
        0, 0, cr.right, cr.bottom, log, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_logEdit) {
        DestroyWindow(log);
        return;
    }
    SendMessageW(g_logEdit, WM_SETFONT, (WPARAM)g_fontMono.get(), TRUE);
    if (const auto theme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        using SetTheme = HRESULT (WINAPI*)(HWND, LPCWSTR, LPCWSTR);
        if (const auto set = reinterpret_cast<SetTheme>(GetProcAddress(theme, "SetWindowTheme")))
            set(g_logEdit, L"DarkMode_Explorer", nullptr);
        FreeLibrary(theme);
    }

    RECT r; GetWindowRect(g_hwnd, &r);
    SetWindowPos(log, NULL, r.right + 8, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(log, SW_SHOW);

    {
        const std::lock_guard lock(g_logCS);
        g_hwndLog = log;
        g_logOpen = TRUE;
    }
    LogMsg(L"秘籍生效！Log 模式开启");
}

static void RefreshLog(void) {
    if (!g_logEdit) return;
    LoadLogText();
    const auto end = GetWindowTextLengthW(g_logEdit);
    SendMessageW(g_logEdit, EM_SETSEL, end, end);
    SendMessageW(g_logEdit, EM_SCROLLCARET, 0, 0);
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

static LRESULT CALLBACK FwdProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    WNDPROC old = (WNDPROC)GetPropW(h, L"OLDPROC");
    if (h == g_chkChaos && (m == WM_RBUTTONUP || m == WM_CONTEXTMENU)) {
        ShowChaosMenu(h);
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

static constexpr const wchar_t* expansionNames[] = {
    L"经典旧世", L"燃烧的远征", L"巫妖王之怒", L"大地的裂变",
    L"熊猫人之谜", L"德拉诺之王", L"军团再临", L"争霸艾泽拉斯",
    L"暗影国度", L"巨龙时代", L"地心之战", L"至暗之夜",
};

static void UpdateChaosLabel(void) {
    const int fixed = ChaosChecked() ? g_chaosFixed.load() : 0;
    if (fixed >= 1 && fixed <= static_cast<int>(std::size(expansionNames))) {
        wchar_t label[40]{};
        swprintf(label, std::size(label), L"%ls（%d.0）", expansionNames[fixed - 1], fixed);
        SetWindowTextW(g_chkChaos, label);
    } else {
        SetWindowTextW(g_chkChaos, L"混乱模式");
    }
    if (g_chaosTip) SendMessageW(g_chaosTip, TTM_POP, 0, 0);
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
        wchar_t label[40]{};
        swprintf(label, std::size(label), L"%ls（%d.0）", expansionNames[n - 1], n);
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
static void OpenBattleNet(void) {
    wchar_t path[1024]{};
    const auto launch = [](const wchar_t* target) {
        return reinterpret_cast<INT_PTR>(ShellExecuteW(g_hwnd, L"open", target, nullptr, nullptr, SW_SHOWNORMAL)) > 32;
    };
    if (FindBattleNetPath(path, std::size(path)) && launch(path)) {
        LogMsg(L"已打开战网");
        return;
    }
    HKEY command = nullptr;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, L"battlenet\\shell\\open\\command", 0, KEY_READ, &command) == ERROR_SUCCESS) {
        const RegistryKey protocol(command);
        if (launch(L"battlenet://")) {
            LogMsg(L"已通过 battlenet:// 打开战网");
            return;
        }
    }
    LogMsg(L"未找到战网，请从开始菜单手动启动");
}

static void PaintCapsule(HDC dc, RECT rect, COLORREF color, COLORREF background) {
    const GdiObject<HBRUSH> brush(CreateSolidBrush(color));
    const auto fill = [&](HDC target, RECT bounds) {
        const auto oldBrush = SelectObject(target, brush.get());
        const auto oldPen = SelectObject(target, GetStockObject(NULL_PEN));
        const auto radius = std::min(bounds.right - bounds.left, bounds.bottom - bounds.top);
        RoundRect(target, bounds.left, bounds.top, bounds.right, bounds.bottom, radius, radius);
        SelectObject(target, oldPen);
        SelectObject(target, oldBrush);
    };
    constexpr int scale = 4;
    const auto width = rect.right - rect.left;
    const auto height = rect.bottom - rect.top;
    const HDC buffer = CreateCompatibleDC(dc);
    const GdiObject<HBITMAP> bitmap(buffer ? CreateCompatibleBitmap(dc, width * scale, height * scale) : nullptr);
    if (bitmap) {
        const auto previous = SelectObject(buffer, bitmap.get());
        RECT source{0, 0, width * scale, height * scale};
        const GdiObject<HBRUSH> backdrop(CreateSolidBrush(background));
        FillRect(buffer, &source, backdrop.get());
        fill(buffer, source);
        const int mode = SetStretchBltMode(dc, HALFTONE);
        POINT origin{};
        SetBrushOrgEx(dc, 0, 0, &origin);
        StretchBlt(dc, rect.left, rect.top, width, height, buffer, 0, 0, source.right, source.bottom, SRCCOPY);
        SetBrushOrgEx(dc, origin.x, origin.y, nullptr);
        SetStretchBltMode(dc, mode);
        SelectObject(buffer, previous);
    } else {
        const GdiObject<HBRUSH> backdrop(CreateSolidBrush(background));
        FillRect(dc, &rect, backdrop.get());
        fill(dc, rect);
    }
    if (buffer) DeleteDC(buffer);
}

static void PaintChaosIcon(HDC dc, LONG x, LONG y, COLORREF color) {
    const GdiObject<HPEN> pen(CreatePen(PS_SOLID, 2, color));
    const auto oldPen = SelectObject(dc, pen.get());
    const POINT upper[] = {{x, y + 3}, {x + 6, y + 3}, {x + 13, y + 13}, {x + 19, y + 13}};
    const POINT lower[] = {{x, y + 13}, {x + 6, y + 13}, {x + 13, y + 3}, {x + 19, y + 3}};
    const POINT headTop[] = {{x + 16, y}, {x + 19, y + 3}, {x + 16, y + 6}};
    const POINT headBottom[] = {{x + 16, y + 10}, {x + 19, y + 13}, {x + 16, y + 16}};
    for (const auto points : {std::span<const POINT>(upper), std::span<const POINT>(lower),
                              std::span<const POINT>(headTop), std::span<const POINT>(headBottom)})
        Polyline(dc, points.data(), static_cast<int>(points.size()));
    SelectObject(dc, oldPen);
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
        PaintCapsule(dc, {x, y, x + 16, y + 30}, color, background);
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


        CreateWindowExW(0, L"STATIC", L"游戏请从战网启动",
            WS_CHILD | WS_VISIBLE | SS_CENTER, 0, 21, W, 30, hwnd, (HMENU)IDC_TOP_LBL, NULL, NULL);
        HWND topLbl = GetDlgItem(hwnd, IDC_TOP_LBL);
        SendMessageW(topLbl, WM_SETFONT, (WPARAM)g_fontSmall.get(), TRUE);


        int bx = (W - 600) / 2;
        if (bx < 10) bx = 10;
        g_btnStart = CreateWindowExW(0, L"BUTTON", L"▶  打开战网",
            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, bx, 76, 600, 69, hwnd, (HMENU)IDC_START_BTN, NULL, NULL);
        SendMessageW(g_btnStart, WM_SETFONT, (WPARAM)g_fontTitle.get(), TRUE);
        SetClassLongPtrW(g_btnStart, GCLP_HCURSOR, (LONG_PTR)LoadCursorW(NULL, IDC_HAND));


        g_dotStatus = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
            bx, 169, 18, 18, hwnd, (HMENU)IDC_STATUS_DOT, NULL, NULL);
        g_lblStatus = CreateWindowExW(0, L"STATIC", L"等待游戏启动…", WS_CHILD | WS_VISIBLE,
            bx + 30, 163, 570, 30, hwnd, (HMENU)IDC_STATUS_LBL, NULL, NULL);
        SendMessageW(g_lblStatus, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);


        constexpr int chaosWidth = 300;
        g_chkChaos = CreateWindowExW(0, L"BUTTON", L"混乱模式",
            WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
            bx + 600 - chaosWidth, 213, chaosWidth, 33, hwnd, (HMENU)IDC_CHAOS, nullptr, nullptr);
        SendMessageW(g_chkChaos, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);
        Subclass(g_chkChaos);
        g_chaosTip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd, nullptr, nullptr, nullptr);
        if (g_chaosTip) {
            TOOLINFOW tool{};
            tool.cbSize = sizeof(tool);
            tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            tool.hwnd = hwnd;
            tool.uId = reinterpret_cast<UINT_PTR>(g_chkChaos);
            tool.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(g_chaosTip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
            SendMessageW(g_chaosTip, TTM_SETMAXTIPWIDTH, 0, 320);
        }
        Subclass(g_btnStart);


        g_lblAdminHint = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
            bx, 256, 600, 26, hwnd, (HMENU)IDC_ADMIN_HINT, NULL, NULL);
        SendMessageW(g_lblAdminHint, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);

        g_autoExit = LoadAutoExit();
        PinLog("auto exit: enabled=%d", g_autoExit);
        const HWND autoExit = CreateWindowExW(0, L"BUTTON", L"游戏正常运行 2 分钟后退出",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            bx, 301, 320, 36, hwnd, (HMENU)IDC_AUTO_EXIT, nullptr, nullptr);
        SendMessageW(autoExit, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);
        SendMessageW(autoExit, BM_SETCHECK, g_autoExit ? BST_CHECKED : BST_UNCHECKED, 0);

        const HWND exitButton = CreateWindowExW(0, L"BUTTON", L"彻底退出",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            bx + 600 - 120, 301, 120, 36, hwnd, (HMENU)IDC_EXIT_BTN, nullptr, nullptr);
        SendMessageW(exitButton, WM_SETFONT, (WPARAM)g_fontUI.get(), TRUE);

        memset(&g_nid, 0, sizeof(g_nid));
        g_nid.cbSize = sizeof(g_nid);
        g_nid.hWnd = hwnd;
        g_nid.uID = 1;
        g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        g_nid.uCallbackMessage = WM_TRAYICON;
        g_nid.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
        wcscpy(g_nid.szTip, L"CN-WoW Patcher   " APP_VER L"-cpp   Author: " APP_AUTH);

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
            const auto track = on ? COL_ACCENT : COL_GRAY;
            PaintCapsule(di->hDC, {r.left, top, r.left + 34, top + 18}, track, COL_BG);
            const auto thumb = r.left + (on ? 18 : 2);
            PaintCapsule(di->hDC, {thumb, top + 2, thumb + 14, top + 16}, COL_TEXT, track);
            PaintChaosIcon(di->hDC, r.left + 44, top + 1, on && g_chaosFixed > 0 ? COL_GOLD : COL_TEXT);
            r.left += 73;
            SetBkMode(di->hDC, TRANSPARENT);
            SetTextColor(di->hDC, COL_TEXT);
            wchar_t text[40]{};
            GetWindowTextW(di->hwndItem, text, static_cast<int>(std::size(text)));
            DrawTextW(di->hDC, text, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            if (di->itemState & ODS_FOCUS) DrawFocusRect(di->hDC, &di->rcItem);
            return TRUE;
        }
        if (di->CtlType == ODT_STATIC && di->CtlID == IDC_STATUS_DOT) {
            PaintCapsule(di->hDC, di->rcItem, g_statusColor, COL_BG);
            return TRUE;
        }
        break;
    }
    case WM_NOTIFY: {
        auto* notice = reinterpret_cast<NMHDR*>(lp);
        if (notice->hwndFrom == g_chaosTip && notice->code == TTN_GETDISPINFOW) {
            auto* tip = reinterpret_cast<NMTTDISPINFOW*>(lp);
            const auto* text = !ChaosChecked() ? L"已关闭 · 仅正式服。右击可选择固定版本" :
                g_chaosFixed == 3 ? L"仅正式服。3.0 界面存在已知问题" : L"仅正式服。右击可选择固定版本";
            wcscpy(tip->szText, text);
            return 0;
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
            if (IsWindowVisible(hwnd)) {
                if (returning || pulsing || wasPulsing) InvalidateRect(g_btnStart, nullptr, FALSE);
                POINT mouse{};
                RECT window{};
                const bool hovered = GetCursorPos(&mouse) && GetWindowRect(hwnd, &window) && PtInRect(&window, mouse);
                if (hovered != (IsWindowVisible(g_chkChaos) != FALSE)) {
                    if (!hovered && g_chaosTip) SendMessageW(g_chaosTip, TTM_POP, 0, 0);
                    ShowWindow(g_chkChaos, hovered ? SW_SHOWNA : SW_HIDE);
                }
            }
            wasPulsing = pulsing;
            return 0;
        }
        const bool autoExit = g_autoExit && !g_autoExitCancelled;
        const auto ready = (g_slideWaiting || autoExit) ? AutoExitReady() : std::nullopt;
        if (g_slideWaiting && ready == true) {
            g_slideWaiting = false;
            g_slideCloseAt = now + SLIDE_CLOSE_MS;
        }
        if (g_slideCloseAt && now < g_slideCloseAt) {
            wchar_t label[32]{};
            swprintf(label, std::size(label), L"%llu 秒后关闭", (g_slideCloseAt - now + 999) / 1000);
            SetTextIfChanged(g_btnStart, label);
        }
        static ULONGLONG autoExitAt = 0;
        const auto nextAutoExitAt = UpdateAutoExitDeadline(autoExitAt, now, AUTO_EXIT_DELAY_MS,
                                                           autoExit && !SlideArmed() && !g_slideDragging, ready);
        if (nextAutoExitAt != autoExitAt)
            PinLog(nextAutoExitAt ? "auto exit: countdown started (120 seconds)" : "auto exit: countdown reset");
        autoExitAt = nextAutoExitAt;
        if ((g_slideCloseAt && now >= g_slideCloseAt) || (ready == true && autoExitAt && now >= autoExitAt)) {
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
        mmi->ptMinTrackSize.x = 700; mmi->ptMinTrackSize.y = 400;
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
    case WM_DESTROY: {
        const std::lock_guard lock(g_logCS);
        g_logOpen = FALSE;
        g_logRefreshPending = false;
        g_hwndLog = NULL;
        g_logEdit = NULL;
        return 0;
    }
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
    wchar_t self[1200]{};
    const auto selfLength = GetModuleFileNameW(nullptr, self, std::size(self));
    PinLog("session start pid=%lu ver=%s module=%s", GetCurrentProcessId(), Utf8(APP_VER L"-cpp").c_str(),
           selfLength && selfLength < std::size(self) ? Utf8(self).c_str() : "?");

    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        BOOL (WINAPI *sda)(void*) = (BOOL(WINAPI*)(void*))(void*)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
        if (sda) sda((void*)-4);
    }
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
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

    HWND hwnd = CreateWindowExW(0, L"CNWoWPatcherMain", L"CN-WoW Patcher - " APP_AUTH L" " APP_VER L"-cpp",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 720, 400, NULL, NULL, hInst, NULL);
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
        const int h = wr.bottom - wr.top + std::max<LONG>(0, 360 - client.bottom);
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
