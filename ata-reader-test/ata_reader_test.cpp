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

bool IsDiskOffline(HANDLE device) {
    GET_DISK_ATTRIBUTES attributes{};
    attributes.Version = sizeof(attributes);
    DWORD returned = 0;
    if (!DeviceIoControl(device, IOCTL_DISK_GET_DISK_ATTRIBUTES, nullptr, 0,
                         &attributes, sizeof(attributes), &returned, nullptr)) {
        return false;
    }
    return (attributes.Attributes & DISK_ATTRIBUTE_OFFLINE) != 0;
}

bool IsWindowsSystemDisk(unsigned int diskNumber) {
    wchar_t windowsDirectory[MAX_PATH]{};
    if (!GetWindowsDirectoryW(windowsDirectory, MAX_PATH) ||
        windowsDirectory[0] == L'\0' || windowsDirectory[1] != L':') {
        return true; // Fail closed when the system volume cannot be resolved.
    }
    std::wstring volumePath = L"\\\\.\\";
    volumePath.push_back(windowsDirectory[0]);
    volumePath.push_back(L':');
    HANDLE volume = CreateFileW(volumePath.c_str(), 0,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    if (volume == INVALID_HANDLE_VALUE) {
        return true;
    }
    std::vector<std::uint8_t> buffer(4096);
    DWORD returned = 0;
    const bool ok = DeviceIoControl(
        volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buffer.data(),
        static_cast<DWORD>(buffer.size()), &returned, nullptr) != FALSE;
    CloseHandle(volume);
    if (!ok) {
        return true;
    }
    const auto* extents = reinterpret_cast<const VOLUME_DISK_EXTENTS*>(buffer.data());
    for (DWORD index = 0; index < extents->NumberOfDiskExtents; ++index) {
        if (extents->Extents[index].DiskNumber == diskNumber) {
            return true;
        }
    }
    return false;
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

bool RunIdentify(HANDLE device, std::array<UCHAR, kIdentifySize>& identify) {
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
        return false;
    }
    std::cout << "ATA IDENTIFY transport: legacy 12-byte SAT CDB\n";
    return true;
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

bool ConfirmExact(const std::string& required) {
    std::cout << "Type exactly '" << required << "' to continue: ";
    std::string entered;
    std::getline(std::cin, entered);
    return entered == required;
}

int ChangeHpa(unsigned int diskNumber, std::uint64_t requestedMiB,
              const std::string& expectedSerial, bool restoreNative) {
    const auto path = PhysicalDrivePath(diskNumber);
    HANDLE device = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        std::cerr << "Cannot open PhysicalDrive" << diskNumber << ". Windows error "
                  << error << ": " << WindowsErrorMessage(error) << "\n";
        return 50;
    }

    const auto busType = QueryBusType(device);
    if (!busType || *busType != BusTypeUsb) {
        std::cerr << "REFUSED: selected disk is not reported as USB.\n";
        CloseHandle(device);
        return 51;
    }
    if (IsWindowsSystemDisk(diskNumber)) {
        std::cerr << "REFUSED: selected disk is the Windows system disk, or that "
                     "check could not be completed.\n";
        CloseHandle(device);
        return 52;
    }
    if (!IsDiskOffline(device)) {
        std::cerr << "REFUSED: disk must be offline. Run:\n  Set-Disk -Number "
                  << diskNumber << " -IsOffline $true\n";
        CloseHandle(device);
        return 53;
    }

    alignas(4096) std::array<UCHAR, kIdentifySize> identify{};
    if (!RunIdentify(device, identify)) {
        std::cerr << "REFUSED: ATA IDENTIFY failed.\n";
        CloseHandle(device);
        return 54;
    }
    const auto serial = IdentifyString(identify, 10, 10);
    const auto model = IdentifyString(identify, 27, 20);
    if (NormalizeSerialForComparison(serial) !=
        NormalizeSerialForComparison(expectedSerial)) {
        std::cerr << "REFUSED: ATA serial mismatch. Expected " << expectedSerial
                  << ", selected disk reports " << serial << ".\n";
        CloseHandle(device);
        return 55;
    }
    const auto currentSectors = CurrentAddressableSectors(identify);
    const bool hpaFeatureReported = (IdentifyWord(identify, 82) & (1u << 10)) != 0;
    const auto nativeSectors = QueryCredibleNativeSectors(device, currentSectors);
    if (!hpaFeatureReported || !nativeSectors || *nativeSectors == 0 ||
        *nativeSectors > 0x10000000ULL) {
        std::cerr << "REFUSED: this guarded build requires a credible legacy "
                     "28-bit HPA-capable drive.\n";
        CloseHandle(device);
        return 56;
    }

    std::uint64_t targetSectors = *nativeSectors;
    if (!restoreNative) {
        if (currentSectors != *nativeSectors) {
            std::cerr << "REFUSED: an HPA already exists. Restore it before creating "
                         "a different boundary.\n";
            CloseHandle(device);
            return 57;
        }
        const auto layout = QueryDiskLayout(device);
        if (!layout.querySucceeded || layout.logicalSectorBytes == 0 ||
            layout.style == PARTITION_STYLE_GPT) {
            std::cerr << "REFUSED: layout is unreadable or GPT. GPT relocation is not "
                         "implemented.\n";
            CloseHandle(device);
            return 58;
        }
        if (requestedMiB == 0 ||
            requestedMiB > std::numeric_limits<std::uint64_t>::max() /
                               (1024ULL * 1024ULL)) {
            std::cerr << "REFUSED: invalid HPA size.\n";
            CloseHandle(device);
            return 59;
        }
        const auto requestedBytes = requestedMiB * 1024ULL * 1024ULL;
        const auto reserveSectors =
            (requestedBytes + layout.logicalSectorBytes - 1) /
            layout.logicalSectorBytes;
        if (reserveSectors == 0 || reserveSectors >= *nativeSectors) {
            std::cerr << "REFUSED: requested HPA is larger than the disk.\n";
            CloseHandle(device);
            return 60;
        }
        targetSectors = *nativeSectors - reserveSectors;
        const auto lastPartitionEnd =
            (layout.lastPartitionEndBytes + layout.logicalSectorBytes - 1) /
            layout.logicalSectorBytes;
        const auto safetyGap =
            (1024ULL * 1024ULL + layout.logicalSectorBytes - 1) /
            layout.logicalSectorBytes;
        if (lastPartitionEnd != 0 &&
            (lastPartitionEnd > targetSectors ||
             targetSectors - lastPartitionEnd < safetyGap)) {
            std::cerr << "REFUSED: partition boundary overlaps the planned HPA or "
                         "does not leave a 1 MiB safety gap.\n";
            CloseHandle(device);
            return 61;
        }
    } else if (currentSectors == *nativeSectors) {
        std::cout << "HPA is already disabled; no capacity change is required.\n";
        CloseHandle(device);
        return 0;
    }

    const auto targetMaximumLba = static_cast<std::uint32_t>(targetSectors - 1);
    std::cout << "\nHPA CAPACITY CHANGE (TEMPORARY UNTIL POWER CYCLE)\n"
              << "  disk: PhysicalDrive" << diskNumber << "\n"
              << "  model: " << model << "\n"
              << "  ATA serial: " << serial << "\n"
              << "  current sectors: " << currentSectors << "\n"
              << "  native sectors: " << *nativeSectors << "\n"
              << "  requested sectors after command: " << targetSectors << "\n";

    const std::string required =
        std::string(restoreNative ? "RESTORE NATIVE PHYSICALDRIVE" :
                                    "CREATE HPA PHYSICALDRIVE") +
        std::to_string(diskNumber);
    if (!ConfirmExact(required)) {
        std::cerr << "REFUSED: confirmation did not match.\n";
        CloseHandle(device);
        return 62;
    }

    // ATA requires READ NATIVE MAX immediately before the legacy SET MAX
    // command. Re-query after the human confirmation so no prompt separates
    // the paired commands, and reject any capacity change between validation
    // and execution.
    const auto immediateNative = NativeMax28(device);
    if (!immediateNative || *immediateNative != *nativeSectors) {
        std::cerr << "REFUSED: the immediate pre-SET-MAX native-capacity query "
                     "failed or changed. No capacity command was sent.\n";
        CloseHandle(device);
        return 63;
    }

    // The temporary form deliberately leaves the SET MAX persistence bit clear.
    if (!SetMaxAddress28(device, targetMaximumLba, false)) {
        std::cerr << "VERDICT: FAIL - SET MAX ADDRESS was not accepted.\n";
        CloseHandle(device);
        return 64;
    }

    identify.fill(0);
    if (!RunIdentify(device, identify)) {
        std::cerr << "VERDICT: INCONCLUSIVE - SET MAX was accepted by the transport, "
                     "but post-command ATA IDENTIFY failed. Power-cycle the adapter and "
                     "re-run the read-only status command.\n";
        CloseHandle(device);
        return 65;
    }
    const auto verifiedSectors = CurrentAddressableSectors(identify);
    if (verifiedSectors != targetSectors) {
        std::cerr << "VERDICT: FAIL/INCONCLUSIVE - expected " << targetSectors
                  << " visible sectors, ATA IDENTIFY reports " << verifiedSectors
                  << ". Power-cycle and re-check before doing anything else.\n";
        CloseHandle(device);
        return 66;
    }

    std::cout << "VERDICT: PASS - ATA IDENTIFY verified " << verifiedSectors
              << " visible sectors. "
              << (restoreNative ? "Native capacity is exposed.\n" :
                                  "The temporary HPA is active.\n");
    CloseHandle(device);
    return 0;
}

bool SeekHandle(HANDLE handle, std::uint64_t byteOffset) {
    if (byteOffset > static_cast<std::uint64_t>(
                         std::numeric_limits<LONGLONG>::max())) {
        return false;
    }
    LARGE_INTEGER offset{};
    offset.QuadPart = static_cast<LONGLONG>(byteOffset);
    return SetFilePointerEx(handle, offset, nullptr, FILE_BEGIN) != FALSE;
}

int TransferHpaImage(unsigned int diskNumber, const std::string& imagePath,
                     const std::string& expectedSerial,
                     std::uint64_t readSizeMiB, bool writeToDisk,
                     const std::string& writeConfirmationPrefix =
                         "WRITE HPA IMAGE PHYSICALDRIVE") {
    const auto devicePath = PhysicalDrivePath(diskNumber);
    HANDLE device = CreateFileW(devicePath.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        std::cerr << "Cannot open PhysicalDrive" << diskNumber << ": "
                  << WindowsErrorMessage(GetLastError()) << "\n";
        return 70;
    }
    const auto closeDevice = [&device]() {
        if (device != INVALID_HANDLE_VALUE) {
            CloseHandle(device);
            device = INVALID_HANDLE_VALUE;
        }
    };
    const auto busType = QueryBusType(device);
    if (!busType || *busType != BusTypeUsb || IsWindowsSystemDisk(diskNumber) ||
        !IsDiskOffline(device)) {
        std::cerr << "REFUSED: transfer requires an offline USB non-system disk.\n";
        closeDevice();
        return 71;
    }

    alignas(4096) std::array<UCHAR, kIdentifySize> identify{};
    if (!RunIdentify(device, identify)) {
        closeDevice();
        return 72;
    }
    const auto serial = IdentifyString(identify, 10, 10);
    const auto model = IdentifyString(identify, 27, 20);
    if (NormalizeSerialForComparison(serial) !=
        NormalizeSerialForComparison(expectedSerial)) {
        std::cerr << "REFUSED: ATA serial mismatch. Selected disk reports " << serial
                  << ".\n";
        closeDevice();
        return 73;
    }
    const auto currentSectors = CurrentAddressableSectors(identify);
    const auto nativeSectors = QueryCredibleNativeSectors(device, currentSectors);
    if (!nativeSectors || currentSectors != *nativeSectors) {
        std::cerr << "REFUSED: native capacity must be exposed before an HPA image "
                     "can be transferred.\n";
        closeDevice();
        return 74;
    }

    HANDLE image = INVALID_HANDLE_VALUE;
    std::uint64_t transferBytes = 0;
    if (writeToDisk) {
        image = CreateFileA(imagePath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (image == INVALID_HANDLE_VALUE) {
            std::cerr << "Cannot open input image: "
                      << WindowsErrorMessage(GetLastError()) << "\n";
            closeDevice();
            return 75;
        }
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(image, &length) || length.QuadPart <= 0) {
            std::cerr << "Cannot determine input image size.\n";
            CloseHandle(image);
            closeDevice();
            return 76;
        }
        transferBytes = static_cast<std::uint64_t>(length.QuadPart);
    } else {
        if (readSizeMiB == 0 ||
            readSizeMiB > std::numeric_limits<std::uint64_t>::max() /
                              (1024ULL * 1024ULL)) {
            std::cerr << "Invalid HPA image size.\n";
            closeDevice();
            return 77;
        }
        transferBytes = readSizeMiB * 1024ULL * 1024ULL;
        image = CreateFileA(imagePath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (image == INVALID_HANDLE_VALUE) {
            std::cerr << "Cannot create output image (it must not already exist): "
                      << WindowsErrorMessage(GetLastError()) << "\n";
            closeDevice();
            return 78;
        }
    }

    const auto sectorBytes = static_cast<std::uint64_t>(512);
    if (transferBytes % sectorBytes != 0) {
        std::cerr << "REFUSED: image size is not a multiple of 512 bytes.\n";
        CloseHandle(image);
        closeDevice();
        return 79;
    }
    const auto transferSectors = transferBytes / sectorBytes;
    if (transferSectors < 128 || transferSectors >= *nativeSectors) {
        std::cerr << "REFUSED: image size is outside guarded bounds.\n";
        CloseHandle(image);
        closeDevice();
        return 80;
    }
    const auto startSector = *nativeSectors - transferSectors;
    const auto layout = QueryDiskLayout(device);
    const auto lastPartitionEnd = layout.logicalSectorBytes == 0 ? UINT64_MAX :
        (layout.lastPartitionEndBytes + layout.logicalSectorBytes - 1) /
        layout.logicalSectorBytes;
    const auto gap = layout.logicalSectorBytes == 0 ? UINT64_MAX :
        (1024ULL * 1024ULL + layout.logicalSectorBytes - 1) /
        layout.logicalSectorBytes;
    if (!layout.querySucceeded || layout.logicalSectorBytes != 512 ||
        layout.style == PARTITION_STYLE_GPT ||
        (lastPartitionEnd != 0 &&
         (lastPartitionEnd > startSector || startSector - lastPartitionEnd < gap))) {
        std::cerr << "REFUSED: the 512-byte-sector RAW/MBR layout does not leave a safe "
                     "1 MiB gap before the HPA image.\n";
        CloseHandle(image);
        closeDevice();
        return 81;
    }

    std::cout << (writeToDisk ? "HPA IMAGE WRITE\n" : "HPA IMAGE READ\n")
              << "  disk: PhysicalDrive" << diskNumber << "\n"
              << "  model: " << model << "\n"
              << "  ATA serial: " << serial << "\n"
              << "  byte count: " << transferBytes << "\n"
              << "  disk LBA range: " << startSector << ".."
              << (*nativeSectors - 1) << "\n";

    if (writeToDisk &&
        !ConfirmExact(writeConfirmationPrefix + std::to_string(diskNumber))) {
        std::cerr << "REFUSED: confirmation did not match.\n";
        CloseHandle(image);
        closeDevice();
        return 82;
    }

    constexpr DWORD kChunkBytes = 1024 * 1024;
    std::vector<UCHAR> buffer(kChunkBytes);
    if (!SeekHandle(device, startSector * sectorBytes) ||
        !SeekHandle(image, 0)) {
        std::cerr << "Could not seek to the transfer range.\n";
        CloseHandle(image);
        closeDevice();
        return 83;
    }
    std::uint64_t remaining = transferBytes;
    while (remaining != 0) {
        const DWORD requested = static_cast<DWORD>(
            std::min<std::uint64_t>(remaining, buffer.size()));
        DWORD read = 0;
        DWORD written = 0;
        HANDLE source = writeToDisk ? image : device;
        HANDLE destination = writeToDisk ? device : image;
        if (!ReadFile(source, buffer.data(), requested, &read, nullptr) ||
            read != requested ||
            !WriteFile(destination, buffer.data(), requested, &written, nullptr) ||
            written != requested) {
            std::cerr << "Transfer failed with Windows error " << GetLastError()
                      << ": " << WindowsErrorMessage(GetLastError()) << "\n";
            CloseHandle(image);
            closeDevice();
            return 84;
        }
        remaining -= requested;
    }
    if (!FlushFileBuffers(writeToDisk ? device : image)) {
        std::cerr << "Transfer completed but the destination flush failed.\n";
        CloseHandle(image);
        closeDevice();
        return 85;
    }

    if (writeToDisk) {
        std::vector<UCHAR> verify(kChunkBytes);
        if (!SeekHandle(device, startSector * sectorBytes) || !SeekHandle(image, 0)) {
            CloseHandle(image);
            closeDevice();
            return 86;
        }
        remaining = transferBytes;
        while (remaining != 0) {
            const DWORD requested = static_cast<DWORD>(
                std::min<std::uint64_t>(remaining, buffer.size()));
            DWORD imageRead = 0;
            DWORD diskRead = 0;
            if (!ReadFile(image, buffer.data(), requested, &imageRead, nullptr) ||
                !ReadFile(device, verify.data(), requested, &diskRead, nullptr) ||
                imageRead != requested || diskRead != requested ||
                !std::equal(buffer.begin(), buffer.begin() + requested,
                            verify.begin())) {
                std::cerr << "VERDICT: FAIL - disk read-back differs from the image.\n";
                CloseHandle(image);
                closeDevice();
                return 87;
            }
            remaining -= requested;
        }
        std::cout << "VERDICT: PASS - image write, flush, and byte-for-byte disk "
                     "read-back verification succeeded.\n";
    } else {
        std::cout << "VERDICT: PASS - exposed HPA range was exported to a new image.\n";
    }
    CloseHandle(image);
    closeDevice();
    return 0;
}

int ZeroHpaRange(unsigned int diskNumber, std::uint64_t sizeMiB,
                 const std::string& expectedSerial) {
    if (sizeMiB == 0 ||
        sizeMiB > std::numeric_limits<std::uint64_t>::max() /
                      (1024ULL * 1024ULL)) {
        std::cerr << "Invalid destruction size.\n";
        return 90;
    }
    char tempDirectory[MAX_PATH]{};
    char tempFile[MAX_PATH]{};
    if (!GetTempPathA(MAX_PATH, tempDirectory) ||
        !GetTempFileNameA(tempDirectory, "nth", 0, tempFile)) {
        std::cerr << "Could not create a temporary zero-image path.\n";
        return 91;
    }
    HANDLE zeroImage = CreateFileA(tempFile, GENERIC_READ | GENERIC_WRITE, 0,
                                   nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (zeroImage == INVALID_HANDLE_VALUE) {
        DeleteFileA(tempFile);
        std::cerr << "Could not create the temporary zero image.\n";
        return 92;
    }
    LARGE_INTEGER size{};
    size.QuadPart = static_cast<LONGLONG>(sizeMiB * 1024ULL * 1024ULL);
    const bool sized = SetFilePointerEx(zeroImage, size, nullptr, FILE_BEGIN) != FALSE &&
                       SetEndOfFile(zeroImage) != FALSE &&
                       FlushFileBuffers(zeroImage) != FALSE;
    CloseHandle(zeroImage);
    if (!sized) {
        DeleteFileA(tempFile);
        std::cerr << "Could not size the temporary zero image.\n";
        return 93;
    }
    std::cout << "DESTRUCTION MODE: the final " << sizeMiB
              << " MiB will be overwritten with zeros and read back.\n";
    const int result = TransferHpaImage(
        diskNumber, tempFile, expectedSerial, 0, true,
        "DESTROY HPA PHYSICALDRIVE");
    DeleteFileA(tempFile);
    if (result == 0) {
        std::cout << "DESTRUCTION VERDICT: PASS - the selected final range is zeroed; "
                     "native capacity remains exposed.\n";
    }
    return result;
}

int DestructiveIoTest(unsigned int diskNumber, const std::string& expectedSerial) {
    const auto path = PhysicalDrivePath(diskNumber);
    HANDLE device = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        std::cerr << "Cannot open PhysicalDrive" << diskNumber << ". Windows error "
                  << error << ": " << WindowsErrorMessage(error) << "\n";
        return 10;
    }

    const auto busType = QueryBusType(device);
    if (!busType || *busType != BusTypeUsb) {
        std::cerr << "REFUSED: the selected disk is not reported as USB.\n";
        CloseHandle(device);
        return 11;
    }
    if (!IsDiskOffline(device)) {
        std::cerr << "REFUSED: Windows reports this disk as online. First run:\n"
                  << "  Set-Disk -Number " << diskNumber << " -IsOffline $true\n";
        CloseHandle(device);
        return 12;
    }

    alignas(4096) std::array<UCHAR, kIdentifySize> identify{};
    if (!RunIdentify(device, identify)) {
        CloseHandle(device);
        return 13;
    }
    const auto actualSerial = IdentifyString(identify, 10, 10);
    const auto model = IdentifyString(identify, 27, 20);
    const auto normalizedActualSerial = NormalizeSerialForComparison(actualSerial);
    const auto normalizedExpectedSerial = NormalizeSerialForComparison(expectedSerial);
    if (!expectedSerial.empty() &&
        normalizedActualSerial != normalizedExpectedSerial) {
        std::cerr << "REFUSED: serial-number mismatch. Expected " << expectedSerial
                  << ", but the selected disk reports " << actualSerial << ".\n"
                  << "  normalized expected: [" << normalizedExpectedSerial << "] ("
                  << normalizedExpectedSerial.size() << " characters)\n"
                  << "  normalized reported: [" << normalizedActualSerial << "] ("
                  << normalizedActualSerial.size() << " characters)\n";
        CloseHandle(device);
        return 14;
    }

    const std::uint64_t sectors = CurrentAddressableSectors(identify);
    if (sectors == 0 || sectors > 0x10000000ULL) {
        std::cerr << "REFUSED: this guarded test only supports 28-bit-addressable test "
                     "drives.\n";
        CloseHandle(device);
        return 15;
    }
    const auto targetLba = static_cast<std::uint32_t>(sectors - 1);
    std::cout << "DESTRUCTIVE ATA I/O TEST\n"
              << "  disk: PhysicalDrive" << diskNumber << "\n"
              << "  model: " << model << "\n"
              << "  serial: " << actualSerial << "\n"
              << "  target LBA: " << targetLba << " (final sector)\n"
              << "The final sector will be permanently overwritten with zeros.\n\n";

    if (expectedSerial.empty()) {
        const std::string required = "DESTROY PHYSICALDRIVE" +
                                     std::to_string(diskNumber);
        std::cout << "Type exactly '" << required << "' to continue: ";
        std::string entered;
        std::getline(std::cin, entered);
        if (entered != required) {
            std::cerr << "REFUSED: destructive confirmation did not match.\n";
            CloseHandle(device);
            return 21;
        }
    }

    alignas(4096) std::array<UCHAR, kIdentifySize> original{};
    alignas(4096) std::array<UCHAR, kIdentifySize> pattern{};
    alignas(4096) std::array<UCHAR, kIdentifySize> verify{};
    if (!AtaReadSector28(device, targetLba, original)) {
        std::cout << "VERDICT: FAIL - ATA sector read did not pass through.\n";
        CloseHandle(device);
        return 16;
    }
    std::cout << "ATA sector read: PASS\n";

    for (std::size_t index = 0; index < pattern.size(); ++index) {
        pattern[index] = static_cast<UCHAR>((index * 131u + 0x5au) & 0xffu);
    }
    const std::string marker = "NOTHINGTHERE ATA DATA-OUT TEST";
    std::copy(marker.begin(), marker.end(), pattern.begin());

    if (!AtaWriteSector28(device, targetLba, pattern) || !AtaFlushCache(device)) {
        std::cout << "VERDICT: FAIL - ATA sector write/flush did not pass through.\n";
        CloseHandle(device);
        return 17;
    }
    verify.fill(0);
    if (!AtaReadSector28(device, targetLba, verify) || verify != pattern) {
        std::cout << "VERDICT: FAIL - written ATA test pattern could not be verified.\n";
        CloseHandle(device);
        return 18;
    }
    std::cout << "ATA sector write and read-back verification: PASS\n";

    std::array<UCHAR, kIdentifySize> zeros{};
    if (!AtaWriteSector28(device, targetLba, zeros) || !AtaFlushCache(device)) {
        std::cout << "VERDICT: FAIL - zero overwrite did not complete.\n";
        CloseHandle(device);
        return 19;
    }
    verify.fill(0xff);
    if (!AtaReadSector28(device, targetLba, verify) || verify != zeros) {
        std::cout << "VERDICT: FAIL - zero overwrite could not be verified.\n";
        CloseHandle(device);
        return 20;
    }
    std::cout << "ATA zero overwrite and verification: PASS\n"
              << "\nVERDICT: PASS - ATA data-in, data-out, cache flush, and verified "
                 "zero overwrite passed through the USB reader.\n";
    CloseHandle(device);
    return 0;
}

int PlanHpa(unsigned int diskNumber, std::uint64_t requestedMiB) {
    if (requestedMiB == 0 ||
        requestedMiB > std::numeric_limits<std::uint64_t>::max() / (1024ULL * 1024ULL)) {
        std::cerr << "REFUSED: HPA size must be a positive whole number of MiB.\n";
        return 30;
    }

    const auto path = PhysicalDrivePath(diskNumber);
    HANDLE device = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        std::cerr << "Cannot open PhysicalDrive" << diskNumber << ". Windows error "
                  << error << ": " << WindowsErrorMessage(error)
                  << "\nRun this program from an Administrator terminal.\n";
        return 31;
    }

    std::cout << "NOTHINGTHERE HPA PLAN (READ-ONLY)\n";
    PrintDeviceDescription(device, diskNumber);

    const auto busType = QueryBusType(device);
    if (!busType || *busType != BusTypeUsb) {
        std::cerr << "REFUSED: this milestone only accepts a USB-connected test disk.\n";
        CloseHandle(device);
        return 32;
    }
    if (IsWindowsSystemDisk(diskNumber)) {
        std::cerr << "REFUSED: the selected disk contains the running Windows volume, or "
                     "the system-disk check could not be completed.\n";
        CloseHandle(device);
        return 33;
    }

    alignas(4096) std::array<UCHAR, kIdentifySize> identify{};
    if (!RunIdentify(device, identify)) {
        std::cerr << "REFUSED: ATA IDENTIFY did not pass through this path.\n";
        CloseHandle(device);
        return 34;
    }

    const auto model = IdentifyString(identify, 27, 20);
    const auto serial = IdentifyString(identify, 10, 10);
    const auto currentSectors = CurrentAddressableSectors(identify);
    const bool hpaFeatureReported = (IdentifyWord(identify, 82) & (1u << 10)) != 0;
    const auto nativeSectors = QueryCredibleNativeSectors(device, currentSectors);
    const auto layout = QueryDiskLayout(device);

    if (!nativeSectors) {
        std::cerr << "REFUSED: no credible native-capacity value was returned.\n";
        CloseHandle(device);
        return 35;
    }
    if (!hpaFeatureReported) {
        std::cerr << "REFUSED: ATA IDENTIFY does not report HPA support.\n";
        CloseHandle(device);
        return 36;
    }
    if (currentSectors == 0 || currentSectors != *nativeSectors) {
        std::cerr << "REFUSED: the disk already has a capacity restriction or returned "
                     "inconsistent capacity data. Restore/audit it before planning a new HPA.\n";
        CloseHandle(device);
        return 37;
    }
    if (!layout.querySucceeded || layout.logicalSectorBytes == 0) {
        std::cerr << "REFUSED: Windows disk layout or sector size could not be read.\n";
        CloseHandle(device);
        return 38;
    }

    const std::uint64_t requestedBytes = requestedMiB * 1024ULL * 1024ULL;
    const std::uint64_t reserveSectors =
        (requestedBytes + layout.logicalSectorBytes - 1) / layout.logicalSectorBytes;
    if (reserveSectors == 0 || reserveSectors >= *nativeSectors) {
        std::cerr << "REFUSED: requested HPA is larger than the usable disk.\n";
        CloseHandle(device);
        return 39;
    }

    const std::uint64_t plannedVisibleSectors = *nativeSectors - reserveSectors;
    const std::uint64_t lastPartitionEndSector =
        (layout.lastPartitionEndBytes + layout.logicalSectorBytes - 1) /
        layout.logicalSectorBytes;
    const std::uint64_t safetyGapSectors =
        (1024ULL * 1024ULL + layout.logicalSectorBytes - 1) /
        layout.logicalSectorBytes;
    const bool partitionsFit =
        lastPartitionEndSector == 0 ||
        (lastPartitionEndSector <= plannedVisibleSectors &&
         plannedVisibleSectors - lastPartitionEndSector >= safetyGapSectors);

    std::cout << "\nPlan summary:\n"
              << "  ATA model: " << model << "\n"
              << "  ATA serial: " << serial << "\n"
              << "  logical sector size: " << layout.logicalSectorBytes << " bytes\n"
              << "  current/native sectors: " << currentSectors << " / "
              << *nativeSectors << "\n"
              << "  partition style: " << PartitionStyleName(layout.style) << "\n"
              << "  partition entries: " << layout.partitionCount << "\n"
              << "  last partition end sector: " << lastPartitionEndSector << "\n"
              << "  requested hidden area: " << requestedMiB << " MiB ("
              << reserveSectors << " sectors)\n"
              << "  planned visible sectors: " << plannedVisibleSectors << "\n"
              << "  planned hidden LBA range: " << plannedVisibleSectors << ".."
              << (*nativeSectors - 1) << "\n";

    if (!partitionsFit) {
        std::cerr << "\nNOT READY: a partition reaches into the proposed hidden area or "
                     "does not leave the 1 MiB safety gap. Shrink/remove partitions first.\n";
        CloseHandle(device);
        return 40;
    }
    if (layout.style == PARTITION_STYLE_GPT) {
        std::cerr << "\nNOT READY: GPT stores a backup header at the end of the disk. "
                     "GPT relocation and verification are not implemented yet.\n";
        CloseHandle(device);
        return 41;
    }

    std::cout << "\nPLAN VERDICT: READY - the ATA path, HPA capability, capacity values, "
                 "and partition boundary passed the read-only checks.\n"
                 "No disk sectors or HPA settings were changed.\n";
    CloseHandle(device);
    return 0;
}

int TestDisk(unsigned int diskNumber) {
    const auto path = PhysicalDrivePath(diskNumber);
    HANDLE device = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        std::cerr << "Cannot open PhysicalDrive" << diskNumber << ". Windows error "
                  << error << ": " << WindowsErrorMessage(error)
                  << "\nRun this program from an Administrator terminal.\n";
        return 2;
    }

    std::cout << "Selected device:\n";
    PrintDeviceDescription(device, diskNumber);
    std::cout << "\nOnly ATA IDENTIFY and READ NATIVE MAX commands will be sent.\n\n";

    alignas(4096) std::array<UCHAR, kIdentifySize> identify{};
    if (!RunIdentify(device, identify)) {
        std::cout << "\nVERDICT: FAIL/INCONCLUSIVE - ATA PASS-THROUGH(16) IDENTIFY did not "
                     "complete.\n";
        CloseHandle(device);
        return 3;
    }

    const auto model = IdentifyString(identify, 27, 20);
    const auto serial = IdentifyString(identify, 10, 10);
    const auto firmware = IdentifyString(identify, 23, 4);
    const auto currentSectors = CurrentAddressableSectors(identify);
    const bool hpaFeatureReported = (IdentifyWord(identify, 82) & (1u << 10)) != 0;

    std::cout << "ATA IDENTIFY succeeded:\n"
              << "  model: " << model << "\n"
              << "  serial: " << serial << "\n"
              << "  firmware: " << firmware << "\n"
              << "  current addressable sectors: " << currentSectors << "\n"
              << "  HPA feature reported: " << (hpaFeatureReported ? "yes" : "no")
              << "\n";

    const auto nativeSectors = QueryCredibleNativeSectors(device, currentSectors);

    const auto dco = RunDcoIdentify(device);
    if (dco.succeeded) {
        std::cout << "DCO IDENTIFY succeeded:\n"
                  << "  revision: 0x" << std::hex << dco.revision << std::dec << "\n"
                  << "  maximum LBA field: " << dco.maximumLbaField << "\n"
                  << "  checksum: "
                  << (dco.checksumValid ? "valid" :
                      (dco.checksumPresent ? "invalid" : "not provided"))
                  << "\n";
    } else {
        std::cout << "DCO IDENTIFY: unsupported or blocked\n";
    }

    if (!nativeSectors) {
        std::cout << "\nVERDICT: PARTIAL/INCONCLUSIVE - ATA IDENTIFY passed, but the HPA "
                     "native-capacity query did not. The reader, Windows USB stack, or drive "
                     "may be blocking that command.\n";
        CloseHandle(device);
        return 4;
    }

    std::cout << "  native sectors: " << *nativeSectors << "\n";
    if (currentSectors != 0 && *nativeSectors > currentSectors) {
        std::cout << "  HPA state: enabled ("
                  << (*nativeSectors - currentSectors) << " sectors hidden)\n";
    } else if (currentSectors == *nativeSectors) {
        std::cout << "  HPA state: disabled\n";
    } else {
        std::cout << "  HPA state: invalid result - native capacity is smaller than "
                     "current capacity\n"
                  << "\nVERDICT: INCONCLUSIVE - the command returned ATA registers, but "
                     "their values are not credible. The bridge, Windows driver, or drive "
                     "did not provide a usable READ NATIVE MAX result.\n";
        CloseHandle(device);
        return 5;
    }

    std::cout << "\nHPA READ NATIVE MAX: PASS\n"
              << "DCO IDENTIFY: " << (dco.succeeded ? "PASS" : "NOT CONFIRMED") << "\n"
              << "VERDICT: "
              << (dco.succeeded ?
                  "PASS - basic ATA, HPA query, and DCO query passed through." :
                  "PARTIAL - basic ATA and HPA query passed; DCO was not confirmed.")
              << "\n";
    CloseHandle(device);
    return 0;
}

