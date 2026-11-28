#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#include <ntddscsi.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr std::size_t kSenseSize = 64;
constexpr std::size_t kIdentifySize = 512;

struct SptdWithSense {
    SCSI_PASS_THROUGH_DIRECT request{};
    ULONG alignmentFiller{};
    UCHAR sense[kSenseSize]{};
};

struct AtaResultDescriptor {
    bool found{};
    bool extend{};
    std::uint8_t error{};
    std::uint8_t status{};
    std::uint8_t device{};
    std::uint8_t sectorCountLow{};
    std::uint8_t sectorCountHigh{};
    std::uint8_t lbaLow{};
    std::uint8_t lbaMid{};
    std::uint8_t lbaHigh{};
    std::uint8_t lbaLowHigh{};
    std::uint8_t lbaMidHigh{};
    std::uint8_t lbaHighHigh{};
};

struct CommandResult {
    bool ioctlSucceeded{};
    DWORD windowsError{};
    UCHAR scsiStatus{};
    DWORD bytesReturned{};
    ULONG dataTransferred{};
    std::array<UCHAR, kSenseSize> sense{};
};

struct DcoIdentifyResult {
    bool succeeded{};
    bool checksumPresent{};
    bool checksumValid{};
    std::uint16_t revision{};
    std::uint64_t maximumLbaField{};
};

struct DiskLayoutSummary {
    bool querySucceeded{};
    PARTITION_STYLE style{PARTITION_STYLE_RAW};
    DWORD partitionCount{};
    std::uint64_t lastPartitionEndBytes{};
    DWORD logicalSectorBytes{512};
};

std::string WindowsErrorMessage(DWORD error) {
    LPSTR buffer = nullptr;
    const DWORD length = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, 0, reinterpret_cast<LPSTR>(&buffer), 0, nullptr);
    std::string result = length && buffer ? std::string(buffer, length) : "unknown error";
    if (buffer) {
        LocalFree(buffer);
    }
    while (!result.empty() && std::isspace(static_cast<unsigned char>(result.back()))) {
        result.pop_back();
    }
    return result;
}

std::wstring PhysicalDrivePath(unsigned int diskNumber) {
    return L"\\\\.\\PhysicalDrive" + std::to_wstring(diskNumber);
}

std::string DescriptorString(const std::vector<std::uint8_t>& buffer, DWORD offset) {
    if (offset == 0 || offset == static_cast<DWORD>(-1) || offset >= buffer.size()) {
        return {};
    }
    const char* start = reinterpret_cast<const char*>(buffer.data() + offset);
    const std::size_t maximum = buffer.size() - offset;
    std::size_t length = 0;
    while (length < maximum && start[length] != '\0') {
        ++length;
    }
    std::string value(start, length);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    return value;
}

const char* BusTypeName(STORAGE_BUS_TYPE type) {
    switch (type) {
        case BusTypeAta: return "ATA";
        case BusTypeSata: return "SATA";
        case BusTypeUsb: return "USB";
        case BusTypeScsi: return "SCSI";
        case BusTypeNvme: return "NVMe";
        case BusTypeSas: return "SAS";
        case BusTypeVirtual: return "Virtual";
        case BusTypeFileBackedVirtual: return "File-backed virtual";
        default: return "Other/unknown";
    }
}

bool PrintDeviceDescription(HANDLE device, unsigned int diskNumber) {
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;

    std::vector<std::uint8_t> buffer(4096);
    DWORD returned = 0;
    if (!DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
                         buffer.data(), static_cast<DWORD>(buffer.size()), &returned,
                         nullptr)) {
        return false;
    }

    const auto* descriptor =
        reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buffer.data());
    const auto vendor = DescriptorString(buffer, descriptor->VendorIdOffset);
    const auto product = DescriptorString(buffer, descriptor->ProductIdOffset);
    const auto revision = DescriptorString(buffer, descriptor->ProductRevisionOffset);
    const auto serial = DescriptorString(buffer, descriptor->SerialNumberOffset);

    GET_LENGTH_INFORMATION lengthInfo{};
    DWORD lengthReturned = 0;
    const bool hasLength = DeviceIoControl(
        device, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0, &lengthInfo, sizeof(lengthInfo),
        &lengthReturned, nullptr) != FALSE;

    std::cout << "PhysicalDrive" << diskNumber << "  bus="
              << BusTypeName(descriptor->BusType);
    if (hasLength) {
        const double gib = static_cast<double>(lengthInfo.Length.QuadPart) /
                           (1024.0 * 1024.0 * 1024.0);
        std::cout << "  size=" << std::fixed << std::setprecision(2) << gib << " GiB";
    }
    std::cout << "\n  vendor=" << (vendor.empty() ? "(not reported)" : vendor)
              << "  product=" << (product.empty() ? "(not reported)" : product)
              << "  revision=" << (revision.empty() ? "(not reported)" : revision)
              << "\n  serial=" << (serial.empty() ? "(not reported)" : serial) << "\n";
    return true;
}

