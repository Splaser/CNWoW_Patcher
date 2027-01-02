#include "auto_exit.hpp"
#include "locale_layout.hpp"
#include "offset_config.hpp"
#include "offset_scan.hpp"
#include "pin_log.hpp"
#include "pin_timing.hpp"
#include "service_values.hpp"
#include "wtf_config.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

namespace {
constexpr std::uintptr_t base = 0x140000000;
constexpr unsigned text = 0x1000, rdata = 0x2000, data = 0x3000, pdata = 0x4000;
constexpr unsigned target = data + 0x208;

struct Fixture {
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(0x5000);
    unsigned functionCount{};

    Fixture() {
        IMAGE_DOS_HEADER dos{};
        dos.e_magic = IMAGE_DOS_SIGNATURE;
        dos.e_lfanew = 0x80;
        put(0, dos);
        IMAGE_NT_HEADERS64 nt{};
        nt.Signature = IMAGE_NT_SIGNATURE;
        nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
        nt.FileHeader.NumberOfSections = 4;
        nt.FileHeader.SizeOfOptionalHeader = sizeof(nt.OptionalHeader);
        nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        nt.OptionalHeader.SizeOfImage = static_cast<DWORD>(bytes.size());
        nt.OptionalHeader.SizeOfHeaders = 0x400;
        nt.OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
        nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress = pdata;
        put(0x80, nt);
        section(0, text, IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE);
        section(1, rdata, IMAGE_SCN_MEM_READ);
        section(2, data, IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE);
        section(3, pdata, IMAGE_SCN_MEM_READ);
        put(rdata + 0x14, "overrideArchive");
        put(rdata + 0x60, "overrideArchive2");
    }

    template <class T> void put(unsigned at, const T& value) {
        std::memcpy(bytes.data() + at, &value, sizeof(T));
    }

    void emit(unsigned& at, std::initializer_list<std::uint8_t> sequence) {
        std::ranges::copy(sequence, bytes.begin() + at);
        at += static_cast<unsigned>(sequence.size());
    }

    void rip(unsigned& at, std::initializer_list<std::uint8_t> prefix, unsigned dest, int suffix = 0) {
        emit(at, prefix);
        put(at, static_cast<std::int32_t>(dest) - static_cast<std::int32_t>(at + 4 + suffix));
        at += 4;
    }

    void section(unsigned index, DWORD start, DWORD flags, DWORD size = 0x1000) {
        IMAGE_SECTION_HEADER header{};
        header.Misc.VirtualSize = size;
        header.VirtualAddress = start;
        header.Characteristics = flags;
        header.SizeOfRawData = size;
        put(0x80 + sizeof(IMAGE_NT_HEADERS64) + sizeof(header) * index, header);
    }

    void function(unsigned begin, unsigned end, unsigned unwind = rdata) {
        put(pdata + functionCount * 12, std::array<unsigned, 3>{begin, end, unwind});
        ++functionCount;
        constexpr auto directories = 0x80 + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                                     offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory);
        put(directories + IMAGE_DIRECTORY_ENTRY_EXCEPTION * sizeof(IMAGE_DATA_DIRECTORY) + 4,
            functionCount * 12);
    }

    unsigned registration(unsigned start, unsigned dest = target, bool embedded = false,
                          bool lateReference = false, unsigned name = rdata + 0x14,
                          bool clobberBl = false, std::uint8_t region = 5) {
        auto ip = start;
        if (!lateReference) rip(ip, {0x4c, 0x8d, 0x25}, name);
        rip(ip, {0x83, 0x3d}, data + 0x10, 1);
        emit(ip, {region});
        if (embedded) emit(ip, {0xb8});
        const auto sig = ip;
        emit(ip, {0x0f, 0x94, 0xc3});
        if (embedded) emit(ip, {0x00});
        if (clobberBl) emit(ip, {0xb3, 0x01});
        rip(ip, {0x88, 0x1d}, dest);
        if (lateReference) rip(ip, {0x48, 0x8d, 0x0d}, name);
        emit(ip, {0xc3});
        function(start, ip);
        return sig;
    }