void PrintUsage(const char* executable) {
    std::cout << "NothingThere v0.2 - experimental HPA lifecycle manager\n\n"
              << "Usage:\n"
              << "  " << executable << " --list\n"
              << "  " << executable << " --disk NUMBER\n\n"
              << "  " << executable
              << " --plan-hpa --disk NUMBER --size-mib MIB\n\n"
              << "  " << executable
              << " --create-hpa --disk NUMBER --size-mib MIB --serial EXACT_SERIAL\n\n"
              << "  " << executable
              << " --restore-native --disk NUMBER --serial EXACT_SERIAL\n\n"
              << "  " << executable
              << " --write-hpa-image --disk NUMBER --image FILE --serial EXACT_SERIAL\n\n"
              << "  " << executable
              << " --read-hpa-image --disk NUMBER --image NEW_FILE --size-mib MIB "
                 "--serial EXACT_SERIAL\n\n"
              << "  " << executable
              << " --destroy-hpa --disk NUMBER --size-mib MIB --serial EXACT_SERIAL\n\n"
              << "  " << executable
              << " --destructive-io-test --disk NUMBER --serial EXACT_SERIAL "
                 "--confirm-destroy\n\n"
              << "  " << executable
              << " --destructive-io-test --disk NUMBER --confirm-destroy\n\n"
              << "Run from an Administrator terminal. Always identify the disk by model, "
                 "serial, and size before testing.\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--list") {
        ListDisks();
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--disk") {
        try {
            std::size_t consumed = 0;
            const unsigned long parsed = std::stoul(argv[2], &consumed, 10);
            if (consumed != std::string(argv[2]).size() || parsed > 63) {
                throw std::out_of_range("disk number");
            }
            return TestDisk(static_cast<unsigned int>(parsed));
        } catch (...) {
            std::cerr << "Invalid physical-disk number.\n";
            return 1;
        }
    }
    if (argc == 6 && std::string(argv[1]) == "--plan-hpa" &&
        std::string(argv[2]) == "--disk" &&
        std::string(argv[4]) == "--size-mib") {
        try {
            std::size_t diskConsumed = 0;
            std::size_t sizeConsumed = 0;
            const unsigned long parsedDisk = std::stoul(argv[3], &diskConsumed, 10);
            const unsigned long long parsedSize =
                std::stoull(argv[5], &sizeConsumed, 10);
            if (diskConsumed != std::string(argv[3]).size() || parsedDisk > 63 ||
                sizeConsumed != std::string(argv[5]).size() || parsedSize == 0) {
                throw std::out_of_range("arguments");
            }
            return PlanHpa(static_cast<unsigned int>(parsedDisk),
                           static_cast<std::uint64_t>(parsedSize));
        } catch (...) {
            std::cerr << "Invalid HPA planning arguments.\n";
            return 1;
        }
    }
    if (argc == 8 && std::string(argv[1]) == "--create-hpa" &&
        std::string(argv[2]) == "--disk" &&
        std::string(argv[4]) == "--size-mib" &&
        std::string(argv[6]) == "--serial") {
        try {
            std::size_t diskConsumed = 0;
            std::size_t sizeConsumed = 0;
            const unsigned long parsedDisk = std::stoul(argv[3], &diskConsumed, 10);
            const unsigned long long parsedSize =
                std::stoull(argv[5], &sizeConsumed, 10);
            if (diskConsumed != std::string(argv[3]).size() || parsedDisk > 63 ||
                sizeConsumed != std::string(argv[5]).size() || parsedSize == 0 ||
                std::string(argv[7]).empty()) {
                throw std::out_of_range("arguments");
            }
            return ChangeHpa(static_cast<unsigned int>(parsedDisk),
                             static_cast<std::uint64_t>(parsedSize), argv[7], false);
        } catch (...) {
            std::cerr << "Invalid create-HPA arguments.\n";
            return 1;
        }
    }
    if (argc == 6 && std::string(argv[1]) == "--restore-native" &&
        std::string(argv[2]) == "--disk" &&
        std::string(argv[4]) == "--serial" && !std::string(argv[5]).empty()) {
        try {
            std::size_t consumed = 0;
            const unsigned long parsedDisk = std::stoul(argv[3], &consumed, 10);
            if (consumed != std::string(argv[3]).size() || parsedDisk > 63) {
                throw std::out_of_range("arguments");
            }
            return ChangeHpa(static_cast<unsigned int>(parsedDisk), 0, argv[5], true);
        } catch (...) {
            std::cerr << "Invalid restore-native arguments.\n";
            return 1;
        }
    }
    if (argc == 8 && std::string(argv[1]) == "--write-hpa-image" &&
        std::string(argv[2]) == "--disk" &&
        std::string(argv[4]) == "--image" &&
        std::string(argv[6]) == "--serial") {
        try {
            std::size_t consumed = 0;
            const unsigned long parsedDisk = std::stoul(argv[3], &consumed, 10);
            if (consumed != std::string(argv[3]).size() || parsedDisk > 63 ||
                std::string(argv[5]).empty() || std::string(argv[7]).empty()) {
                throw std::out_of_range("arguments");
            }
            return TransferHpaImage(static_cast<unsigned int>(parsedDisk), argv[5],
                                    argv[7], 0, true);
        } catch (...) {
            std::cerr << "Invalid write-HPA-image arguments.\n";
            return 1;
        }
    }
    if (argc == 10 && std::string(argv[1]) == "--read-hpa-image" &&
        std::string(argv[2]) == "--disk" &&
        std::string(argv[4]) == "--image" &&
        std::string(argv[6]) == "--size-mib" &&
        std::string(argv[8]) == "--serial") {
        try {
            std::size_t diskConsumed = 0;
            std::size_t sizeConsumed = 0;
            const unsigned long parsedDisk = std::stoul(argv[3], &diskConsumed, 10);
            const unsigned long long parsedSize =
                std::stoull(argv[7], &sizeConsumed, 10);
            if (diskConsumed != std::string(argv[3]).size() || parsedDisk > 63 ||
                sizeConsumed != std::string(argv[7]).size() || parsedSize == 0 ||
                std::string(argv[5]).empty() || std::string(argv[9]).empty()) {
                throw std::out_of_range("arguments");
            }
            return TransferHpaImage(static_cast<unsigned int>(parsedDisk), argv[5],
                                    argv[9], parsedSize, false);
        } catch (...) {
            std::cerr << "Invalid read-HPA-image arguments.\n";
            return 1;
        }
    }
    if (argc == 8 && std::string(argv[1]) == "--destroy-hpa" &&
        std::string(argv[2]) == "--disk" &&
        std::string(argv[4]) == "--size-mib" &&
        std::string(argv[6]) == "--serial") {
        try {
            std::size_t diskConsumed = 0;
            std::size_t sizeConsumed = 0;
            const unsigned long parsedDisk = std::stoul(argv[3], &diskConsumed, 10);
            const unsigned long long parsedSize =
                std::stoull(argv[5], &sizeConsumed, 10);
            if (diskConsumed != std::string(argv[3]).size() || parsedDisk > 63 ||
                sizeConsumed != std::string(argv[5]).size() || parsedSize == 0 ||
                std::string(argv[7]).empty()) {
                throw std::out_of_range("arguments");
            }
            return ZeroHpaRange(static_cast<unsigned int>(parsedDisk), parsedSize,
                                argv[7]);
        } catch (...) {
            std::cerr << "Invalid destroy-HPA arguments.\n";
            return 1;
        }
    }
    if (argc == 7 && std::string(argv[1]) == "--destructive-io-test" &&
        std::string(argv[2]) == "--disk" && std::string(argv[4]) == "--serial" &&
        std::string(argv[6]) == "--confirm-destroy") {
        try {
            std::size_t consumed = 0;
            const unsigned long parsed = std::stoul(argv[3], &consumed, 10);
            if (consumed != std::string(argv[3]).size() || parsed > 63 ||
                std::string(argv[5]).empty()) {
                throw std::out_of_range("arguments");
            }
            return DestructiveIoTest(static_cast<unsigned int>(parsed), argv[5]);
        } catch (...) {
            std::cerr << "Invalid destructive-test arguments.\n";
            return 1;
        }
    }
    if (argc == 5 && std::string(argv[1]) == "--destructive-io-test" &&
        std::string(argv[2]) == "--disk" &&
        std::string(argv[4]) == "--confirm-destroy") {
        try {
            std::size_t consumed = 0;
            const unsigned long parsed = std::stoul(argv[3], &consumed, 10);
            if (consumed != std::string(argv[3]).size() || parsed > 63) {
                throw std::out_of_range("arguments");
            }
            return DestructiveIoTest(static_cast<unsigned int>(parsed), {});
        } catch (...) {
            std::cerr << "Invalid destructive-test arguments.\n";
            return 1;
        }
    }
    PrintUsage(argv[0]);
    return 1;
}
