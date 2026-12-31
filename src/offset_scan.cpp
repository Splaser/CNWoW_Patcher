#include "offset_scan.hpp"
#include "service_values.hpp"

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

static DWORD SectionSpan(const IMAGE_SECTION_HEADER& header) {
    return header.Misc.VirtualSize ? header.Misc.VirtualSize : header.SizeOfRawData;
}

struct Section {
    IMAGE_SECTION_HEADER header;

    bool contains(Rva rva, std::size_t size) const {
        const auto start = header.VirtualAddress;
        const auto length = SectionSpan(header);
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

    bool operator==(const RuntimeFunction&) const = default;
};
static_assert(sizeof(RuntimeFunction) == 12);

struct Image {
    std::vector<Section> sections;
    std::vector<RuntimeFunction> functions;
    const MemoryReader& read;
    std::uintptr_t base;
    Bytes fileHeaders;
    Rva size{};

    bool readAt(Rva rva, std::span<std::uint8_t> bytes) const {
        return rva <= size && bytes.size() <= size - rva && read(base + rva, bytes);
    }

    template <typename T> bool readObject(Rva rva, T& value) const {
        return readAt(rva, {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)});
    }

    template <typename T> bool readHeader(Rva rva, T& value) const {
        if (fileHeaders.empty()) return readObject(rva, value);
        if (rva > fileHeaders.size() || sizeof(value) > fileHeaders.size() - rva) return false;
        std::memcpy(&value, fileHeaders.data() + rva, sizeof(value));
        return true;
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
        if (!readHeader(0, dos)) return std::unexpected(ScanError::unreadable);
        if (dos.e_magic != IMAGE_DOS_SIGNATURE ||
            dos.e_lfanew < static_cast<LONG>(sizeof(dos)) || dos.e_lfanew > 0x10000)
            return std::unexpected(ScanError::invalid_image);

        IMAGE_NT_HEADERS64 nt{};
        if (!readHeader(dos.e_lfanew, nt)) return std::unexpected(ScanError::unreadable);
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
        if (!fileHeaders.empty()) {
            // The client rewrites fields in the mapped header. Tie the file headers
            // to the loaded image using fields that remain stable and the section table.
            IMAGE_DOS_HEADER remoteDos{};
            IMAGE_NT_HEADERS64 remoteNt{};
            if (!readObject(0, remoteDos) || !readObject(dos.e_lfanew, remoteNt))
                return std::unexpected(ScanError::unreadable);
            if (remoteDos.e_magic != dos.e_magic || remoteDos.e_lfanew != dos.e_lfanew ||
                remoteNt.Signature != nt.Signature || remoteNt.FileHeader.TimeDateStamp != nt.FileHeader.TimeDateStamp ||
                remoteNt.FileHeader.NumberOfSections != count ||
                remoteNt.FileHeader.SizeOfOptionalHeader != nt.FileHeader.SizeOfOptionalHeader ||
                remoteNt.OptionalHeader.Magic != opt.Magic || remoteNt.OptionalHeader.SizeOfImage != opt.SizeOfImage)
                return std::unexpected(ScanError::invalid_image);
        }
        size = opt.SizeOfImage;
        for (unsigned i = 0; i < count; ++i) {
            Section section{};
            const auto entry = static_cast<Rva>(table + i * sizeof(section.header));
            if (!readHeader(entry, section.header))
                return std::unexpected(ScanError::unreadable);
            if (!fileHeaders.empty()) {
                IMAGE_SECTION_HEADER remote{};
                if (!readObject(entry, remote)) return std::unexpected(ScanError::unreadable);
                const auto& disk = section.header;
                if (std::memcmp(disk.Name, remote.Name, IMAGE_SIZEOF_SHORT_NAME) != 0 ||
                    disk.VirtualAddress != remote.VirtualAddress || disk.Misc.VirtualSize != remote.Misc.VirtualSize ||
                    disk.Characteristics != remote.Characteristics)
                    return std::unexpected(ScanError::invalid_image);
            }
            const auto start = section.header.VirtualAddress;
            const auto length = SectionSpan(section.header);
            if (!length) continue;
            if (start < opt.SizeOfHeaders || start >= size || length > size - start)
                return std::unexpected(ScanError::invalid_image);
            sections.push_back(section);
        }
        std::ranges::sort(sections, {}, [](const auto& section) { return section.header.VirtualAddress; });
        for (std::size_t i = 1; i < sections.size(); ++i) {
            const auto& prev = sections[i - 1].header;
            if (prev.VirtualAddress + SectionSpan(prev) > sections[i].header.VirtualAddress)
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

    const RuntimeFunction* functionBeginning(Rva begin) const {
        const auto it = std::ranges::lower_bound(functions, begin, {}, &RuntimeFunction::begin);
        return it != functions.end() && it->begin == begin ? &*it : nullptr;
    }

    const RuntimeFunction* chainedParent(const RuntimeFunction& function) const {
        std::array<std::uint8_t, 4> header{};
        const auto* section = sectionAt(function.unwind, header.size());
        if (!section || !section->has(IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_WRITE) ||
            !readAt(function.unwind, header))
            return nullptr;
        const unsigned version = header[0] & 7;
        constexpr unsigned chainInfo = 4;
        if ((version != 1 && version != 2) || header[0] >> 3 != chainInfo) return nullptr;
        // Two-byte unwind-code slots are padded to an even count before the chained entry.
        const auto offset = static_cast<Rva>(header.size()) + ((header[2] + 1u) & ~1u) * 2;
        if (!section->contains(function.unwind, offset + sizeof(RuntimeFunction))) return nullptr;
        RuntimeFunction chain{};
        if (!readObject(function.unwind + offset, chain)) return nullptr;
        const auto* parent = functionBeginning(chain.begin);
        return parent && *parent == chain && parent->end <= function.begin ? parent : nullptr;
    }
};

struct CodeSection {
    Bytes bytes;
    Rva begin;

    Bytes from(Rva rva) const {
        if (rva < begin || rva - begin >= bytes.size()) return {};
        return bytes.subspan(rva - begin);
    }

    Bytes function(const RuntimeFunction& frame) const {
        const auto tail = from(frame.begin);
        const auto size = frame.end - frame.begin;
        return tail.size() >= size ? tail.first(size) : Bytes{};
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

bool WritesRegister(const ZydisDecodedInstruction& instruction,
                    const ZydisDecodedOperand* operands, ZydisRegister reg) {
    return std::ranges::any_of(std::span(operands, instruction.operand_count), [=](const auto& operand) {
        return operand.type == ZYDIS_OPERAND_TYPE_REGISTER &&
               (operand.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) &&
               ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, operand.reg.value) == reg;
    });
}

Rva GetterRegion(const Image& image, const CodeSection& code, const ZydisDecoder& decoder, Rva getter,
                 bool& unreadable) {
    const auto* section = image.sectionAt(code.begin, 1);
    if (!section || !section->contains(getter, 1)) return 0;
    std::array<std::uint8_t, ZYDIS_MAX_INSTRUCTION_LENGTH * 2> buffer{};
    const auto remaining = SectionSpan(section->header) - (getter - section->header.VirtualAddress);
    const auto size = std::min<std::size_t>(buffer.size(), remaining);
    auto target = std::span(buffer).first(size);
    if (!image.readAt(getter, target)) {
        unreadable = true;
        return 0;
    }
    Bytes bytes = target;
    ZydisDecodedInstruction inst{};
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, bytes.data(), bytes.size(), &inst, ops)) ||
        inst.mnemonic != ZYDIS_MNEMONIC_MOV || inst.operand_count_visible != 2 ||
        !Register(ops[0], ZYDIS_REGISTER_EAX) || !RipRelative(ops[1], 32))
        return 0;
    const auto rva = Target(inst, ops[1], getter);
    bytes = bytes.subspan(inst.length);
    if (!rva || !image.writable(*rva, sizeof(Rva)) ||
        !ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, bytes.data(), bytes.size(), &inst, ops)) ||
        inst.mnemonic != ZYDIS_MNEMONIC_RET || inst.operand_count_visible != 0)
        return 0;
    return *rva;
}

