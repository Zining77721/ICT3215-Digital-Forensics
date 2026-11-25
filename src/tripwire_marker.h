#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace nthtripwire {

constexpr std::uint32_t kSectorBytes = 512;
#pragma pack(push, 1)
struct Marker {
    char magic[8];
    std::uint32_t version;
    std::uint32_t sectorBytes;
    std::uint64_t regionSectors;
    std::uint64_t nativeSectors;
    std::uint8_t salt[16];
    std::uint32_t iterations;
    std::uint8_t deviceBinding[32];
    std::uint8_t reserved[396];
    std::uint8_t authentication[32];
};
#pragma pack(pop)
static_assert(sizeof(Marker) == kSectorBytes, "tripwire marker must occupy one sector");

inline bool LooksLikeMarker(const void* sector) {
    // Treat a torn marker prefix as pending, never fall back to a normal root.
    return std::memcmp(sector, "NTHE", 4) == 0;
}

inline bool ValidShape(const Marker& marker) {
    return std::memcmp(marker.magic, "NTHERASE", 8) == 0 && marker.version == 1 &&
        marker.sectorBytes == kSectorBytes && marker.regionSectors >= 2048 &&
        marker.regionSectors % 2048 == 0 && marker.regionSectors / 2048 <= 131071 &&
        marker.nativeSectors >= marker.regionSectors && marker.nativeSectors <= 0x10000000ULL &&
        marker.iterations >= 100000 && marker.iterations <= 10000000;
}

// Three copies occupy the two filesystem roots and the last reserved sector.
// The last sector is also a fixed discovery anchor when capacity is exposed.
inline std::array<std::uint64_t, 3> MarkerSectors(std::uint64_t sectors) {
    return {sectors - 1, 0, 1};
}

template<class Read, class Write, class Flush>
bool ErasePayloadThenMarkers(std::uint64_t sectors, Read read, Write write, Flush flush) {
    if (sectors < 4) return false;
    constexpr std::uint32_t chunkSectors = 128;
    const std::array<std::uint8_t, chunkSectors * kSectorBytes> zeros{};
    std::array<std::uint8_t, chunkSectors * kSectorBytes> check{};
    // Keep all marker sectors intact until every payload byte has been flushed and verified.
    for (std::uint64_t sector = 2; sector < sectors - 1;) {
        const auto transferSectors = static_cast<std::uint32_t>(std::min<std::uint64_t>(chunkSectors, sectors - 1 - sector));
        if (!write(sector, zeros.data(), transferSectors)) return false;
        sector += transferSectors;
    }
    if (!flush()) return false;
    for (std::uint64_t sector = 2; sector < sectors - 1;) {
        const auto transferSectors = static_cast<std::uint32_t>(std::min<std::uint64_t>(chunkSectors, sectors - 1 - sector));
        if (!read(sector, check.data(), transferSectors) ||
            !std::all_of(check.begin(), check.begin() + transferSectors * kSectorBytes, [](auto byte) { return byte == 0; })) return false;
        sector += transferSectors;
    }
    // Clear the discovery anchor last. Either it remains, or there is no valid vault left.
    for (const auto sector : std::array<std::uint64_t, 3>{0, 1, sectors - 1}) {
        if (!write(sector, zeros.data(), 1) || !flush() || !read(sector, check.data(), 1) ||
            !std::all_of(check.begin(), check.begin() + kSectorBytes, [](auto byte) { return byte == 0; })) return false;
    }
    return true;
}

} // namespace nthtripwire
