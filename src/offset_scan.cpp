#include "offset_scan.hpp"

#include <windows.h>
#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>

namespace {
using Rva = std::uint32_t;
using Bytes = std::span<const std::uint8_t>;

constexpr char archiveName[] = "overrideArchive";
constexpr Rva serviceDelta = 0xB8;
constexpr Rva serviceValueBegin = 0x98;
constexpr Rva serviceValueEnd = 0x160 - 12;
constexpr Rva sectionSizeLimit = 0x10000000;

struct PatternByte {
    std::uint8_t value{};
    std::uint8_t mask{};
    constexpr PatternByte() = default;
    constexpr PatternByte(std::uint8_t value, std::uint8_t mask = 0xFF) : value(value), mask(mask) {}
};
constexpr PatternByte wildcard{};
constexpr PatternByte leaPattern[] = {{0x48, 0xF8}, 0x8D, {0x05, 0xC7},
                                      wildcard, wildcard, wildcard, wildcard};
constexpr PatternByte setPattern[] = {0x0F, 0x94, 0xC3};
constexpr PatternByte storePattern[] = {0x88, 0x1D, wildcard, wildcard, wildcard, wildcard};

bool Matches(Bytes bytes, std::span<const PatternByte> pattern) {
    if (bytes.size() < pattern.size()) return false;
    return std::ranges::equal(bytes.first(pattern.size()), pattern,
        [](auto byte, auto patternByte) { return (byte & patternByte.mask) == patternByte.value; });
}

struct Section {
    IMAGE_SECTION_HEADER header;

    bool contains(Rva rva, std::size_t size) const {
        const auto start = header.VirtualAddress;
        const auto length = header.Misc.VirtualSize;
        return rva >= start && size <= length && rva - start <= length - size;
    }

    bool has(DWORD required, DWORD forbidden = 0) const {
        return (header.Characteristics & (required | forbidden)) == required;
    }
};

struct RuntimeFunction {
    Rva begin;
    Rva end;
    Rva unwind;
};
static_assert(sizeof(RuntimeFunction) == 12);

struct Image {
    std::vector<Section> sections;
    std::vector<RuntimeFunction> functions;
    const MemoryReader& read;
    std::uintptr_t base;
    Rva size{};

    bool readAt(Rva rva, std::span<std::uint8_t> bytes) const {
        return rva <= size && bytes.size() <= size - rva && read(base + rva, bytes);
    }

    template <typename T> bool readObject(Rva rva, T& value) const {
        return readAt(rva, {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)});
    }

    const Section* sectionAt(Rva rva, std::size_t length) const {
        const auto section = std::ranges::find_if(sections,
            [=](const auto& section) { return section.contains(rva, length); });
        return section == sections.end() ? nullptr : &*section;
    }

    std::expected<void, ScanError> load() {
        size = static_cast<Rva>(std::min<std::uintptr_t>(
            std::numeric_limits<Rva>::max(), std::numeric_limits<std::uintptr_t>::max() - base));
        IMAGE_DOS_HEADER dos{};
        if (!readObject(0, dos)) return std::unexpected(ScanError::unreadable);
        if (dos.e_magic != IMAGE_DOS_SIGNATURE ||
            dos.e_lfanew < static_cast<LONG>(sizeof(dos)) || dos.e_lfanew > 0x10000)
            return std::unexpected(ScanError::invalid_image);

        IMAGE_NT_HEADERS64 nt{};
        if (!readObject(dos.e_lfanew, nt)) return std::unexpected(ScanError::unreadable);
        const auto& opt = nt.OptionalHeader;
        const auto count = nt.FileHeader.NumberOfSections;
        const auto table = dos.e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader)
                         + nt.FileHeader.SizeOfOptionalHeader;
        if (nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt.FileHeader.SizeOfOptionalHeader < sizeof(opt) || opt.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
            !count || count > 96 || opt.SizeOfImage > size || opt.SizeOfHeaders > opt.SizeOfImage ||
            table + count * sizeof(IMAGE_SECTION_HEADER) > opt.SizeOfHeaders ||
            opt.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION)
            return std::unexpected(ScanError::invalid_image);
        size = opt.SizeOfImage;
        for (unsigned i = 0; i < count; ++i) {
            Section section{};
            if (!readObject(static_cast<Rva>(table + i * sizeof(section.header)), section.header))
                return std::unexpected(ScanError::unreadable);
            const auto start = section.header.VirtualAddress;
            const auto length = section.header.Misc.VirtualSize;
            if (!length) continue;
            if (start < opt.SizeOfHeaders || start >= size || length > size - start)
                return std::unexpected(ScanError::invalid_image);
            sections.push_back(section);
        }
        std::ranges::sort(sections, {}, [](const auto& section) { return section.header.VirtualAddress; });
        for (std::size_t i = 1; i < sections.size(); ++i) {
            const auto& prev = sections[i - 1].header;
            if (prev.VirtualAddress + prev.Misc.VirtualSize > sections[i].header.VirtualAddress)
                return std::unexpected(ScanError::invalid_image);
        }