    unsigned chainedRegistration(std::uint8_t constant = 5, bool branchToCold = true,
                                 bool clobberEax = false, bool clobberR15 = false, bool skipGetter = false) {
        constexpr auto parent = text + 0x10, hot = text + 0x11, cold = text + 0x100, getter = text + 0x600;
        constexpr auto parentUnwind = rdata + 0x200, hotUnwind = rdata + 0x240, coldUnwind = rdata + 0x280;
        auto ip = parent;
        emit(ip, {0x90});
        function(parent, hot, parentUnwind);
        put(parentUnwind, std::uint8_t{1});
        // CHAININFO v1 with one unwind-code slot plus one padding slot.
        for (const auto unwind : {hotUnwind, coldUnwind}) {
            put(unwind, std::array<std::uint8_t, 4>{0x21, 0, 1, 0});
            put(unwind + 8, std::array<unsigned, 3>{parent, hot, parentUnwind});
        }
        emit(ip, {0x41, 0xbf, constant, 0, 0, 0}); // mov r15d, imm32
        rip(ip, {0x0f, 0x8f}, branchToCold ? cold : cold + 1); // jg cold
        function(hot, ip, hotUnwind);

        ip = cold;
        if (skipGetter) emit(ip, {0x75, 5}); // jne past the call
        rip(ip, {0xe8}, getter);
        if (clobberEax) emit(ip, {0x31, 0xc0}); // xor eax,eax
        if (clobberR15) emit(ip, {0x41, 0xbf, 4, 0, 0, 0});
        rip(ip, {0x48, 0x8d, 0x15}, rdata + 0x14);
        emit(ip, {0x44, 0x39, 0xf8}); // cmp eax,r15d
        const auto sig = ip;
        emit(ip, {0x0f, 0x94, 0xc3});
        rip(ip, {0x88, 0x1d}, target);
        emit(ip, {0xc3});
        function(cold, ip, coldUnwind);

        ip = getter;
        rip(ip, {0x8b, 0x05}, data + 0x10);
        emit(ip, {0xc3});
        return sig;
    }

    MemoryReader reader(unsigned failAt = 0) const {
        return [this, failAt](std::uintptr_t address, std::span<std::uint8_t> out) {
            const auto rva = address - base;
            if (rva > bytes.size() || out.size() > bytes.size() - rva ||
                (failAt && rva <= failAt && failAt - rva < out.size())) return false;
            std::ranges::copy(std::span(bytes).subspan(rva, out.size()), out.begin());
            return true;
        };
    }

    auto scan(ClientOffsets fallback = {}, unsigned failAt = 0,
              std::span<const std::uint8_t> fileHeaders = {}) const {
        return ScanOffsets(reader(failAt), base, fallback, fileHeaders);
    }
};

void Check(bool good, const char* message) {
    if (good) return;
    std::cerr << message << '\n';
    std::exit(1);
}

void TestConfiguredOffsets() {
    Fixture fixture;
    const auto sig = fixture.registration(text + 0x10);
    const ClientOffsets configured{target, target - 0xb8, 0, sig, 0x120};
    constexpr auto unrelatedCode = text + 0x200;
    Check(fixture.scan(configured, unrelatedCode) == std::unexpected(ScanError::unreadable),
          "full scan did not hit the unreadable code");
    const auto result = ValidateConfiguredOffsets(fixture.reader(unrelatedCode), base, configured, {});
    Check(result && result->offsets.sig_rva == sig && result->offsets.svc_value_off == 0x120,
          "configured offsets required an unrelated code page");

    auto wrong = configured;
    wrong.uncensor_rva += 8;
    wrong.svc_rva += 8;
    Check(ValidateConfiguredOffsets(fixture.reader(), base, wrong, {}) == std::unexpected(ScanError::no_match),
          "configured default did not match the decoded store destination");
    fixture.put(sig, std::uint8_t{0x90});
    Check(ValidateConfiguredOffsets(fixture.reader(), base, configured, {}) == std::unexpected(ScanError::no_match),
          "accepted an invalid configured signature");
}

