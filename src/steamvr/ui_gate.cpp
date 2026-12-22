#include "ui_gate.h"
#include "steamvr/compatibility.h"
#include "steamvr/code.h"
#include "steamvr/image.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <unistd.h>
#include <map>
#include <stdexcept>

namespace ct::steamvr {
namespace {
constexpr uint32_t BeamPattern[] = {0xbd44128b, 0x1e210996, 0x1e210a25};
constexpr uint32_t BeamPattern19[] = {0xbd441293, 0x1e21098b, 0x1e210a2a};
constexpr uint32_t InputPattern[] = {0xf9409021, 0xd63f0020, 0xf9402e77};
constexpr uint32_t BeamPayload[] = {0xa9be47f0, 0xd53b4210, 0xf9000bf0, 0xbd44128b, 0xb9415ff0,
                                    0x10000131, 0xb9400231, 0x6b11021f, 0x54000041, 0x1e2703eb,
                                    0xf9400bf0, 0xd51b4210, 0xa8c247f0, 0x17ec3a4c, 0xffffffff};
constexpr uint32_t InputPayload[] = {0xf9409021, 0xb94006b0, 0x180000b1, 0x6b11021f,
                                     0x54000040, 0x1405bf1b, 0x1405bf1b, 0xffffffff};

const uint32_t (&gate_pattern(GateKind kind, unsigned beam_register))[3] {
    if (kind == GateKind::Input && beam_register == 11)
        return InputPattern;
    if (kind == GateKind::Beam && beam_register == 11)
        return BeamPattern;
    if (kind == GateKind::Beam && beam_register == 19)
        return BeamPattern19;
    throw std::invalid_argument("unsupported native gate kind or register");
}

Bytes instruction_bytes(const uint32_t *words, size_t size) {
    const auto *bytes = reinterpret_cast<const uint8_t *>(words);
    return Bytes(bytes, bytes + size);
}

std::optional<uintptr_t> find_site(const Image &image, GateKind kind, unsigned beam_register) {
    const auto &pattern = gate_pattern(kind, beam_register);
    return image.find_unique(pattern, sizeof(pattern));
}
} // namespace
uint32_t aarch64_branch(uintptr_t source, uintptr_t destination) {
    if (source % 4 || destination % 4 ||
        (destination >= source ? destination - source >= (1u << 27)
                               : source - destination > (1u << 27)))
        throw std::invalid_argument("AArch64 branch target out of range");
    const int64_t delta =
        destination >= source ? int64_t(destination - source) : -int64_t(source - destination);
    return 0x14000000u | (uint32_t(delta / 4) & 0x3ffffffu);
}
GateLayout place_gate(GateKind kind, uintptr_t site, uintptr_t cave, unsigned beam_register) {
    if (site > UINTPTR_MAX - 12 || cave > UINTPTR_MAX - 60)
        throw std::invalid_argument("native gate address overflow");
    const auto &pattern = gate_pattern(kind, beam_register);
    const bool beam = kind == GateKind::Beam;
    const auto redirect = aarch64_branch(site, cave);
    GateLayout layout{kind,
                      site,
                      cave,
                      instruction_bytes(pattern, 4),
                      instruction_bytes(pattern + 1, 8),
                      instruction_bytes(&redirect, 4),
                      beam ? instruction_bytes(BeamPayload, sizeof(BeamPayload))
                           : instruction_bytes(InputPayload, sizeof(InputPayload)),
                      beam ? 56u : 28u,
                      beam ? 64u : 16u};
    if (beam_register == 19) {
        std::memcpy(layout.payload.data() + 12, pattern, 4);
        constexpr uint32_t clear = 0x1e2703f3;
        std::memcpy(layout.payload.data() + 36, &clear, 4);
    }
    auto relocate = [&](size_t offset, uintptr_t target) {
        const auto branch = aarch64_branch(cave + offset, site + target);
        std::memcpy(layout.payload.data() + offset, &branch, 4);
    };
    if (kind == GateKind::Input) {
        relocate(20, 4);
        relocate(24, 8);
    } else
        relocate(52, 4);
    return layout;
}
namespace {
GateLayout resolve_site(const Image &image, GateKind kind, uintptr_t site, const char *expected,
                        unsigned beam_register, const char *alternate = nullptr) {
    const uintptr_t before = kind == GateKind::Input ? 44 : 64;
    if (site < before)
        throw std::runtime_error("native gate context is outside the image");
    if (!expected)
        throw std::invalid_argument("native gate signature is unavailable");
    const auto signature = steamvr::code_signature(image.at(site - before, 128, true), 128);
    if (signature != expected && (!alternate || signature != alternate))
        throw std::runtime_error("native gate context signature mismatch");
    const auto page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0)
        throw std::runtime_error("native page size is unavailable");
    const auto cave = image.padding(
        kind == GateKind::Input,
        kind == GateKind::Input ? sizeof(InputPayload) : sizeof(BeamPayload), size_t(page_size));
    return place_gate(kind, site, cave, beam_register);
}
} // namespace

