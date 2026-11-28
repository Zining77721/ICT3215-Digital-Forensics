#pragma once
#include "ata_transport.h"

namespace {

// Uses the same ATA identity and layout guards as the hardware executable.
struct PhysicalStoreTarget {
    unsigned int disk{};
    std::uint64_t sizeMiB{};
    std::string serial;
};

// Caller owns the returned exclusive handle. No data is changed by this function.
HANDLE OpenVaultRegion(const PhysicalStoreTarget& target,
                       std::uint64_t& baseSector, std::uint64_t& sectors) {
    if (target.disk > 63 || target.serial.empty() || target.sizeMiB == 0 ||
        target.sizeMiB > 131071) return INVALID_HANDLE_VALUE;
    HANDLE handle = CreateFileW(PhysicalDrivePath(target.disk).c_str(),
        GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_NOT_READY || error == ERROR_DEVICE_NOT_CONNECTED ||
            error == ERROR_FILE_NOT_FOUND || error == ERROR_DEV_NOT_EXIST ||
            error == ERROR_GEN_FAILURE || error == ERROR_IO_DEVICE || error == ERROR_SHARING_VIOLATION)
            std::cerr << "NTH_SESSION_NEEDS_OPEN\n";
        std::cerr << "NTH_DIRECT_SESSION_INVALID\n";
        std::cerr << "Cannot exclusively open offline disk: "
                  << WindowsErrorMessage(error) << "\n";
        return handle;
    }
    const auto refuse = [&](const char* message, bool tryReopen = false) {
        if (tryReopen) std::cerr << "NTH_SESSION_NEEDS_OPEN\n";
        std::cerr << "NTH_DIRECT_SESSION_INVALID\n";
        std::cerr << "REFUSED: " << message << "\n";
        CloseHandle(handle);
        return INVALID_HANDLE_VALUE;
    };
    const auto bus = QueryBusType(handle);
    if (!bus || *bus == BusTypeUnknown)
        return refuse("Windows could not verify the disk's USB connection.", true);
    if (*bus != BusTypeUsb) return refuse("direct access requires a USB disk.");
    const auto system = QueryWindowsSystemDisk(target.disk);
    if (!system) return refuse("Windows could not verify which disk holds the system volume.", true);
    if (*system) return refuse("direct access to the Windows system disk is refused.");
    const auto offline = QueryDiskOffline(handle);
    if (!offline) return refuse("could not verify the Windows offline state.", true);
    if (!*offline) return refuse("the drive is online. Use Open vault to take it offline.", true);
    alignas(4096) std::array<UCHAR, kIdentifySize> identify{};
    if (!RunIdentify(handle, identify)) return refuse("ATA identity unavailable.", true);
    if (NormalizeSerialForComparison(IdentifyString(identify, 10, 10)) !=
        NormalizeSerialForComparison(target.serial))
        return refuse("ATA serial changed or does not match.");
    const auto current = CurrentAddressableSectors(identify);
    const auto native = QueryCredibleNativeSectors(handle, current);
    if (!native) return refuse("native ATA capacity could not be verified. Reopen HPA files before continuing.", true);
    if (*native > 0x10000000ULL || !(IdentifyWord(identify, 82) & (1u << 10)))
        return refuse("this drive does not meet the supported HPA capacity/feature requirements.");
    if (current != *native) {
        std::cerr << "  ATA current sectors: " << current << "\n"
                  << "  ATA native sectors: " << *native << "\n";
        return refuse("the vault is hidden or drive capacity changed. No file operation was started. Use Open vault again.",
                      current < *native && *native - current == target.sizeMiB * 2048ULL);
    }
    sectors = target.sizeMiB * 2048ULL;
    if (sectors >= *native) return refuse("HPA storage must be smaller than the disk.");
    baseSector = *native - sectors;
    const auto layout = QueryDiskLayout(handle);
    if (!layout.querySucceeded) return refuse("Windows could not query the disk layout.", true);
    if (layout.logicalSectorBytes != 512 ||
        (layout.style != PARTITION_STYLE_MBR && layout.style != PARTITION_STYLE_RAW))
        return refuse("direct access requires a 512-byte-sector RAW/MBR layout.");
    const auto lastEnd = (layout.lastPartitionEndBytes + 511) / 512;
    if (lastEnd && (lastEnd > baseSector || baseSector - lastEnd < 2048))
        return refuse("a partition overlaps the HPA storage region or its 1 MiB safety gap.");
    return handle;
}

} // namespace
