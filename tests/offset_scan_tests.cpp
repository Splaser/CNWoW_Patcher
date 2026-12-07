#include "offset_scan.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iostream>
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

    void section(unsigned index, DWORD start, DWORD flags) {
        IMAGE_SECTION_HEADER header{};
        header.Misc.VirtualSize = 0x1000;
        header.VirtualAddress = start;
        header.Characteristics = flags;
        header.SizeOfRawData = 0x1000;
        put(0x80 + sizeof(IMAGE_NT_HEADERS64) + sizeof(header) * index, header);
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
        put(pdata + functionCount * 12, std::array<unsigned, 3>{start, ip, rdata});
        ++functionCount;
        constexpr auto directories = 0x80 + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                                     offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory);
        put(directories + IMAGE_DIRECTORY_ENTRY_EXCEPTION * sizeof(IMAGE_DATA_DIRECTORY) + 4,
            functionCount * 12);
        return sig;
    }

    auto scan(ClientOffsets fallback = {}, unsigned failAt = 0) const {
        return ScanOffsets([&](std::uintptr_t address, std::span<std::uint8_t> out) {
            const auto rva = address - base;
            if (rva > bytes.size() || out.size() > bytes.size() - rva ||
                (failAt && rva <= failAt && failAt - rva < out.size())) return false;
            std::ranges::copy(std::span(bytes).subspan(rva, out.size()), out.begin());
            return true;
        }, base, fallback);
    }
};

void Check(bool good, const char* message) {
    if (good) return;
    std::cerr << message << '\n';
    std::exit(1);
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
} // namespace

int main() {
    TestSingleMatch();
    TestRejectNoMatch();
    TestFallbackAndAmbiguity();
    TestPeValidation();
}