        const auto& dir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        const auto* pdata = sectionAt(dir.VirtualAddress, dir.Size);
        if (!dir.Size || dir.Size > sectionSizeLimit || dir.Size % sizeof(RuntimeFunction) || !pdata ||
            !pdata->has(IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_WRITE))
            return std::unexpected(ScanError::invalid_image);
        functions.resize(dir.Size / sizeof(RuntimeFunction));
        if (!readAt(dir.VirtualAddress, {reinterpret_cast<std::uint8_t*>(functions.data()), dir.Size}))
            return std::unexpected(ScanError::unreadable);
        Rva lastEnd = 0;
        for (const auto& func : functions) {
            if (func.begin < lastEnd || func.begin >= func.end || func.end > size)
                return std::unexpected(ScanError::invalid_image);
            lastEnd = func.end;
        }
        return {};
    }

    bool writable(Rva rva, std::size_t size) const {
        const auto* section = sectionAt(rva, size);
        return section && section->has(IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE, IMAGE_SCN_MEM_EXECUTE);
    }
};

bool Register(const ZydisDecodedOperand& operand, ZydisRegister reg) {
    return operand.type == ZYDIS_OPERAND_TYPE_REGISTER && operand.reg.value == reg;
}

bool RipRelative(const ZydisDecodedOperand& operand, unsigned size) {
    return operand.type == ZYDIS_OPERAND_TYPE_MEMORY && operand.size == size &&
           operand.mem.base == ZYDIS_REGISTER_RIP && operand.mem.index == ZYDIS_REGISTER_NONE;
}

std::optional<Rva> Target(const ZydisDecodedInstruction& instruction,
                          const ZydisDecodedOperand& operand, Rva ip) {
    ZyanU64 address{};
    if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instruction, &operand, ip, &address)) &&
        address <= std::numeric_limits<Rva>::max())
        return static_cast<Rva>(address);
    return std::nullopt;
}

bool WritesRbx(const ZydisDecodedInstruction& instruction, const ZydisDecodedOperand* operands) {
    return std::ranges::any_of(std::span(operands, instruction.operand_count), [](const auto& operand) {
        return operand.type == ZYDIS_OPERAND_TYPE_REGISTER &&
               (operand.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) &&
               ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, operand.reg.value) == ZYDIS_REGISTER_RBX;
    });
}

struct Registration {
    Rva sig{};
    Rva store{};
    Rva dest{};
    Rva region{};
};

std::expected<bool, ScanError> ReferencesArchive(
    const Image& image, std::span<const std::pair<Rva, Rva>> refs, Rva signature, bool fallback) {
    for (const auto& [ip, target] : refs) {
        if (!fallback && (ip >= signature || signature - ip > 0x400)) continue;
        auto* section = image.sectionAt(target, sizeof(archiveName));
        if (!section || !section->has(IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_EXECUTE) ||
            target - section->header.VirtualAddress + sizeof(archiveName) > section->header.SizeOfRawData)
            continue;
        std::array<std::uint8_t, sizeof(archiveName)> data{};
        if (!image.readAt(target, data)) return std::unexpected(ScanError::unreadable);
        if (std::memcmp(data.data(), archiveName, data.size()) == 0) return true;
    }
    return false;
}

