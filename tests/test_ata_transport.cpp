// Every device-control request is intercepted. This executable never opens a disk.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#include <ntddscsi.h>
BOOL WINAPI SimulatedIoctl(HANDLE, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
HANDLE WINAPI SimulatedOpen(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
BOOL WINAPI SimulatedClose(HANDLE);
void WINAPI SimulatedSleep(DWORD);
#define DeviceIoControl SimulatedIoctl
#define CreateFileW SimulatedOpen
#define CloseHandle SimulatedClose
#define Sleep SimulatedSleep
#include "../src/ata_transport.h"
#undef DeviceIoControl
#undef CreateFileW
#undef CloseHandle
#undef Sleep
#include <stdexcept>

namespace {
constexpr std::uint32_t native = 2048;
std::uint32_t current = native, saved = native, persistentWrites = 0, calls = 0;
bool shortTransfer = false, ataError = false;
std::vector<UCHAR> media(native * 512, 0xa5);
std::vector<std::uint32_t> chunkCounts;
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct InspectionFixture {
    HANDLE openHandle{INVALID_HANDLE_VALUE};
    unsigned opens{}, closes{}, waits{};
    unsigned unavailableThrough{};
    DWORD firstOpenError{};
    bool legacyOnly{};
} inspection;
void Descriptor(SptdWithSense& packet, bool error) {
    packet.request.ScsiStatus = 2;
    packet.sense[0] = 0x72;
    packet.sense[7] = 14;
    packet.sense[8] = 0x09;
    packet.sense[9] = 12;
    packet.sense[11] = error ? 4 : 0;
    packet.sense[21] = error ? 0x51 : 0x50;
}
void PowerCycle() { current = saved; persistentWrites = 0; }
}

HANDLE WINAPI SimulatedOpen(LPCWSTR path, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) {
    Check(PhysicalDrivePath(1) == path, "Inspection switched disk numbers");
    Check(inspection.openHandle == INVALID_HANDLE_VALUE, "Inspection leaked the previous handle");
    if (++inspection.opens == 1 && inspection.firstOpenError) {
        SetLastError(inspection.firstOpenError);
        return INVALID_HANDLE_VALUE;
    }
    inspection.openHandle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(inspection.opens));
    return inspection.openHandle;
}

BOOL WINAPI SimulatedClose(HANDLE device) {
    Check(device == inspection.openHandle, "Inspection closed the wrong handle");
    inspection.openHandle = INVALID_HANDLE_VALUE;
    ++inspection.closes;
    return TRUE;
}

void WINAPI SimulatedSleep(DWORD milliseconds) {
    Check(inspection.openHandle == INVALID_HANDLE_VALUE && milliseconds > 0,
          "Inspection waited with a stale handle open");
    ++inspection.waits;
}

BOOL WINAPI SimulatedIoctl(HANDLE device, DWORD code, LPVOID input, DWORD, LPVOID, DWORD,
                           LPDWORD returned, LPOVERLAPPED) {
    ++calls;
    if (code != IOCTL_SCSI_PASS_THROUGH_DIRECT) return FALSE;
    auto& packet = *static_cast<SptdWithSense*>(input);
    auto& req = packet.request;
    const bool legacy = req.CdbLength == 12 && req.Cdb[0] == 0xa1;
    if (req.Cdb[legacy ? 9 : 14] == 0xec) {
        Check(device == inspection.openHandle && req.DataIn == SCSI_IOCTL_DATA_IN &&
              req.DataTransferLength == kIdentifySize, "Inspection sent an invalid IDENTIFY request");
        if (inspection.opens <= inspection.unavailableThrough) {
            SetLastError(ERROR_DEV_NOT_EXIST);
            return FALSE;
        }
        if (inspection.legacyOnly && !legacy) Descriptor(packet, true);
        else static_cast<UCHAR*>(req.DataBuffer)[0] = 7;
        *returned = sizeof(packet);
        return TRUE;
    }
    Check(req.Cdb[0] == 0x85 && req.CdbLength == 16, "Expected SAT(16), not SCSI block I/O");
    const std::uint32_t lba = req.Cdb[8] | (req.Cdb[10] << 8) | (req.Cdb[12] << 16) |
        ((req.Cdb[13] & 0x0f) << 24);
    const auto command = req.Cdb[14];
    if (command == 0xf9) {
        const bool persistent = req.Cdb[6] == 1;
        const bool reject = lba >= native || (persistent && persistentWrites != 0);
        Descriptor(packet, reject);
        if (!reject) {
            current = lba + 1;
            if (persistent) { saved = current; ++persistentWrites; }
        }
    } else if (command == 0x20 || command == 0x30) {
        const auto count = static_cast<std::uint32_t>(req.Cdb[6]);
        Check(count > 0 && count <= 128 && req.DataTransferLength == count * 512, "Invalid SAT transfer size");
        Check(reinterpret_cast<std::uintptr_t>(req.DataBuffer) % 4096 == 0, "Unaligned SAT data buffer");
        const bool write = command == 0x30;
        Check(req.DataIn == (write ? SCSI_IOCTL_DATA_OUT : SCSI_IOCTL_DATA_IN), "Wrong transfer direction");
        Check(req.Cdb[1] == (write ? 0x0a : 0x08) && req.Cdb[2] == (write ? 0x06 : 0x0e), "Wrong PIO protocol");
        if (ataError || lba + count > current) { Descriptor(packet, true); return TRUE; }
        chunkCounts.push_back(count);
        auto* data = static_cast<UCHAR*>(req.DataBuffer);
        if (write) std::copy_n(data, count * 512, media.data() + lba * 512);
        else std::copy_n(media.data() + lba * 512, count * 512, data);
        if (shortTransfer) req.DataTransferLength -= 512;
    } else if (command != 0xe7) { throw std::runtime_error("Unexpected ATA command"); }
    *returned = sizeof(packet);
    return TRUE;
}

void TestInspectionRetry() {
    alignas(4096) std::array<UCHAR, kIdentifySize> identify{};
    inspection.unavailableThrough = 1;
    auto result = OpenDiskForInspection(1, identify);
    Check(result.exitCode == 0 && result.device == inspection.openHandle && identify[0] == 7 &&
          inspection.opens == 2 && inspection.closes == 1 && inspection.waits == 1,
          "Error 55 did not reopen the device before retrying IDENTIFY");
    SimulatedClose(result.device);

    inspection = {};
    inspection.firstOpenError = ERROR_FILE_NOT_FOUND;
    result = OpenDiskForInspection(1, identify);
    Check(result.exitCode == 0 && inspection.opens == 2 && inspection.waits == 1,
          "A temporarily missing device did not reopen");
    SimulatedClose(result.device);

    inspection = {};
    inspection.unavailableThrough = 99;
    result = OpenDiskForInspection(1, identify);
    Check(result.exitCode == 3 && result.device == INVALID_HANDLE_VALUE &&
          inspection.opens == 6 && inspection.closes == inspection.opens && inspection.waits == 5,
          "An unavailable device exceeded the retry limit or leaked a handle");

    inspection = {};
    inspection.firstOpenError = ERROR_ACCESS_DENIED;
    result = OpenDiskForInspection(1, identify);
    Check(result.exitCode == 2 && inspection.opens == 1 && inspection.waits == 0,
          "Inspection retried an access denial");

    inspection = {};
    inspection.legacyOnly = true;
    result = OpenDiskForInspection(1, identify);
    Check(result.exitCode == 0 && inspection.opens == 1 && inspection.waits == 0,
          "Successful legacy IDENTIFY should reuse the original handle");
    SimulatedClose(result.device);
}

int main() {
    const auto handle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(1));
    try {
        TestInspectionRetry();
        Check(SetMaxAddress28(handle, 1535, true), "Persistent conceal failed");
        Check(current == 1536 && saved == 1536, "Persistent bit did not save boundary");
        PowerCycle();
        Check(current == 1536, "Power cycle lost persistent concealment");
        Check(SetMaxAddress28(handle, native - 1, false), "Temporary native exposure failed");
        Check(saved == 1536 && current == native, "Temporary open changed saved boundary");

        // Cross multiple SAT chunks in the temporarily exposed region while
        // the simulated bridge's power-on SCSI size would remain only 1536 sectors.
        std::vector<UCHAR> payload(300 * 512), read(payload.size());
        for (std::size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<UCHAR>(i * 17);
        Check(AtaTransferSectors28(handle, 1600, payload.data(), 300, true), "SAT write above cached bridge size failed");
        Check(AtaFlushCache(handle), "ATA flush failed");
        Check(AtaTransferSectors28(handle, 1600, read.data(), 300, false) && payload == read, "SAT payload round trip failed");
        Check(chunkCounts == std::vector<std::uint32_t>({128,128,44,128,128,44}), "Chunking advanced incorrectly");
        Check(std::all_of(media.begin(), media.begin()+1600*512, [](UCHAR b){return b==0xa5;}) &&
              std::all_of(media.begin()+1900*512, media.end(), [](UCHAR b){return b==0xa5;}), "SAT transfer changed outside-region canaries");

        const auto previousCalls = calls;
        Check(!AtaTransferSectors28(handle, 0x10000000ULL, read.data(), 1, true), "One-past-LBA28 accepted");
        Check(!AtaTransferSectors28(handle, 0x0fffffffULL, read.data(), 2, true), "LBA28 crossing accepted");
        Check(!AtaTransferSectors28(handle, UINT64_MAX, read.data(), 1, false), "Overflow address accepted");
        Check(!AtaTransferSectors28(handle, 0, read.data(), 0, true), "Zero count accepted");
        Check(calls == previousCalls, "Invalid transfer reached the device");
        shortTransfer = true;
        Check(!AtaTransferSectors28(handle, 1600, read.data(), 1, false), "Short SAT read accepted");
        shortTransfer = false; ataError = true;
        Check(!AtaTransferSectors28(handle, 1600, read.data(), 1, true), "ATA error accepted");
        ataError = false;

        Check(SetMaxAddress28(handle, 1535, false), "Session re-hide failed");
        Check(saved == 1536 && persistentWrites == 0, "Session close changed non-volatile setting");
        Check(SetMaxAddress28(handle, 1535, true), "Same-boundary persistent migration failed");
        Check(SetMaxAddress28(handle, native - 1, false), "Temporary open failed before removal");
        Check(!SetMaxAddress28(handle, native - 1, true), "Second persistent command was not rejected");
        Check(saved == 1536, "Rejected removal cleared saved HPA");
        PowerCycle();
        Check(current == 1536, "Persistent HPA did not return after temporary exposure");
        Check(SetMaxAddress28(handle, native - 1, false), "Temporary native exposure failed");
        Check(SetMaxAddress28(handle, native - 1, true), "Permanent native restoration failed");
        PowerCycle();
        Check(current == native && saved == native, "Permanent removal did not survive power cycle");
        std::cout << "ALL ATA TRANSPORT TESTS PASSED - persistent/session lifecycle, power cycles, SAT data, bounds and failures\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