void TestSingleMatch() {
    Fixture fixture;
    const auto sig = fixture.registration(text + 0x10);
    fixture.registration(text + 0x100, target + 0x100, false, false, rdata + 0x60);
    fixture.registration(text + 0x200, target + 0x180);
    fixture.put(target + 0x180, std::uint8_t{2});
    const auto result = fixture.scan();
    Check(result && result->offsets.sig_rva == sig && result->offsets.uncensor_rva == target &&
          result->offsets.region_rva == data + 0x10 && result->offsets.svc_rva == target - 0xb8,
          "wrong result for unique registration");
}

void TestStreamingBoundary() {
    Fixture fixture;
    constexpr unsigned chunk = 1024 * 1024;
    constexpr unsigned newText = 0x5000;
    constexpr unsigned codeSize = chunk + 0x1000;
    fixture.bytes.resize(newText + codeSize);
    fixture.put(0x80 + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + offsetof(IMAGE_OPTIONAL_HEADER64, SizeOfImage),
                static_cast<DWORD>(fixture.bytes.size()));
    fixture.section(0, newText, IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE, codeSize);
    const auto sig = fixture.registration(newText + chunk - 15);
    Check(sig == newText + chunk - 1, "streaming fixture did not split the signature");
    const auto result = fixture.scan();
    Check(result && result->offsets.sig_rva == sig, "missed a signature and unwind function across two code chunks");
}

void TestRejectNoMatch() {
    std::array<Fixture, 5> cases;
    cases[0].registration(text + 0x10, target, true);
    cases[1].registration(text + 0x10, rdata + 0x100);
    cases[2].registration(text + 0x10, target, false, false, rdata + 0x14, true);
    cases[3].registration(text + 0x10, target, false, false, rdata + 0x14, false, 4);
    cases[4].registration(text + 0x10);
    cases[4].put(target, std::uint8_t{2});
    for (const auto& fixture : cases)
        Check(fixture.scan() == std::unexpected(ScanError::no_match), "accepted an invalid registration");
}

void TestFallbackAndAmbiguity() {
    Fixture fixture;
    const auto sig = fixture.registration(text + 0x10, target, false, true);
    const ClientOffsets fallback{target, data + 0x100, data + 0x20, sig, 0x120};
    Check(fixture.scan() == std::unexpected(ScanError::no_match), "accepted an unlinked registration");
    const auto result = fixture.scan(fallback);
    Check(result && result->fallback_svc_rva == data + 0x100 && result->offsets.svc_value_off == 0x120,
          "did not validate hinted offsets");
    fixture.registration(text + 0x100, target + 0x100);
    Check(fixture.scan(fallback) == std::unexpected(ScanError::ambiguous), "fallback suppressed ambiguity");
}

void TestPeValidation() {
    Fixture fixture;
    fixture.registration(text + 0x10);
    Check(fixture.scan({}, text + 0x150) == std::unexpected(ScanError::unreadable), "accepted partial code section");
    fixture.section(3, data, IMAGE_SCN_MEM_READ);
    Check(fixture.scan() == std::unexpected(ScanError::invalid_image), "accepted overlapping sections");
}

void TestChainedRegionComparison() {
    Fixture fixture;
    const auto sig = fixture.chainedRegistration();
    const auto result = fixture.scan();
    Check(result && result->offsets.sig_rva == sig && result->offsets.uncensor_rva == target &&
          result->offsets.region_rva == data + 0x10, "split registration did not resolve without INI hints");
    fixture.registration(text + 0x200, target + 0x100);
    Check(fixture.scan() == std::unexpected(ScanError::ambiguous), "split registration bypassed uniqueness");

    std::array<Fixture, 5> rejected;
    rejected[0].chainedRegistration(4);
    rejected[1].chainedRegistration(5, false);
    rejected[2].chainedRegistration(5, true, true);
    rejected[3].chainedRegistration(5, true, false, true);
    rejected[4].chainedRegistration(5, true, false, false, true);
    for (const auto& invalid : rejected)
        Check(invalid.scan() == std::unexpected(ScanError::no_match), "accepted unproved register comparison");
}

