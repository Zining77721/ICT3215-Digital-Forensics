#include "ata_transport.h"
#include "physical_store.h"
#include "capacity_refresh.h"
#include "usb_cycle.h"
#include "tripwire_marker.h"

namespace {

bool ConfirmExact(const std::string& required) {
    std::cout << "Type exactly '" << required << "' to continue: ";
    std::string entered;
    std::getline(std::cin, entered);
    return entered == required;
}

int ChangeHpa(unsigned int diskNumber, std::uint64_t requestedMiB,
              const std::string& expectedSerial, bool restoreNative, bool persistent) {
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
        const auto layout = QueryDiskLayout(device);
        if (!layout.querySucceeded || layout.logicalSectorBytes != 512 ||
            (layout.style != PARTITION_STYLE_MBR && layout.style != PARTITION_STYLE_RAW)) {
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
        if (currentSectors != *nativeSectors && currentSectors != targetSectors) {
            std::cerr << "REFUSED: an HPA with a different boundary already exists.\n";
            CloseHandle(device);
            return 57;
        }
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
    } else if (!persistent && currentSectors == *nativeSectors) {
        std::cout << "Native capacity is already exposed; the saved power-on boundary is unchanged.\n";
        CloseHandle(device);
        return 0;
    }

    const auto targetMaximumLba = static_cast<std::uint32_t>(targetSectors - 1);
    std::cout << "\nHPA CAPACITY CHANGE (" << (persistent ? "PERSISTENT" : "THIS SESSION ONLY") << ")\n"
              << "  disk: PhysicalDrive" << diskNumber << "\n"
              << "  model: " << model << "\n"
              << "  ATA serial: " << serial << "\n"
              << "  current sectors: " << currentSectors << "\n"
              << "  native sectors: " << *nativeSectors << "\n"
              << "  requested sectors after command: " << targetSectors << "\n";

    const std::string required =
        std::string(restoreNative ? (persistent ? "REMOVE HPA PHYSICALDRIVE" : "RESTORE NATIVE PHYSICALDRIVE") :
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

    // Permanent removal must send the non-volatile command even when a temporary
    // opening already makes IDENTIFY report native capacity.
    if (!SetMaxAddress28(device, targetMaximumLba, persistent)) {
        std::cerr << "VERDICT: FAIL - SET MAX ADDRESS was not accepted.\n";
        if (persistent) std::cerr << "The drive may permit only one persistent SET MAX per power cycle. "
            "No reset or temporary fallback was attempted; reconnect and retry the same operation.\n";
        CloseHandle(device);
        return 64;
    }

    identify.fill(0);
    if (!RunIdentify(device, identify)) {
        std::cerr << "VERDICT: INCONCLUSIVE - SET MAX was accepted by the transport, "
                     "but post-command ATA IDENTIFY failed. Keep the disk offline and re-identify it.\n";
        CloseHandle(device);
        return 65;
    }
    const auto verifiedSectors = CurrentAddressableSectors(identify);
    if (verifiedSectors != targetSectors) {
        std::cerr << "VERDICT: FAIL/INCONCLUSIVE - expected " << targetSectors
                  << " visible sectors, ATA IDENTIFY reports " << verifiedSectors
                  << ". Keep the disk offline and re-check before proceeding.\n";
        CloseHandle(device);
        return 66;
    }

    std::cout << "VERDICT: PASS - ATA IDENTIFY verified " << verifiedSectors
              << " visible sectors. "
              << (restoreNative ? (persistent ? "Persistent HPA removed; native power-on capacity requested.\n" :
                    "Native capacity temporarily exposed; saved concealment remains unchanged.\n") :
                  (persistent ? "Persistent HPA command accepted; verify survival after a power cycle.\n" :
                    "Session boundary reapplied; saved persistent concealment remains unchanged.\n"));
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
                 const std::string& expectedSerial, bool verifyOnly = false) {
    std::uint64_t base = 0, sectors = 0;
    HANDLE disk = OpenVaultRegion({diskNumber, sizeMiB, expectedSerial}, base, sectors);
    if (disk == INVALID_HANDLE_VALUE) return 90;
    const auto close = [&]() { CloseHandle(disk); };
    if (!verifyOnly && !ConfirmExact("DESTROY HPA PHYSICALDRIVE" + std::to_string(diskNumber))) {
        close(); return 91;
    }
    if (!verifyOnly) {
        bool marked = false;
        for (const auto sector : nthtripwire::MarkerSectors(sectors)) {
            std::array<std::uint8_t, 512> header{};
            if (!AtaTransferSectors28(disk, base + sector, header.data(), 1, false)) { close(); return 95; }
            marked = marked || nthtripwire::LooksLikeMarker(header.data());
        }
        if (marked) {
            const bool erased = nthtripwire::ErasePayloadThenMarkers(sectors,
                [&](auto sector, auto* data, auto count) { return AtaTransferSectors28(disk, base + sector, data, count, false); },
                [&](auto sector, const auto* data, auto count) {
                    return AtaTransferSectors28(disk, base + sector, const_cast<UCHAR*>(data), count, true);
                }, [&]() { return AtaFlushCache(disk); });
            close();
            if (!erased) { std::cerr << "Marked HPA erasure failed; surviving markers must be retained for recovery.\n"; return 95; }
            std::cout << "DESTRUCTION VERDICT: PASS - all reserved bytes zeroed and verified; tripwire markers cleared last.\n";
            return 0;
        }
    }
    constexpr DWORD chunk = 64 * 1024;
    std::vector<std::uint8_t> zeros(chunk, 0), check(chunk);
    const auto bytes = sectors * 512;
    for (std::uint64_t offset = 0; !verifyOnly && offset < bytes;) {
        const auto count = static_cast<DWORD>(std::min<std::uint64_t>(chunk, bytes - offset));
        if (!AtaTransferSectors28(disk, base + offset / 512, zeros.data(), count / 512, true)) {
            std::cerr << "Zero write failed. Keep disk offline.\n"; close(); return 93;
        }
        offset += count;
    }
    if (!verifyOnly && !AtaFlushCache(disk)) { close(); return 94; }
    for (std::uint64_t offset = 0; offset < bytes;) {
        const auto count = static_cast<DWORD>(std::min<std::uint64_t>(chunk, bytes - offset));
        if (!AtaTransferSectors28(disk, base + offset / 512, check.data(), count / 512, false) ||
            !std::all_of(check.begin(), check.begin() + count, [](std::uint8_t value) { return value == 0; })) {
            std::cerr << "Zero verification failed. Keep disk offline.\n"; close(); return 95;
        }
        offset += count;
    }
    close();
    if (verifyOnly) {
        std::cout << "ZERO VERIFY PASS - every byte in the selected final " << sizeMiB << " MiB is zero; no bytes were written.\n";
        return 0;
    }
    std::cout << "DESTRUCTION VERDICT: PASS - every byte in the selected final " << sizeMiB
              << " MiB was written as zero and verified; native capacity remains exposed.\n";
    return 0;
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
    std::cout << "\nRead-only ATA identity/native-capacity, DCO and Windows/SCSI capacity queries will be sent.\n\n";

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

    GET_LENGTH_INFORMATION windowsLength{};
    DWORD lengthReturned = 0;
    const bool haveLength = DeviceIoControl(device, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0,
        &windowsLength, sizeof(windowsLength), &lengthReturned, nullptr) &&
        lengthReturned >= sizeof(windowsLength) && windowsLength.Length.QuadPart > 0;
    const auto bridgeBytes = ReadBridgeCapacity(device);
    const auto ataBytes = currentSectors * 512;
    std::cout << "  ATA visible bytes: " << ataBytes << "\n";
    if (haveLength) std::cout << "  Windows disk bytes: " << windowsLength.Length.QuadPart << "\n";
    if (bridgeBytes) std::cout << "  USB/SCSI reported bytes: " << *bridgeBytes << "\n";
    if (!haveLength || static_cast<std::uint64_t>(windowsLength.Length.QuadPart) != ataBytes ||
        (bridgeBytes && *bridgeBytes != ataBytes))
        std::cout << "WINDOWS CAPACITY NOT VERIFIED - ATA state alone does not establish Windows concealment.\n";

    const auto testBus=QueryBusType(device);
    if (testBus && *testBus == BusTypeUsb) {
        const auto plan=FindUsbCyclePlan(diskNumber);
        if (plan) std::wcout << L"USB auto-refresh mapping available: " << plan->bridgeId << L", hub port " << plan->port
            << L". Actual port-cycle support requires hardware verification.\n";
        else std::cout << "USB auto-refresh mapping unavailable; manual reconnect remains the fallback.\n";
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
    std::cout << "NothingThere v0.9.2 - HPA storage manager\n\n"
              << "Usage:\n"
              << "  " << executable << " --list\n"
              << "  " << executable << " --disk NUMBER\n\n"
              << "  " << executable << " --disk-state --disk NUMBER --serial EXACT_SERIAL\n\n"
              << "  " << executable << " --refresh-capacity --disk NUMBER --serial EXACT_SERIAL\n\n"
              << "  " << executable
              << " --plan-hpa --disk NUMBER --size-mib MIB\n\n"
              << "  " << executable
              << " --create-hpa --disk NUMBER --size-mib MIB --serial EXACT_SERIAL\n\n"
              << "  " << executable
              << " --restore-native --disk NUMBER --serial EXACT_SERIAL\n\n"
              << "  " << executable << " --conceal-session --disk NUMBER --size-mib MIB --serial EXACT_SERIAL\n\n"
              << "  " << executable << " --remove-hpa --disk NUMBER --serial EXACT_SERIAL\n\n"
              << "  " << executable << " --usb-cycle-info --disk NUMBER --serial EXACT_SERIAL --expected-bytes BYTES\n\n"
              << "  " << executable << " --cycle-usb --disk NUMBER --serial EXACT_SERIAL --expected-bytes BYTES\n\n"
              << "  " << executable
              << " --write-hpa-image --disk NUMBER --image FILE --serial EXACT_SERIAL\n\n"
              << "  " << executable
              << " --read-hpa-image --disk NUMBER --image NEW_FILE --size-mib MIB "
                 "--serial EXACT_SERIAL\n\n"
              << "  " << executable
              << " --destroy-hpa --disk NUMBER --size-mib MIB --serial EXACT_SERIAL\n\n"
              << "  " << executable << " --verify-zero-hpa --disk NUMBER --size-mib MIB --serial EXACT_SERIAL\n\n"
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
    if (argc == 8 && (std::string(argv[1]) == "--cycle-usb" || std::string(argv[1]) == "--usb-cycle-info") &&
        std::string(argv[2]) == "--disk" && std::string(argv[4]) == "--serial" &&
        std::string(argv[6]) == "--expected-bytes") {
        try {
            const std::string disk=argv[3], bytes=argv[7];
            if (disk.empty() || bytes.empty() || std::string(argv[5]).empty() ||
                disk.find_first_not_of("0123456789") != std::string::npos ||
                bytes.find_first_not_of("0123456789") != std::string::npos) return 1;
            const auto number=std::stoul(disk); const auto expected=std::stoull(bytes);
            if (number>63 || !expected || expected%512 || expected>0x10000000ULL*512) return 1;
            const bool inspect=std::string(argv[1]) == "--usb-cycle-info";
            if (!inspect && !ConfirmExact("CYCLE USB PHYSICALDRIVE" + std::to_string(number))) return 126;
            return CycleUsbDisk(static_cast<unsigned>(number),argv[5],expected,inspect);
        } catch (...) { return 1; }
    }
    if (argc == 6 && std::string(argv[1]) == "--refresh-capacity" &&
        std::string(argv[2]) == "--disk" && std::string(argv[4]) == "--serial") {
        try {
            const std::string value = argv[3];
            if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos ||
                std::string(argv[5]).empty()) return 1;
            const auto number = std::stoul(value);
            if (number > 63) return 1;
            return RefreshDiskCapacity(static_cast<unsigned>(number), argv[5]);
        } catch (...) { return 1; }
    }

    if (argc == 6 && std::string(argv[1]) == "--disk-state" &&
        std::string(argv[2]) == "--disk" && std::string(argv[4]) == "--serial") {
        try {
            const std::string value = argv[3];
            if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
                return 1;
            const auto disk = std::stoul(value);
            if (disk > 63 || std::string(argv[5]).empty()) return 1;
            HANDLE h = CreateFileW(PhysicalDrivePath(static_cast<unsigned>(disk)).c_str(),
                GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                std::cerr << "Cannot open disk for state validation: " << WindowsErrorMessage(GetLastError()) << "\n";
                return 2;
            }
            const auto bus = QueryBusType(h);
            alignas(4096) std::array<UCHAR, kIdentifySize> data{};
            if (!bus || *bus != BusTypeUsb || IsWindowsSystemDisk(static_cast<unsigned>(disk)) ||
                !RunIdentify(h, data) || NormalizeSerialForComparison(IdentifyString(data, 10, 10)) !=
                NormalizeSerialForComparison(argv[5])) {
                std::cerr << "REFUSED: ATA identity/serial, USB path or non-system-disk validation failed.\n";
                CloseHandle(h); return 3;
            }
            const auto current = CurrentAddressableSectors(data);
            const auto native = QueryCredibleNativeSectors(h, current);
            const auto layout = QueryDiskLayout(h);
            if (!native || !current || current > *native || *native > 0x10000000ULL ||
                !(IdentifyWord(data, 82) & (1u << 10)) || !layout.querySucceeded ||
                layout.logicalSectorBytes != 512 || layout.style == PARTITION_STYLE_GPT) {
                std::cerr << "REFUSED: requires credible legacy HPA capacity, 512-byte sectors and a RAW/MBR layout.\n";
                CloseHandle(h);
                return 4;
            }
            // A read-only discovery anchor survives a move to a clean installation,
            // including when native capacity is exposed and no local HPA receipt exists.
            nthtripwire::Marker anchor{};
            if (current == *native && AtaTransferSectors28(h, *native - 1,
                    reinterpret_cast<UCHAR*>(&anchor), 1, false) &&
                nthtripwire::ValidShape(anchor) && anchor.nativeSectors == *native) {
                std::cout << "NTH_TRIPWIRE_REGION_MIB " << std::dec << anchor.regionSectors / 2048 << "\n";
            }
            CloseHandle(h);
            std::cout << "NTH_STATE " << std::dec << *native << " " << current << "\n";
            return 0;
        } catch (...) { return 1; }
    }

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
    if (argc == 8 && (std::string(argv[1]) == "--create-hpa" || std::string(argv[1]) == "--conceal-session") &&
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
                             static_cast<std::uint64_t>(parsedSize), argv[7], false,
                             std::string(argv[1]) == "--create-hpa");
        } catch (...) {
            std::cerr << "Invalid create-HPA arguments.\n";
            return 1;
        }
    }
    if (argc == 6 && (std::string(argv[1]) == "--restore-native" || std::string(argv[1]) == "--remove-hpa") &&
        std::string(argv[2]) == "--disk" &&
        std::string(argv[4]) == "--serial" && !std::string(argv[5]).empty()) {
        try {
            std::size_t consumed = 0;
            const unsigned long parsedDisk = std::stoul(argv[3], &consumed, 10);
            if (consumed != std::string(argv[3]).size() || parsedDisk > 63) {
                throw std::out_of_range("arguments");
            }
            return ChangeHpa(static_cast<unsigned int>(parsedDisk), 0, argv[5], true,
                             std::string(argv[1]) == "--remove-hpa");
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
    if (argc == 8 && (std::string(argv[1]) == "--destroy-hpa" || std::string(argv[1]) == "--verify-zero-hpa") &&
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
                                argv[7], std::string(argv[1]) == "--verify-zero-hpa");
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
