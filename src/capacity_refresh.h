#pragma once
#include "ata_transport.h"

namespace {

// Fresh SCSI READ CAPACITY(10), rather than IOCTL_STORAGE_READ_CAPACITY, whose
// result can be the value cached during initialisation. Supported disks fit LBA28.
std::optional<std::uint64_t> ReadBridgeCapacity(HANDLE disk) {
    SptdWithSense packet{};
    alignas(4096) std::array<UCHAR, 8> data{};
    packet.request.Length = sizeof(SCSI_PASS_THROUGH_DIRECT);
    packet.request.CdbLength = 10;
    packet.request.SenseInfoLength = static_cast<UCHAR>(kSenseSize);
    packet.request.DataIn = SCSI_IOCTL_DATA_IN;
    packet.request.DataTransferLength = static_cast<ULONG>(data.size());
    packet.request.TimeOutValue = 10;
    packet.request.DataBuffer = data.data();
    packet.request.SenseInfoOffset = offsetof(SptdWithSense, sense);
    packet.request.Cdb[0] = 0x25;
    DWORD returned = 0;
    if (!DeviceIoControl(disk, IOCTL_SCSI_PASS_THROUGH_DIRECT, &packet, sizeof(packet),
                         &packet, sizeof(packet), &returned, nullptr) ||
        packet.request.ScsiStatus != 0 || packet.request.DataTransferLength != data.size()) {
        std::cout << "Fresh bridge READ CAPACITY unavailable; requiring Windows disk-length verification.\n";
        return std::nullopt;
    }
    const auto read32 = [&](int offset) {
        return (static_cast<std::uint32_t>(data[offset]) << 24) |
               (static_cast<std::uint32_t>(data[offset + 1]) << 16) |
               (static_cast<std::uint32_t>(data[offset + 2]) << 8) | data[offset + 3];
    };
    const auto lastLba = read32(0), blockBytes = read32(4);
    if (lastLba == UINT32_MAX || blockBytes != 512) {
        std::cout << "Bridge returned an unsupported READ CAPACITY response.\n";
        return std::uint64_t{0}; // A response was received, but must not be accepted as a match.
    }
    return (static_cast<std::uint64_t>(lastLba) + 1) * blockBytes;
}

int RefreshDiskCapacity(unsigned int number, const std::string& serial) {
    const auto path = PhysicalDrivePath(number);
    HANDLE disk = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (disk == INVALID_HANDLE_VALUE) {
        std::cerr << "Cannot open disk for capacity refresh: " << WindowsErrorMessage(GetLastError()) << "\n";
        return 100;
    }
    const auto stop = [&](int code, const char* message) {
        std::cerr << message << "\n";
        CloseHandle(disk);
        return code;
    };
    const auto bus = QueryBusType(disk);
    if (!bus || *bus != BusTypeUsb || IsWindowsSystemDisk(number) || !IsDiskOffline(disk))
        return stop(101, "REFUSED: capacity refresh requires the selected non-system USB disk offline.");
    alignas(4096) std::array<UCHAR, kIdentifySize> identify{};
    if (!RunIdentify(disk, identify) ||
        NormalizeSerialForComparison(IdentifyString(identify, 10, 10)) != NormalizeSerialForComparison(serial))
        return stop(102, "REFUSED: ATA identity or serial validation failed before refresh.");
    const auto sectors = CurrentAddressableSectors(identify);
    const auto native = QueryCredibleNativeSectors(disk, sectors);
    if (!native || !sectors || sectors > *native || *native > 0x10000000ULL)
        return stop(103, "REFUSED: inconsistent or unsupported ATA capacity.");
    const auto expectedBytes = sectors * 512;
    std::cout << "CAPACITY REFRESH (no power cycle)\n  ATA visible bytes: " << expectedBytes << "\n";
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD returned = 0;
        DISK_GEOMETRY geometry{};
        if (!DeviceIoControl(disk, IOCTL_DISK_UPDATE_DRIVE_SIZE, nullptr, 0,
                             &geometry, sizeof(geometry), &returned, nullptr)) {
            std::cout << "Drive-size refresh returned Windows error " << GetLastError() << ".\n";
        }
        if (!DeviceIoControl(disk, IOCTL_DISK_UPDATE_PROPERTIES, nullptr, 0,
                             nullptr, 0, &returned, nullptr)) {
            std::cout << "Disk-property refresh returned Windows error " << GetLastError() << ".\n";
        }
        // Re-open after re-enumeration and revalidate identity, state and ATA capacity.
        CloseHandle(disk);
        disk = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (disk == INVALID_HANDLE_VALUE) {
            std::cerr << "Disk unavailable after refresh; re-identify it before proceeding.\n";
            return 104;
        }
        identify.fill(0);
        const auto refreshedBus = QueryBusType(disk);
        if (!refreshedBus || *refreshedBus != BusTypeUsb || IsWindowsSystemDisk(number) ||
            !IsDiskOffline(disk) || !RunIdentify(disk, identify) ||
            NormalizeSerialForComparison(IdentifyString(identify, 10, 10)) != NormalizeSerialForComparison(serial) ||
            CurrentAddressableSectors(identify) != sectors)
            return stop(105, "REFUSED: disk identity, offline state or ATA capacity changed during refresh.");
        const auto bridgeBytes = ReadBridgeCapacity(disk);
        GET_LENGTH_INFORMATION length{};
        returned = 0;
        const bool lengthValid = DeviceIoControl(disk, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0,
            &length, sizeof(length), &returned, nullptr) && returned >= sizeof(length) && length.Length.QuadPart > 0;
        std::cout << "  Windows disk bytes: " << (lengthValid ? length.Length.QuadPart : -1) << "\n";
        if (bridgeBytes) std::cout << "  USB/SCSI reported bytes: " << *bridgeBytes << "\n";
        if (bridgeBytes && *bridgeBytes != expectedBytes) {
            return stop(106, "CAPACITY VERIFICATION FAILED: the USB adapter's SCSI capacity differs from ATA. "
                "This path has not demonstrated Windows concealment. Keep the disk offline; do not extend NTFS into the HPA storage region.");
        }
        if (lengthValid && static_cast<std::uint64_t>(length.Length.QuadPart) == expectedBytes) {
            std::cout << "CAPACITY REFRESH PASS - Windows disk length matches ATA visible capacity.\n";
            CloseHandle(disk);
            return 0;
        }
        if (attempt < 2) Sleep(200);
    }
    return stop(107, "CAPACITY VERIFICATION FAILED: Windows still reports a different disk size after refresh. "
        "Keep the disk offline. Reconnect only after a persistent setting was accepted; temporary overrides reset on power loss.");
}

} // namespace