void TestRewrittenMappedHeaders() {
    Fixture fixture;
    const auto sig = fixture.chainedRegistration();
    const auto original = fixture.bytes;
    constexpr auto file = 0x80 + offsetof(IMAGE_NT_HEADERS64, FileHeader);
    constexpr auto optional = 0x80 + offsetof(IMAGE_NT_HEADERS64, OptionalHeader);
    fixture.put(file + offsetof(IMAGE_FILE_HEADER, Machine), WORD{IMAGE_FILE_MACHINE_IA64});
    fixture.put(optional + offsetof(IMAGE_OPTIONAL_HEADER64, SizeOfHeaders), DWORD{0xffffffff});
    fixture.put(optional + offsetof(IMAGE_OPTIONAL_HEADER64, NumberOfRvaAndSizes), DWORD{0xffffffff});
    Check(fixture.scan() == std::unexpected(ScanError::invalid_image), "rewritten mapped headers were accepted");
    constexpr auto sectionTable = 0x80 + sizeof(IMAGE_NT_HEADERS64);
    fixture.put(sectionTable + offsetof(IMAGE_SECTION_HEADER, PointerToRawData), DWORD{0x1111});
    const auto result = fixture.scan({}, 0, original);
    Check(result && result->offsets.sig_rva == sig, "rejected matching executable headers on disk");
    fixture.put(sectionTable + offsetof(IMAGE_SECTION_HEADER, VirtualAddress), DWORD{0x2222});
    Check(fixture.scan({}, 0, original) == std::unexpected(ScanError::invalid_image), "accepted moved code");
    fixture.put(sectionTable + offsetof(IMAGE_SECTION_HEADER, VirtualAddress), DWORD{text});
    fixture.put(file + offsetof(IMAGE_FILE_HEADER, TimeDateStamp), DWORD{42});
    Check(fixture.scan({}, 0, original) == std::unexpected(ScanError::invalid_image),
          "accepted executable headers from a different build");
}

void TestServiceValues() {
    std::array<std::uint8_t, 0x400> pool{};
    constexpr std::size_t one = 0x188;
    pool[one] = '1';
    pool[0x100] = '0';
    const auto shared = FindServiceZero(pool, one);
    Check(shared && *shared == 0x100, "missed the client's shared zero literal");
    pool[0x200] = '0';
    Check(FindServiceZero(pool, one) == std::unexpected(ServiceLiteralError::ambiguous),
          "selected between two zero literals");
    pool[0x1ff] = '1';
    Check(FindServiceZero(pool, one) == shared, "matched a zero inside another string");
    pool[0x100] = 0;
    Check(FindServiceZero(pool, one) == std::unexpected(ServiceLiteralError::no_match),
          "selected a non-literal as zero");

    const std::array<std::uint32_t, 3> mixed{serviceOne[0], 0, 1};
    const std::array<std::uint32_t, 3> invalid{serviceOne[0], 0, 2};
    Check(IsServiceBoolean(mixed), "rejected a partially updated service boolean");
    Check(!IsServiceBoolean(invalid), "accepted an unrelated service field");
    Check(!IsStableServiceBoolean(mixed), "accepted a partially initialized default tuple");

    std::array<std::uint32_t, 0x168 / 4> object{};
    constexpr std::uint32_t offset = 0x120;
    const auto at = object.begin() + offset / 4;
    Check(FindServiceValueOffset(object, offset) == offset, "rejected a validated zero default");
    Check(FindServiceValueOffset(object, 0) == std::unexpected(ServiceValueError::not_ready),
          "selected an unverified zero field");
    const auto validSlot = [](std::uint32_t field) { return field == 0x140; };
    std::ranges::copy(serviceOne, object.begin() + 0x140 / 4);
    Check(FindServiceValueOffset(object, 0x230, validSlot) == 0x140, "trusted a stale heap offset");
    Check(FindServiceValueOffset(object, offset, validSlot) == 0x140, "trusted an unrelated zero tuple");
    std::ranges::copy(serviceOne, at);
    Check(FindServiceValueOffset(object, 0, validSlot) == 0x140, "counted a tuple without a string slot");
    std::ranges::fill(object, 0);
    std::ranges::copy(mixed, at);
    Check(FindServiceValueOffset(object, offset) == std::unexpected(ServiceValueError::not_ready),
          "accepted a mixed default at the configured offset");
    std::ranges::copy(serviceOne, at);
    Check(FindServiceValueOffset(object, 0) == offset, "failed to discover a unique initialized default");
    std::ranges::copy(serviceOne, object.begin() + 0x140 / 4);
    Check(FindServiceValueOffset(object, offset) == std::unexpected(ServiceValueError::ambiguous),
          "accepted two competing default tuples");
    std::ranges::copy(invalid, at);
    Check(FindServiceValueOffset(object, offset) == std::unexpected(ServiceValueError::not_ready),
          "retargeted a hinted field that still looked like a pointer");
}