std::expected<void, ScanError> InspectFunction(
    const Image& image, Bytes code, Rva begin, const ZydisDecoder& decoder,
    const ClientOffsets& fallback, std::optional<Registration>& match) {
    std::vector<std::pair<Rva, Rva>> references;
    std::vector<Registration> candidates;
    Rva signature = 0;
    Rva signatureRegion = 0;
    bool comparedToFive = false;
    Rva comparedRegion = 0;

    for (std::size_t pos = 0; pos < code.size();) {
        ZydisDecodedInstruction inst{};
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
        const auto tail = code.subspan(pos);
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, tail.data(), tail.size(), &inst, ops))) break;
        const auto ip = begin + static_cast<Rva>(pos);
        pos += inst.length;

        if (inst.mnemonic == ZYDIS_MNEMONIC_LEA && inst.operand_count_visible == 2 &&
            ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[0].size == 64 &&
            RipRelative(ops[1], 64) && Matches(tail, leaPattern)) {
            if (const auto ref = Target(inst, ops[1], ip)) references.emplace_back(ip, *ref);
        }
        if (signature && ip - signature < 0x200 && inst.mnemonic == ZYDIS_MNEMONIC_MOV &&
            inst.operand_count_visible == 2 && RipRelative(ops[0], 8) && Register(ops[1], ZYDIS_REGISTER_BL) &&
            Matches(tail, storePattern)) {
            const auto dest = Target(inst, ops[0], ip);
            if (dest && image.writable(*dest, 1)) candidates.push_back({signature, ip, *dest, signatureRegion});
        }
        const auto category = inst.meta.category;
        if (WritesRbx(inst, ops) || category == ZYDIS_CATEGORY_UNCOND_BR || category == ZYDIS_CATEGORY_RET)
            signature = 0;
        if (comparedToFive && inst.mnemonic == ZYDIS_MNEMONIC_SETZ && inst.operand_count_visible == 1 &&
            Register(ops[0], ZYDIS_REGISTER_BL) && Matches(tail, setPattern)) {
            signature = ip;
            signatureRegion = comparedRegion;
        }

        if (inst.cpu_flags && ((inst.cpu_flags->modified | inst.cpu_flags->set_0 |
                                inst.cpu_flags->set_1 | inst.cpu_flags->undefined) & ZYDIS_CPUFLAG_ZF))
            comparedToFive = false;
        if (category == ZYDIS_CATEGORY_CALL || category == ZYDIS_CATEGORY_UNCOND_BR || category == ZYDIS_CATEGORY_RET)
            comparedToFive = false;
        if (inst.mnemonic == ZYDIS_MNEMONIC_CMP && inst.operand_count_visible == 2 &&
            ops[0].size == 32 && ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[1].imm.value.u == 5) {
            const bool rip = RipRelative(ops[0], 32);
            comparedRegion = rip ? Target(inst, ops[0], ip).value_or(0) : 0;
            comparedToFive = ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER ||
                             (rip && image.writable(comparedRegion, sizeof(Rva)));
        }
    }

    for (const auto& candidate : candidates) {
        const bool hinted = candidate.sig == fallback.sig_rva && candidate.dest == fallback.uncensor_rva;
        const auto linked = ReferencesArchive(image, references, candidate.sig, hinted);
        if (!linked) return std::unexpected(linked.error());
        if (!*linked) continue;
        std::uint8_t value{};
        if (!image.readAt(candidate.dest, {&value, 1})) return std::unexpected(ScanError::unreadable);
        if (value > 1) continue;
        if (match) return std::unexpected(ScanError::ambiguous);
        match = candidate;
    }
    return {};
}
} // namespace

