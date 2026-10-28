// Every device-control request is intercepted. This executable never opens a disk.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#include <ntddscsi.h>
BOOL WINAPI SimulatedIoctl(HANDLE, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
#define DeviceIoControl SimulatedIoctl
#include "../src/ata_transport.h"
#undef DeviceIoControl
#include <stdexcept>

namespace {
constexpr std::uint32_t native = 2048;
std::uint32_t current = native, saved = native, persistentWrites = 0, calls = 0;
bool shortTransfer = false, ataError = false;
std::vector<UCHAR> media(native * 512, 0xa5);
std::vector<std::uint32_t> chunkCounts;
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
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

BOOL WINAPI SimulatedIoctl(HANDLE, DWORD code, LPVOID input, DWORD, LPVOID, DWORD,
                           LPDWORD returned, LPOVERLAPPED) {
    ++calls;
    if (code != IOCTL_SCSI_PASS_THROUGH_DIRECT) return FALSE;
    auto& packet = *static_cast<SptdWithSense*>(input);
    auto& req = packet.request;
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

int main() {
    const auto handle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(1));
    try {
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