void TestOffsetConfiguration() {
    Check(ParseClientVersion(L"12.1.7.71423") == ClientVersion{12, 1, 7, 71423}, "valid client version rejected");
    Check(!ParseClientVersion(L"12.1.7") && !ParseClientVersion(L"12.1.7.2147483648") &&
          !ParseClientVersion(L"12.1.7.1.0") && !ParseClientVersion(L"12.1.7.bad"),
          "invalid client version accepted");
    constexpr std::string_view builds = "Product!STRING:0|Empty!STRING:0|Version!STRING:0\r\n"
        "wow_classic||5.5.4.71317\r\nwow||12.1.7.71423\r\n";
    Check(FindBuildInfoVersion(builds, "wow") == ClientVersion{12, 1, 7, 71423} &&
          !FindBuildInfoVersion(builds, "wowf"), "build info selected the wrong client product");
    constexpr std::string_view defaults =
        "\xEF\xBB\xBF[retail]\r\n"
        " ; sig_rva = 0x20000\r\n"
        "\tsig_rva = 0x30000 \r\n"
        "[forever]\r\n"
        "sig_rva=0x40000";
    Check(EmbeddedIniValue(defaults, "retail", "sig_rva") == "0x30000", "embedded INI BOM or spacing failed");
    Check(EmbeddedIniValue(defaults, "forever", "sig_rva") == "0x40000", "embedded INI lost its final line");
    Check(EmbeddedIniValue(defaults, "retail", "svc_rva").empty(), "embedded INI returned a missing key");

    wchar_t root[MAX_PATH]{}, filename[MAX_PATH]{};
    const auto length = GetTempPathW(std::size(root), root);
    Check(length && length < std::size(root) && GetTempFileNameW(root, L"cfg", 0, filename) &&
          DeleteFileW(filename), "could not reserve a fresh cache test path");
    const ClientOffsets retail{0x20000, 0x30000, 0x40000, 0x50000, 0x120};
    const ClientOffsets forever{0x60000, 0x70000, 0x80000, 0x90000, 0x124};
    IniCacheWriter writer{CanReadIniCache(filename)};
    const auto save = [&](const wchar_t* section, const ClientOffsets& offsets,
                          std::optional<ClientVersion> version = std::nullopt) {
        return writer.save(filename, L"v1.48.0", [&](const wchar_t* temp) {
            return WriteIniOffsets(temp, section, offsets, version);
        });
    };
    Check(save(L"retail", retail, ClientVersion{12, 1, 7, 71423}), "cannot create initial INI");
    const auto hold = CreateFileW(filename, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(hold != INVALID_HANDLE_VALUE, "cannot lock INI against replacement");
    writer.pendingExit = true;
    Check(!save(L"forever", forever) && writer.pendingExit.has_value(), "locked save lost pending settings");
    CloseHandle(hold);
    Check(!GetPrivateProfileIntW(L"forever", L"svc_rva", 0, filename) &&
          !GetPrivateProfileIntW(L"settings", L"exit_after_game", 0, filename), "partial INI escaped a failed save");
    const auto deny = CreateFileW(filename, GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(deny != INVALID_HANDLE_VALUE, "cannot deny INI reads");
    IniCacheWriter blocked{CanReadIniCache(filename)};
    CloseHandle(deny);
    Check(!blocked.save(filename, L"v1.48.0", [](const wchar_t*) { return true; }),
          "unreadable startup cache was overwritten after unlock");
    const bool saved = save(L"forever", forever) && !writer.pendingExit &&
                       GetPrivateProfileIntW(L"settings", L"exit_after_game", 0, filename) == 1 &&
                       save(L"retail", retail, ClientVersion{12, 1, 7, 71450});
    wchar_t version[48]{};
    GetPrivateProfileStringW(L"retail", L"version", L"", version, std::size(version), filename);
    const bool retained = GetPrivateProfileIntW(L"retail", L"svc_rva", 0, filename) == retail.svc_rva &&
                          GetPrivateProfileIntW(L"forever", L"svc_value_off", 0, filename) == forever.svc_value_off &&
                          ParseClientVersion(version) == ClientVersion{12, 1, 7, 71450};
    DeleteFileW(filename);
    Check(saved && retained, "cache write lost a client section or an offset value");
}

void TestPinLogRetention() {
    std::string log = "prior diagnostics\r\n";
    std::size_t expected = 0;
    for (unsigned session = 1; session <= 23; ++session) {
        if (session == 5) expected = log.size();
        log += "15:28:10.012 session start pid=" + std::to_string(session) + "\r\n";
        log += "15:28:10.013 sample diagnostic\r\n";
    }
    Check(PinLogKeepOffset(log, false) == expected, "did not keep the newest 19 previous sessions");
    Check(PinLogKeepOffset("partial\n15:28:10.012 session start pid=1\n", true) == 8,
          "kept an incomplete line at the byte cap");
    Check(PinLogKeepOffset("partial", true) == 7, "retained a truncated line without a newline");
}

void TestAutoExit() {
    using Progress = ClientPatchProgress;
    constexpr std::array completed{Progress::applied, Progress::finished};
    constexpr std::array noSuccess{Progress::finished, Progress::finished};
    constexpr std::array anotherClientActive{Progress::applied, Progress::waiting};
    Check(!ShouldAutoExit({}, false), "exited automatically with no running client");
    Check(!ShouldAutoExit(noSuccess, false), "exited automatically without a successful patch");
    Check(!ShouldAutoExit(anotherClientActive, false), "exited while another client was still being processed");
    Check(!ShouldAutoExit(completed, true), "exited while a locale worker was still running");
    Check(ShouldAutoExit(completed, false), "did not exit after completing successful patch work");

    constexpr std::uint64_t delay = 120000;
    const auto deadline = UpdateAutoExitDeadline(0, 1000, delay, true, true);
    Check(deadline == 121000, "automatic exit did not start a two-minute countdown");
    Check(UpdateAutoExitDeadline(deadline, 2000, delay, true, std::nullopt) == deadline,
          "an unavailable status reset the automatic exit countdown");
    Check(UpdateAutoExitDeadline(0, 2000, delay, true, std::nullopt) == 0,
          "an unavailable status started the automatic exit countdown");
    Check(UpdateAutoExitDeadline(deadline, 2000, delay, true, false) == 0,
          "new patch work did not reset the automatic exit countdown");
    Check(UpdateAutoExitDeadline(deadline, 2000, delay, false, std::nullopt) == 0,
          "disabling automatic exit did not cancel its countdown");
}

void TestWtfConfig() {
    constexpr std::string_view config =
        "\xEF\xBB\xBFSET portal \"US\"\r\n"
        "# SET portal \"EU\"\n"
        "  set \tPoRtAl CN\r\n"
        "SET textLocale \"zhCN\"\n"
        "SET portalBackup \"KR\"\n";
    Check(FindWtfValue(config, "portal") == "CN", "did not read the last matching SET command");
    Check(FindWtfValue(config, "textLocale") == "zhCN", "did not parse a quoted Locale value");
    Check(!FindWtfValue("SET portal CN\nSET portal \"US", "portal"), "used an old value after a malformed SET");
    Check(!FindWtfValue("SET portal CN\nSET portal", "portal"), "ignored a missing value in the last SET");
    Check(!FindWtfValue("prefix SET portal CN\nSETportal CN", "portal"), "accepted a command outside the line start");
}

void TestLocaleLayouts() {
    std::array<std::uint8_t, 0x8000> bytes{};
    const auto put = [&](std::size_t at, auto value) { std::memcpy(bytes.data() + at, &value, sizeof(value)); };
    constexpr auto row = (0ULL << 32) | 6;
    constexpr std::size_t raw = 0x20, parsed = 0x2010, cluster = 0x3800;
    put(raw, row);
    put(raw + 8, localePair91);
    put(raw + 16, localePair161);
    Check(MatchLocaleEntry(bytes, raw, LocaleLayout::raw) == 0, "did not recognize a raw row with expansion zero");

    put(parsed, row);
    for (std::size_t slot = 1; slot < 8; ++slot) put(parsed + slot * 8, localeEmpty);
    Check(!MatchLocaleEntry(bytes, parsed, LocaleLayout::nearby), "accepted a table without neighboring layouts");
    put(cluster, localePair91);
    put(cluster + 8, localePair161);
    put(cluster + 16, localeEmpty);
    Check(MatchLocaleEntry(bytes, parsed, LocaleLayout::nearby) == 0, "missed the wide-distance expansion table");
    put(parsed + 16, 0ULL);
    Check(!MatchLocaleEntry(bytes, parsed, LocaleLayout::nearby), "accepted a wide match with missing empty slots");
    put(parsed + 0x20, localePair65);
    put(parsed + 0x28, localePair84);
    Check(MatchLocaleEntry(bytes, parsed, LocaleLayout::nearby) == 0, "missed the tight Locale table match");

    std::array<std::uint8_t, 34> block{};
    block[0] = block[16] = 0x06;
    block[13] = block[33] = 0x40;
    std::vector<std::size_t> anchors;
    VisitLocaleAnchors(block, block.size(), std::nullopt,
                       [&](std::size_t at, LocaleAnchor) { anchors.push_back(at); });
    Check(anchors == std::vector<std::size_t>{0, 13, 16, 33}, "missed an anchor at a vector boundary or in the tail");
}

void TestLocalePrefixes() {
    const auto prefixes = ParseLocalePrefixes(L"0x0600, 0x403F");
    Check(prefixes && prefixes == ParseLocalePrefixes(L"06 00, 40 3F"), "INI prefix formats disagree");
    Check(!ParseLocalePrefixes(L"") && !ParseLocalePrefixes(L"0x0600, xyz") &&
          !ParseLocalePrefixes(L"06 00 40 3F 01"), "accepted a missing or malformed INI prefix");

    std::array<std::uint8_t, 34> bytes{};
    bytes[2] = 0x06;
    bytes[3] = 0xFF;
    bytes[15] = 0x06;
    bytes[32] = 0x40;
    bytes[33] = 0x3F;
    std::vector<std::pair<std::size_t, LocaleAnchor>> found;
    VisitLocaleAnchors(bytes, 33, prefixes, [&](std::size_t at, LocaleAnchor kind) { found.emplace_back(at, kind); });
    Check(found == std::vector<std::pair<std::size_t, LocaleAnchor>>{
          {15, LocaleAnchor::entry}, {32, LocaleAnchor::descriptor}}, "pair filter mishandled SIMD or chunk boundaries");
}

void TestPinRetry() {
    Check(!TightServiceProbe(399) && TightServiceProbe(400) && TightServiceProbe(1199) &&
          !TightServiceProbe(1200), "incorrect startup service probe interval");
    Check(ShouldRetryScan(ScanError::no_match, 4500), "abandoned slow startup");
    Check(!ShouldRetryScan(ScanError::no_match, patchWindowMs), "retried after startup");
    Check(!ShouldRetryScan(ScanError::ambiguous, 400), "retried an ambiguous Retail match");
    Check(!ShouldRetryScan(ScanError::invalid_image, 400), "retried an invalid Retail image");
    Check(patchWindowMs == 20000 && fullWriteWindowMs == 10000 && slowWriteIntervalMs == 50,
          "startup pacing differs from upstream");
    Check(!ShouldRetryPin(true, true, 2000, 4000), "started a duplicate worker");
    Check(!ShouldRetryPin(false, false, 2000, 4000), "retried a terminal validation result");
    Check(!ShouldRetryPin(false, true, 999, 4000), "retried before the throttle elapsed");
    Check(!ShouldRetryPin(false, true, 1000, 20000), "retried after the startup window");
    Check(ShouldRetryPin(false, true, 1000, 4000), "failed to retry a transient failure");
}

void TestLocaleDescriptor() {
    constexpr std::array<std::uintptr_t, 3> pointers{0x1110000, 0x2220000, 0x3330000};
    std::array<std::array<std::uint64_t, 4>, 3> maps{{
        {localeEmpty, (11ULL << 32) | 6, localeEmpty, localeEmpty},
        {localePair161, localeEmpty, localePair91, localeEmpty},
        {localePair65, localeEmpty, localeEmpty, localePair84},
    }};
    std::array<std::uint8_t, localeDescriptorSize> desc{};
    const auto put = [&](std::size_t at, auto value) { std::memcpy(desc.data() + at, &value, sizeof(value)); };
    for (std::size_t i = 0; i < pointers.size(); ++i) {
        put(i * 0x28, 0x3F400000u);
        put(i * 0x28 + 8, 4ULL);
        put(i * 0x28 + 16, pointers[i]);
        put(i * 0x28 + 24, i == 0 ? 1ULL : 2ULL);
    }
    const auto reader = [&](std::uintptr_t address, std::span<std::uint64_t> output) {
        if (output.size() != maps.front().size()) return false;
        for (std::size_t i = 0; i < pointers.size(); ++i) {
            if (pointers[i] != address) continue;
            std::ranges::copy(maps[i], output.begin());
            return true;
        }
        return false;
    };
    Check(MatchLocaleDescriptor(desc, reader) == std::pair{pointers[0] + 8, 11u},
          "missed a descriptor pointing to discontiguous maps");
    put(24, 2ULL);
    maps[0][0] = 6;
    Check(!MatchLocaleDescriptor(desc, reader), "accepted duplicate expansion keys");
    maps[0][0] = localeEmpty;
    Check(!MatchLocaleDescriptor(desc, reader), "accepted a descriptor whose bucket count disagreed with its map");
}
} // namespace

int main() {
    TestConfiguredOffsets();
    TestSingleMatch();
    TestStreamingBoundary();
    TestRejectNoMatch();
    TestFallbackAndAmbiguity();
    TestPeValidation();
    TestChainedRegionComparison();
    TestRewrittenMappedHeaders();
    TestServiceValues();
    TestOffsetConfiguration();
    TestPinLogRetention();
    TestAutoExit();
    TestWtfConfig();
    TestLocaleLayouts();
    TestLocalePrefixes();
    TestPinRetry();
    TestLocaleDescriptor();
}