bool NonvolatileGpr(ZydisRegister reg) {
    switch (reg) {
    case ZYDIS_REGISTER_RBX: case ZYDIS_REGISTER_RBP: case ZYDIS_REGISTER_RSI: case ZYDIS_REGISTER_RDI:
    case ZYDIS_REGISTER_R12: case ZYDIS_REGISTER_R13: case ZYDIS_REGISTER_R14: case ZYDIS_REGISTER_R15:
        return true;
    default:
        return false;
    }
}

bool SetsRegionConstant(const ZydisDecodedInstruction& inst, const ZydisDecodedOperand* ops, ZydisRegister reg) {
    return inst.mnemonic == ZYDIS_MNEMONIC_MOV && inst.operand_count_visible == 2 &&
           Register(ops[0], reg) && ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[1].imm.value.u == 5;
}

bool RegionConstantAtComparison(const Image& image, const CodeSection& code, const RuntimeFunction& cold,
                                const ZydisDecoder& decoder, Rva call, Rva compare, ZydisRegister reg,
                                bool& unreadable) {
    const auto enclosing = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, reg);
    if (!NonvolatileGpr(enclosing)) return false;

    // A split function can set the comparison constant in its main body and
    // use it in a cold block. Require an unwind-linked fragment and a decoded edge.
    const auto* parent = image.chainedParent(cold);
    if (!parent) return false;
    const auto* body = image.functionBeginning(parent->end);
    if (!body || body->end > cold.begin || image.chainedParent(*body) != parent) return false;
    const auto* section = image.sectionAt(cold.begin, 1);
    const auto bodySize = body->end - body->begin;
    if (!section || !section->contains(body->begin, bodySize)) return false;
    std::vector<std::uint8_t> bodyBytes(bodySize);
    if (!image.readAt(body->begin, bodyBytes)) {
        unreadable = true;
        return false;
    }

    bool isFive = false;
    Rva branchTarget = body->begin;
    for (Bytes bytes = bodyBytes; !bytes.empty();) {
        ZydisDecodedInstruction inst{};
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, bytes.data(), bytes.size(), &inst, ops))) return false;
        const auto ip = body->end - static_cast<Rva>(bytes.size());
        bytes = bytes.subspan(inst.length);
        if (WritesRegister(inst, ops, enclosing)) isFive = ip >= branchTarget && SetsRegionConstant(inst, ops, reg);
        const auto category = inst.meta.category;
        if (category == ZYDIS_CATEGORY_COND_BR || category == ZYDIS_CATEGORY_UNCOND_BR) {
            if (ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE || !ops[0].imm.is_relative) return false;
            const auto dest = Target(inst, ops[0], ip);
            if (!dest) return false;
            if (*dest == cold.begin) break;
            if (category == ZYDIS_CATEGORY_UNCOND_BR || *dest <= ip) return false;
            branchTarget = std::max(branchTarget, *dest);
        }
        if (category == ZYDIS_CATEGORY_RET || bytes.empty()) return false;
    }
    if (!isFive) return false;

    auto bytes = code.from(cold.begin).first(compare - cold.begin);
    while (!bytes.empty()) {
        ZydisDecodedInstruction inst{};
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, bytes.data(), bytes.size(), &inst, ops)) ||
            WritesRegister(inst, ops, enclosing) || inst.meta.category == ZYDIS_CATEGORY_UNCOND_BR ||
            inst.meta.category == ZYDIS_CATEGORY_RET)
            return false;
        const auto ip = compare - static_cast<Rva>(bytes.size());
        if (inst.meta.category == ZYDIS_CATEGORY_COND_BR && ip < call) {
            if (ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE || !ops[0].imm.is_relative) return false;
            const auto dest = Target(inst, ops[0], ip);
            if (!dest || (*dest > call && *dest <= compare)) return false;
        }
        bytes = bytes.subspan(inst.length);
    }
    return true;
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
    const Image& image, const CodeSection& section, const RuntimeFunction& function, const ZydisDecoder& decoder,
    const ClientOffsets& fallback, std::optional<Registration>& match) {
    const auto code = section.function(function);
    // A function with no candidate store cannot pass registration validation.
    auto remaining = code;
    while (!remaining.empty()) {
        const auto* store = static_cast<const std::uint8_t*>(std::memchr(remaining.data(), 0x88, remaining.size()));
        if (!store) return {};
        remaining = remaining.subspan(store - remaining.data());
        if (Matches(remaining, storePattern)) break;
        remaining = remaining.subspan(1);
    }
    if (remaining.empty()) return {};

    std::vector<std::pair<Rva, Rva>> references;
    std::vector<Registration> candidates;
    Rva signature = 0;
    Rva signatureRegion = 0;
    bool comparedToFive = false;
    Rva comparedRegion = 0;
    std::optional<Rva> eaxCall;
    Rva eaxCallSite = 0;

    for (std::size_t pos = 0; pos < code.size();) {
        ZydisDecodedInstruction inst{};
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
        const auto tail = code.subspan(pos);
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, tail.data(), tail.size(), &inst, ops))) break;
        const auto ip = function.begin + static_cast<Rva>(pos);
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
        if (signature && (WritesRegister(inst, ops, ZYDIS_REGISTER_RBX) ||
                          category == ZYDIS_CATEGORY_UNCOND_BR || category == ZYDIS_CATEGORY_RET))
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
        if (inst.mnemonic == ZYDIS_MNEMONIC_CMP && inst.operand_count_visible == 2 && ops[0].size == 32) {
            if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[1].imm.value.u == 5) {
                const bool rip = RipRelative(ops[0], 32);
                comparedRegion = rip ? Target(inst, ops[0], ip).value_or(0) : 0;
                comparedToFive = ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER ||
                                 (rip && image.writable(comparedRegion, sizeof(Rva)));
            } else if (eaxCall && Register(ops[0], ZYDIS_REGISTER_EAX) &&
                       ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                bool unreadable = false;
                comparedRegion = GetterRegion(image, section, decoder, *eaxCall, unreadable);
                comparedToFive = comparedRegion &&
                    RegionConstantAtComparison(image, section, function, decoder, eaxCallSite, ip, ops[1].reg.value,
                                               unreadable);
                if (unreadable) return std::unexpected(ScanError::unreadable);
            }
        }
        if (category == ZYDIS_CATEGORY_CALL) {
            eaxCall = ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[0].imm.is_relative ?
                      Target(inst, ops[0], ip) : std::nullopt;
            eaxCallSite = ip;
        } else if (eaxCall && (WritesRegister(inst, ops, ZYDIS_REGISTER_RAX) ||
                               category == ZYDIS_CATEGORY_UNCOND_BR || category == ZYDIS_CATEGORY_RET)) {
            eaxCall.reset();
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

std::expected<ResolvedOffsets, ScanError> ValidateConfiguredOffsets(
    const MemoryReader& read, std::uintptr_t base, const ClientOffsets& configured, Bytes fileHeaders) {
    Image image{{}, {}, read, base, fileHeaders};
    if (const auto loaded = image.load(); !loaded) return std::unexpected(loaded.error());
    if (!configured.sig_rva || !configured.svc_rva || configured.uncensor_rva < serviceDelta ||
        configured.uncensor_rva - serviceDelta != configured.svc_rva ||
        configured.svc_rva % alignof(std::uintptr_t) || !image.writable(configured.uncensor_rva, 1) ||
        image.sectionAt(configured.svc_rva, sizeof(std::uintptr_t)) != image.sectionAt(configured.uncensor_rva, 1))
        return std::unexpected(ScanError::no_match);

    auto fn = std::ranges::upper_bound(image.functions, configured.sig_rva, {}, &RuntimeFunction::begin);
    if (fn == image.functions.begin() || configured.sig_rva >= (--fn)->end)
        return std::unexpected(ScanError::no_match);
    const auto length = fn->end - fn->begin;
    const auto* section = image.sectionAt(fn->begin, length);
    if (!section || !section->has(IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_WRITE))
        return std::unexpected(ScanError::no_match);
    if (length > sectionSizeLimit) return std::unexpected(ScanError::invalid_image);

    std::vector<std::uint8_t> body(length);
    if (!image.readAt(fn->begin, body)) return std::unexpected(ScanError::unreadable);
    ZydisDecoder decoder{};
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    std::optional<Registration> match;
    if (const auto status = InspectFunction(image, {body, fn->begin}, *fn, decoder, configured, match); !status)
        return std::unexpected(status.error());
    if (!match || match->sig != configured.sig_rva || match->dest != configured.uncensor_rva)
        return std::unexpected(ScanError::no_match);

    ResolvedOffsets result{configured};
    if (image.writable(match->region, sizeof(std::uint32_t))) result.offsets.region_rva = match->region;
    if (!image.writable(result.offsets.region_rva, sizeof(std::uint32_t))) result.offsets.region_rva = 0;
    if (configured.svc_value_off < serviceValueBegin || configured.svc_value_off > serviceValueEnd ||
        configured.svc_value_off % alignof(std::uint32_t)) result.offsets.svc_value_off = 0;
    return result;
}

std::expected<ResolvedOffsets, ScanError> ScanOffsets(
    const MemoryReader& read, std::uintptr_t base, const ClientOffsets& fallback, Bytes fileHeaders) {
    Image image{{}, {}, read, base, fileHeaders};
    if (const auto loaded = image.load(); !loaded) return std::unexpected(loaded.error());
    ZydisDecoder decoder{};
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    std::optional<Registration> match;
    bool foundCode = false;
    constexpr Rva chunkSize = 1024 * 1024;
    constexpr Rva lookahead = static_cast<Rva>(std::size(setPattern) - 1);
    std::vector<std::uint8_t> chunk;
    std::vector<std::uint8_t> functionBytes;
    for (const auto& section : image.sections) {
        if (!section.has(IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_WRITE))
            continue;
        foundCode = true;
        const auto start = section.header.VirtualAddress;
        const Rva size = SectionSpan(section.header);
        if (size > sectionSizeLimit)
            return std::unexpected(ScanError::invalid_image);

        Rva inspectedEnd = start;
        for (Rva offset = 0; offset < size; offset += chunkSize) {
            const auto length = std::min(chunkSize, size - offset);
            chunk.resize(std::min(length + lookahead, size - offset));
            const auto begin = start + offset;
            if (!image.readAt(begin, chunk)) return std::unexpected(ScanError::unreadable);

            // Include lookahead for a signature split across two reads. Decode each
            // candidate function from its unwind entry, once even across chunks.
            Rva cursor = inspectedEnd > begin ? inspectedEnd - begin : 0;
            while (cursor < length) {
                const auto* anchor = static_cast<const std::uint8_t*>(
                    std::memchr(chunk.data() + cursor, 0x0F, length - cursor));
                if (!anchor) break;
                const auto at = static_cast<Rva>(anchor - chunk.data());
                cursor = at + 1;
                if (!Matches(Bytes{chunk}.subspan(at), setPattern)) continue;
                const auto ip = begin + at;
                auto fn = std::ranges::upper_bound(image.functions, ip, {}, &RuntimeFunction::begin);
                if (fn == image.functions.begin() || ip >= (--fn)->end ||
                    !section.contains(fn->begin, fn->end - fn->begin))
                    continue;

                const CodeSection buffered{chunk, begin};
                auto body = buffered.function(*fn);
                if (body.empty()) {
                    functionBytes.resize(fn->end - fn->begin);
                    if (!image.readAt(fn->begin, functionBytes)) return std::unexpected(ScanError::unreadable);
                    body = functionBytes;
                }
                const CodeSection code{body, fn->begin};
                if (auto status = InspectFunction(image, code, *fn, decoder, fallback, match); !status)
                    return std::unexpected(status.error());
                inspectedEnd = fn->end;
                cursor = fn->end - begin;
            }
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