std::optional<STORAGE_BUS_TYPE> QueryBusType(HANDLE device) {
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    std::vector<std::uint8_t> buffer(4096);
    DWORD returned = 0;
    if (!DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
                         buffer.data(), static_cast<DWORD>(buffer.size()), &returned,
                         nullptr)) {
        return std::nullopt;
    }
    return reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buffer.data())->BusType;
}

std::optional<bool> QueryDiskOffline(HANDLE device) {
    GET_DISK_ATTRIBUTES attributes{};
    attributes.Version = sizeof(attributes);
    DWORD returned = 0;
    if (!DeviceIoControl(device, IOCTL_DISK_GET_DISK_ATTRIBUTES, nullptr, 0,
                         &attributes, sizeof(attributes), &returned, nullptr)) {
        return std::nullopt;
    }
    return (attributes.Attributes & DISK_ATTRIBUTE_OFFLINE) != 0;
}

bool IsDiskOffline(HANDLE device) {
    return QueryDiskOffline(device).value_or(false);
}

std::optional<bool> QueryWindowsSystemDisk(unsigned int diskNumber) {
    wchar_t windowsDirectory[MAX_PATH]{};
    if (!GetWindowsDirectoryW(windowsDirectory, MAX_PATH) ||
        windowsDirectory[0] == L'\0' || windowsDirectory[1] != L':') {
        return std::nullopt;
    }
    std::wstring volumePath = L"\\\\.\\";
    volumePath.push_back(windowsDirectory[0]);
    volumePath.push_back(L':');
    HANDLE volume = CreateFileW(volumePath.c_str(), 0,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    if (volume == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> buffer(4096);
    DWORD returned = 0;
    const bool ok = DeviceIoControl(
        volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buffer.data(),
        static_cast<DWORD>(buffer.size()), &returned, nullptr) != FALSE;
    CloseHandle(volume);
    if (!ok) {
        return std::nullopt;
    }
    const auto* extents = reinterpret_cast<const VOLUME_DISK_EXTENTS*>(buffer.data());
    for (DWORD index = 0; index < extents->NumberOfDiskExtents; ++index) {
        if (extents->Extents[index].DiskNumber == diskNumber) {
            return true;
        }
    }
    return false;
}

bool IsWindowsSystemDisk(unsigned int diskNumber) {
    return QueryWindowsSystemDisk(diskNumber).value_or(true);
}

DiskLayoutSummary QueryDiskLayout(HANDLE device) {
    DiskLayoutSummary summary{};
    std::vector<std::uint8_t> geometryBuffer(1024);
    DWORD returned = 0;
    if (DeviceIoControl(device, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0,
                        geometryBuffer.data(),
                        static_cast<DWORD>(geometryBuffer.size()), &returned,
                        nullptr)) {
        const auto* geometry =
            reinterpret_cast<const DISK_GEOMETRY_EX*>(geometryBuffer.data());
        if (geometry->Geometry.BytesPerSector != 0) {
            summary.logicalSectorBytes = geometry->Geometry.BytesPerSector;
        }
    }

    std::vector<std::uint8_t> layoutBuffer(64 * 1024);
    returned = 0;
    if (!DeviceIoControl(device, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, nullptr, 0,
                         layoutBuffer.data(),
                         static_cast<DWORD>(layoutBuffer.size()), &returned,
                         nullptr)) {
        return summary;
    }
    const auto* layout =
        reinterpret_cast<const DRIVE_LAYOUT_INFORMATION_EX*>(layoutBuffer.data());
    summary.querySucceeded = true;
    summary.style = static_cast<PARTITION_STYLE>(layout->PartitionStyle);
    summary.partitionCount = layout->PartitionCount;
    for (DWORD index = 0; index < layout->PartitionCount; ++index) {
        const auto& partition = layout->PartitionEntry[index];
        if (partition.PartitionLength.QuadPart <= 0 ||
            partition.StartingOffset.QuadPart < 0) {
            continue;
        }
        const auto end =
            static_cast<std::uint64_t>(partition.StartingOffset.QuadPart) +
            static_cast<std::uint64_t>(partition.PartitionLength.QuadPart);
        summary.lastPartitionEndBytes =
            std::max(summary.lastPartitionEndBytes, end);
    }
    return summary;
}

const char* PartitionStyleName(PARTITION_STYLE style) {
    switch (style) {
        case PARTITION_STYLE_MBR: return "MBR";
        case PARTITION_STYLE_GPT: return "GPT";
        case PARTITION_STYLE_RAW: return "RAW/uninitialised";
        default: return "unknown";
    }
}

void ListDisks() {
    bool foundAny = false;
    for (unsigned int number = 0; number < 64; ++number) {
        const auto path = PhysicalDrivePath(number);
        HANDLE device = CreateFileW(path.c_str(), 0,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, 0, nullptr);
        if (device == INVALID_HANDLE_VALUE) {
            continue;
        }
        foundAny = PrintDeviceDescription(device, number) || foundAny;
        CloseHandle(device);
    }
    if (!foundAny) {
        std::cerr << "No physical disks could be queried. Try an elevated terminal.\n";
    }
}

CommandResult SendAtaPassThrough16(HANDLE device, const std::array<UCHAR, 16>& cdb,
                                   void* dataBuffer, ULONG dataLength,
                                   UCHAR dataDirection) {
    SptdWithSense packet{};
    packet.request.Length = sizeof(SCSI_PASS_THROUGH_DIRECT);
    packet.request.CdbLength = static_cast<UCHAR>(cdb.size());
    packet.request.SenseInfoLength = static_cast<UCHAR>(kSenseSize);
    packet.request.DataIn = dataDirection;
    packet.request.DataTransferLength = dataLength;
    packet.request.TimeOutValue = 10;
    packet.request.DataBuffer = dataBuffer;
    packet.request.SenseInfoOffset = offsetof(SptdWithSense, sense);
    std::copy(cdb.begin(), cdb.end(), packet.request.Cdb);

    DWORD returned = 0;
    CommandResult result{};
    result.ioctlSucceeded = DeviceIoControl(
        device, IOCTL_SCSI_PASS_THROUGH_DIRECT, &packet, sizeof(packet), &packet,
        sizeof(packet), &returned, nullptr) != FALSE;
    result.windowsError = result.ioctlSucceeded ? ERROR_SUCCESS : GetLastError();
    result.scsiStatus = packet.request.ScsiStatus;
    result.bytesReturned = returned;
    result.dataTransferred = packet.request.DataTransferLength;
    std::copy(std::begin(packet.sense), std::end(packet.sense), result.sense.begin());
    return result;
}

CommandResult SendAtaPassThrough12(HANDLE device, const std::array<UCHAR, 12>& cdb,
                                   void* dataBuffer, ULONG dataLength,
                                   UCHAR dataDirection) {
    SptdWithSense packet{};
    packet.request.Length = sizeof(SCSI_PASS_THROUGH_DIRECT);
    packet.request.CdbLength = static_cast<UCHAR>(cdb.size());
    packet.request.SenseInfoLength = static_cast<UCHAR>(kSenseSize);
    packet.request.DataIn = dataDirection;
    packet.request.DataTransferLength = dataLength;
    packet.request.TimeOutValue = 10;
    packet.request.DataBuffer = dataBuffer;
    packet.request.SenseInfoOffset = offsetof(SptdWithSense, sense);
    std::copy(cdb.begin(), cdb.end(), packet.request.Cdb);

    DWORD returned = 0;
    CommandResult result{};
    result.ioctlSucceeded = DeviceIoControl(
        device, IOCTL_SCSI_PASS_THROUGH_DIRECT, &packet, sizeof(packet), &packet,
        sizeof(packet), &returned, nullptr) != FALSE;
    result.windowsError = result.ioctlSucceeded ? ERROR_SUCCESS : GetLastError();
    result.scsiStatus = packet.request.ScsiStatus;
    result.bytesReturned = returned;
    result.dataTransferred = packet.request.DataTransferLength;
    std::copy(std::begin(packet.sense), std::end(packet.sense), result.sense.begin());
    return result;
}

AtaResultDescriptor ParseAtaResultDescriptor(
    const std::array<UCHAR, kSenseSize>& sense) {
    AtaResultDescriptor result{};
    const UCHAR responseCode = sense[0] & 0x7f;
    if (responseCode != 0x72 && responseCode != 0x73) {
        return result;
    }

    const std::size_t reportedEnd = std::min<std::size_t>(
        sense.size(), 8u + static_cast<std::size_t>(sense[7]));
    for (std::size_t offset = 8; offset + 2 <= reportedEnd;) {
        const std::size_t descriptorSize = 2u + sense[offset + 1];
        if (descriptorSize < 2 || offset + descriptorSize > reportedEnd) {
            break;
        }
        if (sense[offset] == 0x09 && descriptorSize >= 14) {
            result.found = true;
            result.extend = (sense[offset + 2] & 0x01) != 0;
            result.error = sense[offset + 3];
            result.sectorCountHigh = sense[offset + 4];
            result.sectorCountLow = sense[offset + 5];
            result.lbaLowHigh = sense[offset + 6];
            result.lbaLow = sense[offset + 7];
            result.lbaMidHigh = sense[offset + 8];
            result.lbaMid = sense[offset + 9];
            result.lbaHighHigh = sense[offset + 10];
            result.lbaHigh = sense[offset + 11];
            result.device = sense[offset + 12];
            result.status = sense[offset + 13];
            return result;
        }
        offset += descriptorSize;
    }
    return result;
}

void PrintFailure(const char* operation, const CommandResult& result) {
    std::cerr << operation << " failed. ";
    if (!result.ioctlSucceeded) {
        std::cerr << "Windows error " << result.windowsError << ": "
                  << WindowsErrorMessage(result.windowsError) << "\n";
    } else {
        std::cerr << "SCSI status=0x" << std::hex
                  << static_cast<unsigned int>(result.scsiStatus) << std::dec << "\n";
    }
}

std::uint16_t IdentifyWord(const std::array<UCHAR, kIdentifySize>& data,
                           std::size_t word) {
    return static_cast<std::uint16_t>(data[word * 2]) |
           (static_cast<std::uint16_t>(data[word * 2 + 1]) << 8);
}

std::string IdentifyString(const std::array<UCHAR, kIdentifySize>& data,
                           std::size_t firstWord, std::size_t wordCount) {
    std::string value;
    value.reserve(wordCount * 2);
    for (std::size_t word = firstWord; word < firstWord + wordCount; ++word) {
        value.push_back(static_cast<char>(data[word * 2 + 1]));
        value.push_back(static_cast<char>(data[word * 2]));
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\0')) {
        value.pop_back();
    }
    return value;
}

std::string NormalizeSerialForComparison(const std::string& value) {
    std::string normalized;
    normalized.reserve(value.size());
    for (const unsigned char character : value) {
        // ATA devices commonly pad serial fields with spaces, NULs, or other
        // non-printing bytes. Ignore only such padding for the safety check.
        if (character >= 0x21 && character <= 0x7e) {
            normalized.push_back(
                static_cast<char>(std::toupper(static_cast<unsigned char>(character))));
        }
    }
    return normalized;
}

std::uint64_t CurrentAddressableSectors(
    const std::array<UCHAR, kIdentifySize>& identify) {
    const bool supportsLba48 = (IdentifyWord(identify, 83) & (1u << 10)) != 0;
    if (supportsLba48) {
        std::uint64_t value = 0;
        for (int index = 3; index >= 0; --index) {
            value = (value << 16) | IdentifyWord(identify, 100 + index);
        }
        if (value != 0 && value != UINT64_MAX) {
            return value;
        }
    }
    return static_cast<std::uint64_t>(IdentifyWord(identify, 60)) |
           (static_cast<std::uint64_t>(IdentifyWord(identify, 61)) << 16);
}

bool IsDeviceUnavailable(DWORD error) {
    return error == ERROR_DEV_NOT_EXIST || error == ERROR_DEVICE_NOT_CONNECTED ||
           error == ERROR_NOT_READY || error == ERROR_FILE_NOT_FOUND || error == ERROR_INVALID_HANDLE;
}

bool RunIdentify(HANDLE device, std::array<UCHAR, kIdentifySize>& identify,
                 bool* deviceUnavailable = nullptr) {
    if (deviceUnavailable) *deviceUnavailable = false;
    std::array<UCHAR, 16> cdb{};
    cdb[0] = 0x85;  // SCSI ATA PASS-THROUGH(16)
    cdb[1] = 0x08;  // PIO data-in protocol
    cdb[2] = 0x0e;  // device-to-host, block, length in sector-count register
    cdb[6] = 0x01;  // transfer one 512-byte sector
    cdb[14] = 0xec; // ATA IDENTIFY DEVICE

    const auto result = SendAtaPassThrough16(
        device, cdb, identify.data(), static_cast<ULONG>(identify.size()),
        SCSI_IOCTL_DATA_IN);
    if (result.ioctlSucceeded && result.scsiStatus == 0 &&
        result.dataTransferred >= identify.size()) {
        std::cout << "ATA IDENTIFY transport: 16-byte SAT CDB\n";
        return true;
    }

    PrintFailure("ATA IDENTIFY DEVICE via 16-byte SAT CDB", result);
    std::cout << "Trying ATA IDENTIFY with the legacy 12-byte SAT CDB.\n";
    identify.fill(0);

    std::array<UCHAR, 12> legacyCdb{};
    legacyCdb[0] = 0xa1;  // SCSI ATA PASS-THROUGH(12)
    legacyCdb[1] = 0x08;  // PIO data-in protocol
    legacyCdb[2] = 0x0e;  // device-to-host, block, sector-count length
    legacyCdb[4] = 0x01;  // transfer one 512-byte sector
    legacyCdb[9] = 0xec;  // ATA IDENTIFY DEVICE
    const auto legacyResult = SendAtaPassThrough12(
        device, legacyCdb, identify.data(), static_cast<ULONG>(identify.size()),
        SCSI_IOCTL_DATA_IN);
    if (!legacyResult.ioctlSucceeded || legacyResult.scsiStatus != 0 ||
        legacyResult.dataTransferred < identify.size()) {
        PrintFailure("ATA IDENTIFY DEVICE via 12-byte SAT CDB", legacyResult);
        if (deviceUnavailable)
            *deviceUnavailable = IsDeviceUnavailable(result.windowsError) ||
                                 IsDeviceUnavailable(legacyResult.windowsError);
        return false;
    }
    std::cout << "ATA IDENTIFY transport: legacy 12-byte SAT CDB\n";
    return true;
}

struct InspectionHandle {
    HANDLE device;
    int exitCode;
};

// Used by the read-only Test ATA command. The caller owns a successful handle.
InspectionHandle OpenDiskForInspection(unsigned int diskNumber,
                                       std::array<UCHAR, kIdentifySize>& identify) {
    constexpr std::array<DWORD, 5> retryDelays{500, 1000, 2000, 3500, 5000};
    const auto path = PhysicalDrivePath(diskNumber);
    for (std::size_t attempt = 0;; ++attempt) {
        const HANDLE device = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        int failure = 2;
        bool deviceUnavailable = false;
        if (device == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            deviceUnavailable = IsDeviceUnavailable(error);
            std::cerr << "Cannot open PhysicalDrive" << diskNumber << ". Windows error "
                      << error << ": " << WindowsErrorMessage(error) << "\n";
            if (error == ERROR_ACCESS_DENIED)
                std::cerr << "Run this program from an Administrator terminal.\n";
        } else {
            identify.fill(0);
            if (RunIdentify(device, identify, &deviceUnavailable)) return {device, 0};
            CloseHandle(device);
            failure = 3;
        }
        if (!deviceUnavailable || attempt == retryDelays.size()) return {INVALID_HANDLE_VALUE, failure};
        std::cout << "PhysicalDrive" << diskNumber << " is temporarily unavailable. Reopening it for ATA IDENTIFY.\n";
        Sleep(retryDelays[attempt]);
    }
}

DcoIdentifyResult RunDcoIdentify(HANDLE device) {
    alignas(4096) std::array<UCHAR, kIdentifySize> data{};
    std::array<UCHAR, 16> cdb{};
    cdb[0] = 0x85;  // SCSI ATA PASS-THROUGH(16)
    cdb[1] = 0x08;  // PIO data-in protocol
    cdb[2] = 0x0e;  // device-to-host, block, length in sector-count register
    cdb[4] = 0xc2;  // DEVICE CONFIGURATION IDENTIFY subcommand
    cdb[6] = 0x01;  // transfer one 512-byte sector
    cdb[14] = 0xb1; // ATA DEVICE CONFIGURATION command

    auto command = SendAtaPassThrough16(
        device, cdb, data.data(), static_cast<ULONG>(data.size()),
        SCSI_IOCTL_DATA_IN);
    DcoIdentifyResult result{};
    if (!command.ioctlSucceeded || command.scsiStatus != 0 ||
        command.dataTransferred < data.size()) {
        PrintFailure("DEVICE CONFIGURATION IDENTIFY via 16-byte SAT CDB", command);
        std::cout << "Trying DCO IDENTIFY with the legacy 12-byte SAT CDB.\n";
        data.fill(0);
        std::array<UCHAR, 12> legacyCdb{};
        legacyCdb[0] = 0xa1;
        legacyCdb[1] = 0x08;
        legacyCdb[2] = 0x0e;
        legacyCdb[3] = 0xc2;
        legacyCdb[4] = 0x01;
        legacyCdb[9] = 0xb1;
        command = SendAtaPassThrough12(
            device, legacyCdb, data.data(), static_cast<ULONG>(data.size()),
            SCSI_IOCTL_DATA_IN);
        if (!command.ioctlSucceeded || command.scsiStatus != 0 ||
            command.dataTransferred < data.size()) {
            PrintFailure("DEVICE CONFIGURATION IDENTIFY via 12-byte SAT CDB", command);
            return result;
        }
    }

    result.succeeded = true;
    result.revision = IdentifyWord(data, 0);
    for (int index = 3; index >= 0; --index) {
        result.maximumLbaField =
            (result.maximumLbaField << 16) | IdentifyWord(data, 3 + index);
    }
    result.maximumLbaField &= 0x0000ffffffffffffULL;

    result.checksumPresent = data[511] == 0xa5;
    unsigned int sum = 0;
    for (const auto byte : data) {
        sum = (sum + byte) & 0xffu;
    }
    result.checksumValid = result.checksumPresent && sum == 0;
    return result;
}

std::optional<std::uint64_t> NativeMax48(HANDLE device) {
    std::array<UCHAR, 16> cdb{};
    cdb[0] = 0x85;  // SCSI ATA PASS-THROUGH(16)
    cdb[1] = 0x07;  // EXTEND + non-data protocol
    cdb[2] = 0x20;  // CK_COND: request ATA output registers in sense data
    cdb[14] = 0x27; // ATA READ NATIVE MAX ADDRESS EXT

    const auto command = SendAtaPassThrough16(
        device, cdb, nullptr, 0, SCSI_IOCTL_DATA_UNSPECIFIED);
    if (!command.ioctlSucceeded) {
        PrintFailure("READ NATIVE MAX ADDRESS EXT", command);
        return std::nullopt;
    }
    const auto result = ParseAtaResultDescriptor(command.sense);
    if (!result.found) {
        PrintFailure("READ NATIVE MAX ADDRESS EXT (no ATA result descriptor)", command);
        return std::nullopt;
    }
    if ((result.status & 0x21) != 0) { // ERR or device fault
        std::cerr << "READ NATIVE MAX ADDRESS EXT was rejected by the drive/bridge: "
                  << "ATA status=0x" << std::hex << static_cast<unsigned int>(result.status)
                  << " error=0x" << static_cast<unsigned int>(result.error) << std::dec
                  << "\n";
        return std::nullopt;
    }

    const std::uint64_t maximumLba =
        static_cast<std::uint64_t>(result.lbaLow) |
        (static_cast<std::uint64_t>(result.lbaMid) << 8) |
        (static_cast<std::uint64_t>(result.lbaHigh) << 16) |
        (static_cast<std::uint64_t>(result.lbaLowHigh) << 24) |
        (static_cast<std::uint64_t>(result.lbaMidHigh) << 32) |
        (static_cast<std::uint64_t>(result.lbaHighHigh) << 40);
    return maximumLba + 1;
}

std::optional<std::uint64_t> NativeMax28(HANDLE device) {
    std::array<UCHAR, 16> cdb{};
    cdb[0] = 0x85;  // SCSI ATA PASS-THROUGH(16)
    cdb[1] = 0x06;  // non-data protocol
    cdb[2] = 0x20;  // CK_COND
    cdb[13] = 0x40; // LBA mode
    cdb[14] = 0xf8; // legacy ATA READ NATIVE MAX ADDRESS

    const auto command = SendAtaPassThrough16(
        device, cdb, nullptr, 0, SCSI_IOCTL_DATA_UNSPECIFIED);
    if (!command.ioctlSucceeded) {
        PrintFailure("legacy READ NATIVE MAX ADDRESS", command);
        return std::nullopt;
    }
    const auto result = ParseAtaResultDescriptor(command.sense);
    if (!result.found || (result.status & 0x21) != 0) {
        PrintFailure("legacy READ NATIVE MAX ADDRESS", command);
        return std::nullopt;
    }
    const std::uint64_t maximumLba =
        static_cast<std::uint64_t>(result.lbaLow) |
        (static_cast<std::uint64_t>(result.lbaMid) << 8) |
        (static_cast<std::uint64_t>(result.lbaHigh) << 16) |
        (static_cast<std::uint64_t>(result.device & 0x0f) << 24);
    return maximumLba + 1;
}

std::optional<std::uint64_t> NativeMax28Via12ByteCdb(HANDLE device) {
    std::array<UCHAR, 12> cdb{};
    cdb[0] = 0xa1; // SCSI ATA PASS-THROUGH(12)
    cdb[1] = 0x06; // non-data protocol
    cdb[2] = 0x20; // CK_COND
    cdb[8] = 0x40; // LBA mode
    cdb[9] = 0xf8; // legacy ATA READ NATIVE MAX ADDRESS

    const auto command = SendAtaPassThrough12(
        device, cdb, nullptr, 0, SCSI_IOCTL_DATA_UNSPECIFIED);
    if (!command.ioctlSucceeded) {
        PrintFailure("12-byte legacy READ NATIVE MAX ADDRESS", command);
        return std::nullopt;
    }
    const auto result = ParseAtaResultDescriptor(command.sense);
    if (!result.found || (result.status & 0x21) != 0) {
        PrintFailure("12-byte legacy READ NATIVE MAX ADDRESS", command);
        return std::nullopt;
    }
    const std::uint64_t maximumLba =
        static_cast<std::uint64_t>(result.lbaLow) |
        (static_cast<std::uint64_t>(result.lbaMid) << 8) |
        (static_cast<std::uint64_t>(result.lbaHigh) << 16) |
        (static_cast<std::uint64_t>(result.device & 0x0f) << 24);
    return maximumLba + 1;
}

std::optional<std::uint64_t> QueryCredibleNativeSectors(
    HANDLE device, std::uint64_t currentSectors) {
    const auto isCredible = [currentSectors](
        const std::optional<std::uint64_t>& value) {
        return value && *value != 0 &&
               (currentSectors == 0 || *value >= currentSectors);
    };

    auto nativeSectors = NativeMax48(device);
    if (isCredible(nativeSectors)) {
        std::cout << "HPA query transport: READ NATIVE MAX ADDRESS EXT (48-bit)\n";
        return nativeSectors;
    }

    std::cout << "48-bit native-max result failed validation; trying the legacy "
                 "command in a 16-byte SAT CDB.\n";
    nativeSectors = NativeMax28(device);
    if (isCredible(nativeSectors)) {
        std::cout << "HPA query transport: legacy READ NATIVE MAX ADDRESS in "
                     "16-byte SAT CDB\n";
        return nativeSectors;
    }

    std::cout << "16-byte legacy result failed validation; trying the legacy "
                 "command in a 12-byte SAT CDB.\n";
    nativeSectors = NativeMax28Via12ByteCdb(device);
    if (isCredible(nativeSectors)) {
        std::cout << "HPA query transport: legacy READ NATIVE MAX ADDRESS in "
                     "12-byte SAT CDB\n";
        return nativeSectors;
    }
    return std::nullopt;
}

bool AtaReadSector28(HANDLE device, std::uint32_t lba,
                     std::array<UCHAR, kIdentifySize>& data) {
    std::array<UCHAR, 16> cdb{};
    cdb[0] = 0x85;  // SCSI ATA PASS-THROUGH(16)
    cdb[1] = 0x08;  // PIO data-in
    cdb[2] = 0x0e;  // device-to-host, block, length in sector-count register
    cdb[6] = 0x01;
    cdb[8] = static_cast<UCHAR>(lba);
    cdb[10] = static_cast<UCHAR>(lba >> 8);
    cdb[12] = static_cast<UCHAR>(lba >> 16);
    cdb[13] = static_cast<UCHAR>(0xe0 | ((lba >> 24) & 0x0f));
    cdb[14] = 0x20; // ATA READ SECTOR(S)
    const auto result = SendAtaPassThrough16(
        device, cdb, data.data(), static_cast<ULONG>(data.size()), SCSI_IOCTL_DATA_IN);
    if (!result.ioctlSucceeded || result.scsiStatus != 0 ||
        result.dataTransferred < data.size()) {
        PrintFailure("ATA READ SECTOR(S)", result);
        return false;
    }
    return true;
}

bool AtaWriteSector28(HANDLE device, std::uint32_t lba,
                      std::array<UCHAR, kIdentifySize>& data) {
    std::array<UCHAR, 16> cdb{};
    cdb[0] = 0x85;  // SCSI ATA PASS-THROUGH(16)
    cdb[1] = 0x0a;  // PIO data-out
    cdb[2] = 0x06;  // host-to-device, block, length in sector-count register
    cdb[6] = 0x01;
    cdb[8] = static_cast<UCHAR>(lba);
    cdb[10] = static_cast<UCHAR>(lba >> 8);
    cdb[12] = static_cast<UCHAR>(lba >> 16);
    cdb[13] = static_cast<UCHAR>(0xe0 | ((lba >> 24) & 0x0f));
    cdb[14] = 0x30; // ATA WRITE SECTOR(S)
    const auto result = SendAtaPassThrough16(
        device, cdb, data.data(), static_cast<ULONG>(data.size()), SCSI_IOCTL_DATA_OUT);
    if (!result.ioctlSucceeded || result.scsiStatus != 0) {
        PrintFailure("ATA WRITE SECTOR(S)", result);
        return false;
    }
    return true;
}

bool AtaFlushCache(HANDLE device) {
    std::array<UCHAR, 16> cdb{};
    cdb[0] = 0x85;
    cdb[1] = 0x06;  // non-data protocol
    cdb[14] = 0xe7; // ATA FLUSH CACHE
    const auto result = SendAtaPassThrough16(
        device, cdb, nullptr, 0, SCSI_IOCTL_DATA_UNSPECIFIED);
    if (!result.ioctlSucceeded || result.scsiStatus != 0) {
        PrintFailure("ATA FLUSH CACHE", result);
        return false;
    }
    return true;
}

// SAT data commands bypass a bridge's stale SCSI capacity, after the caller has
// exposed native ATA capacity and validated the offline, bounded vault region.
bool AtaTransferSectors28(HANDLE device, std::uint64_t lba, UCHAR* buffer,
                          std::uint32_t count, bool write) {
    if (!buffer || !count || lba >= 0x10000000ULL || count > 0x10000000ULL - lba)
        return false;
    alignas(4096) std::array<UCHAR, 128 * 512> bounce{};
    while (count) {
        const auto chunk = std::min<std::uint32_t>(count, 128);
        const auto bytes = chunk * 512;
        std::array<UCHAR, 16> cdb{};
        cdb[0] = 0x85;
        cdb[1] = write ? 0x0a : 0x08; // PIO out / in
        cdb[2] = write ? 0x06 : 0x0e; // blocks, length from sector count
        cdb[6] = static_cast<UCHAR>(chunk);
        cdb[8] = static_cast<UCHAR>(lba);
        cdb[10] = static_cast<UCHAR>(lba >> 8);
        cdb[12] = static_cast<UCHAR>(lba >> 16);
        cdb[13] = static_cast<UCHAR>(0xe0 | ((lba >> 24) & 0x0f));
        cdb[14] = write ? 0x30 : 0x20;
        if (write) std::copy_n(buffer, bytes, bounce.data());
        const auto result = SendAtaPassThrough16(device, cdb, bounce.data(), bytes,
            write ? SCSI_IOCTL_DATA_OUT : SCSI_IOCTL_DATA_IN);
        const auto ata = ParseAtaResultDescriptor(result.sense);
        if (!result.ioctlSucceeded || result.dataTransferred != bytes ||
            (ata.found && (ata.status & 0x21)) ||
            (result.scsiStatus != 0 && !(result.scsiStatus == 2 && ata.found && !(ata.status & 0x21)))) {
            PrintFailure(write ? "ATA HPA storage write" : "ATA HPA storage read", result);
            return false;
        }
        if (!write) std::copy_n(bounce.data(), bytes, buffer);
        buffer += bytes;
        lba += chunk;
        count -= chunk;
    }
    return true;
}

bool SetMaxAddress28(HANDLE device, std::uint32_t maximumLba,
                     bool persistent) {
    std::array<UCHAR, 16> cdb{};
    cdb[0] = 0x85;  // SCSI ATA PASS-THROUGH(16)
    cdb[1] = 0x06;  // non-data protocol
    cdb[2] = 0x20;  // CK_COND: return ATA registers
    cdb[4] = 0x00;  // SET MAX ADDRESS subcommand
    cdb[6] = persistent ? 0x01 : 0x00;
    cdb[8] = static_cast<UCHAR>(maximumLba);
    cdb[10] = static_cast<UCHAR>(maximumLba >> 8);
    cdb[12] = static_cast<UCHAR>(maximumLba >> 16);
    cdb[13] = static_cast<UCHAR>(0x40 | ((maximumLba >> 24) & 0x0f));
    cdb[14] = 0xf9; // ATA SET MAX ADDRESS

    const auto command = SendAtaPassThrough16(
        device, cdb, nullptr, 0, SCSI_IOCTL_DATA_UNSPECIFIED);
    if (!command.ioctlSucceeded) {
        PrintFailure("SET MAX ADDRESS", command);
        return false;
    }
    const auto result = ParseAtaResultDescriptor(command.sense);
    if (result.found) {
        if ((result.status & 0x21) != 0) {
            std::cerr << "SET MAX ADDRESS rejected: ATA status=0x" << std::hex
                      << static_cast<unsigned int>(result.status) << " error=0x"
                      << static_cast<unsigned int>(result.error) << std::dec << "\n";
            return false;
        }
        return true;
    }
    if (command.scsiStatus != 0) {
        PrintFailure("SET MAX ADDRESS (no ATA result descriptor)", command);
        return false;
    }
    return true;
}


} // namespace