GateLayout resolve_gate_reviewed(GateKind kind, const std::string &bytes, const char *expected,
                                 unsigned beam_register = 11, const char *alternate = nullptr) {
    const Image image(bytes);
    const auto site = find_site(image, kind, beam_register);
    if (!site)
        throw std::runtime_error("Native instruction signature is unavailable");
    return resolve_site(image, kind, *site, expected, beam_register, alternate);
}
GateLayout resolve_beam_reviewed(const std::string &bytes,
                                 const std::vector<BeamContract> &contracts) {
    steamvr::Image image(bytes);
    std::optional<GateLayout> result;
    std::map<unsigned, std::optional<uintptr_t>> sites;
    std::map<std::pair<uintptr_t, size_t>, std::string> signatures;
    for (const auto &contract : contracts) {
        auto [entry, first_scan] = sites.try_emplace(contract.beam_register);
        if (first_scan)
            entry->second = find_site(image, GateKind::Beam, contract.beam_register);
        const auto found = entry->second;
        if (!found)
            continue;
        const auto site = *found;
        if (site < contract.before || !contract.signature || contract.size < 0x70 ||
            contract.size > 16384 || contract.size % 4 || contract.before > contract.size - 12)
            continue;
        const auto start = site - contract.before;
        auto [signature, first_hash] = signatures.try_emplace(std::pair{start, contract.size});
        if (first_hash)
            signature->second = code_signature(image.at(start, contract.size, true), contract.size);
        if (signature->second != contract.signature)
            continue;
        if (result)
            throw std::runtime_error("ambiguous native beam contract");
        const auto body = image.at(start, contract.size, true);
        uint32_t frame, initialize, store;
        std::memcpy(&frame, body, 4);
        std::memcpy(&initialize, body + 0x68, 4);
        std::memcpy(&store, body + 0x6c, 4);
        const auto frame_size = (frame >> 10) & 0xfff;
        const auto slot = ((store >> 10) & 0xfff) * 4;
        if ((frame & 0xffc003ff) != 0xd10003ff || initialize != 0x12800000 ||
            (store & 0xffc003ff) != 0xb90003e0 || slot + 4 > frame_size || slot + 32 > 0x3ffc)
            throw std::runtime_error("native beam stack layout changed");
        result =
            resolve_site(image, GateKind::Beam, site, contract.context, contract.beam_register);
        const uint32_t load = 0xb94003f0 | (((slot + 32) / 4) << 10);
        std::memcpy(result->payload.data() + 16, &load, 4);
    }
    if (!result)
        throw UnsupportedBeamLayout();
    return *result;
}
GateLayout resolve_gate_layout(GateKind kind, const std::string &bytes) {
    if (kind == GateKind::Input)
        return resolve_gate_reviewed(
            kind, bytes, "790dac44ec743f59cb5f9d8498de276e4fb8969228ee2e205c7f416591e30db8", 11,
            "2249f7e44410741a5a5f3b7efe9fbdfa4e5b0f4201c8f7e0ecb517f0c4a000bc");
    if (kind != GateKind::Beam)
        throw std::invalid_argument("unknown native gate kind");
    return resolve_beam_reviewed(
        bytes, {{0xc30, 8248, "5b41ef23f2f75fcb08bf07951aab21198c1b2e930b6650d56195cc7390f72b98",
                 "0ac3c32eda0053d2026c612513a70f53f5fb152baf761e8bc8a38e34e4ddd3e9"},
                {0xc38, 8256, "31ba833270ee0fdba8acfdaadce9bd33ecbefc51e80035d822fd1c4a02ec2552",
                 "274ec840321f1525d5747ee8c3292852111e7d5059a13534f854542e50858de8"},
                {0xc38, 8256, "b78a9ee5aa4e18e1237ac6f8d292e024dae968e045dc4c15ceb51b139cbe428a",
                 "274ec840321f1525d5747ee8c3292852111e7d5059a13534f854542e50858de8"},
                {0xc38, 8256, "3ddd92bb1250dacb7563e26d7165f6157f34b2c5f29de3cb38a7abf96b31a89f",
                 "274ec840321f1525d5747ee8c3292852111e7d5059a13534f854542e50858de8"},
                {0xc38, 8256, "18c8a0ea8824b18c8725176cfd2a5e09986c16d1aa07248d58d81a82d20aced6",
                 "274ec840321f1525d5747ee8c3292852111e7d5059a13534f854542e50858de8"},
                {0xbcc, 8116, "5b095a997f7fc6d06c29da69988d62a17f7c94fd0882440a79c1d742e85422fb",
                 "d9018d435580f9b9ac0daba202718e8a9222866cb16e3c0144be1f8a4cb21e71", 19}});
}
void validate_gate_mappings(const GateLayout &layout, uintptr_t base,
                            const std::vector<MemoryMapping> &mappings) {
    const auto kind = layout.kind;
    const auto &binary = kind == GateKind::Input ? steamvr::compatibility::SteamWebHelper
                                                 : steamvr::compatibility::Compositor;
    const auto count = std::count_if(mappings.begin(), mappings.end(), [&](const auto &mapping) {
        return mapping.path == binary.path && !mapping.offset && mapping.readable &&
               mapping.executable && !mapping.writable && mapping.private_mapping &&
               mapping.first == base;
    });
    if (count != 1)
        throw std::runtime_error("expected one executable zero-offset mapping");
    if (base > UINTPTR_MAX - std::max(layout.site + 12, layout.cave + layout.payload.size()))
        throw std::invalid_argument("native gate address overflow");
    for (const auto &range : std::array<std::pair<uintptr_t, size_t>, 2>{
             {{layout.site, 12}, {layout.cave, layout.payload.size()}}})
        if (!std::any_of(mappings.begin(), mappings.end(), [&](const auto &mapping) {
                return mapping.path == binary.path && mapping.readable && mapping.executable &&
                       !mapping.writable && mapping.private_mapping &&
                       mapping.first >= mapping.offset && mapping.first - mapping.offset == base &&
                       mapping.contains(base + range.first, range.second);
            }))
            throw std::runtime_error("patch range is outside the pinned RX mapping");
}
} // namespace ct::steamvr