std::expected<ResolvedOffsets, ScanError> ScanOffsets(
    const MemoryReader& read, std::uintptr_t base, const ClientOffsets& fallback) {
    Image image{{}, {}, read, base};
    if (const auto loaded = image.load(); !loaded) return std::unexpected(loaded.error());
    ZydisDecoder decoder{};
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    std::optional<Registration> match;
    bool foundCode = false;
    for (const auto& section : image.sections) {
        if (!section.has(IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_WRITE))
            continue;
        foundCode = true;
        const auto start = section.header.VirtualAddress;
        if (section.header.Misc.VirtualSize > sectionSizeLimit)
            return std::unexpected(ScanError::invalid_image);
        std::vector<std::uint8_t> bytes(section.header.Misc.VirtualSize);
        if (!image.readAt(start, bytes)) return std::unexpected(ScanError::unreadable);

        // Search for possible SETZ sites first. Decode from the unwind table's function start
        // so the three bytes inside another instruction cannot be mistaken for a match.
        for (Bytes remaining{bytes}; !remaining.empty();) {
            const auto* anchor = static_cast<const std::uint8_t*>(std::memchr(remaining.data(), 0x0F, remaining.size()));
            if (!anchor) break;
            remaining = remaining.subspan(anchor - remaining.data());
            if (!Matches(remaining, setPattern)) {
                remaining = remaining.subspan(1);
                continue;
            }
            const auto ip = start + static_cast<Rva>(anchor - bytes.data());
            auto fn = std::ranges::upper_bound(image.functions, ip, {}, &RuntimeFunction::begin);
            if (fn == image.functions.begin() || ip >= (--fn)->end || !section.contains(fn->begin, fn->end - fn->begin)) {
                remaining = remaining.subspan(1);
                continue;
            }
            const auto code = Bytes{bytes}.subspan(fn->begin - start, fn->end - fn->begin);
            if (auto status = InspectFunction(image, code, fn->begin, decoder, fallback, match); !status)
                return std::unexpected(status.error());
            remaining = Bytes{bytes}.subspan(fn->end - start);
        }
    }
    if (!foundCode) return std::unexpected(ScanError::invalid_image);
    if (!match) return std::unexpected(ScanError::no_match);
    std::array<std::uint8_t, std::size(setPattern)> signature{};
    std::array<std::uint8_t, std::size(storePattern)> store{};
    if (!image.readAt(match->sig, signature) || !image.readAt(match->store, store))
        return std::unexpected(ScanError::unreadable);
    ZydisDecodedInstruction instruction{};
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT]{};
    if (!Matches(signature, setPattern) || !Matches(store, storePattern) ||
        !ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, store.data(), store.size(), &instruction, operands)) ||
        Target(instruction, operands[0], match->store) != match->dest)
        return std::unexpected(ScanError::no_match);

    ResolvedOffsets result;
    auto& offsets = result.offsets;
    offsets.sig_rva = match->sig;
    offsets.uncensor_rva = match->dest;
    if (match->dest >= serviceDelta) {
        const auto derived = match->dest - serviceDelta;
        if (derived % alignof(std::uintptr_t) == 0 &&
            image.sectionAt(derived, sizeof(std::uintptr_t)) == image.sectionAt(match->dest, 1))
            offsets.svc_rva = derived;
    }
    if (image.writable(match->region, sizeof(std::uint32_t))) offsets.region_rva = match->region;
    if (offsets.sig_rva == fallback.sig_rva && offsets.uncensor_rva == fallback.uncensor_rva) {
        if (fallback.svc_rva % alignof(std::uintptr_t) == 0 &&
            image.writable(fallback.svc_rva, sizeof(std::uintptr_t)) && fallback.svc_rva != offsets.svc_rva)
            result.fallback_svc_rva = fallback.svc_rva;
        if (fallback.svc_value_off >= serviceValueBegin && fallback.svc_value_off <= serviceValueEnd &&
            fallback.svc_value_off % alignof(std::uint32_t) == 0)
            offsets.svc_value_off = fallback.svc_value_off;
        if (!offsets.region_rva && image.writable(fallback.region_rva, sizeof(std::uint32_t)))
            offsets.region_rva = fallback.region_rva;
    }
    if (!offsets.svc_rva && !result.fallback_svc_rva) return std::unexpected(ScanError::no_match);
    return result;
}
