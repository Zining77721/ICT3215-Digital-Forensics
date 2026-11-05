// Test the actual physical-store opening guard with all device-facing calls
// replaced. This executable never opens or changes a physical disk.
#include "../src/ata_transport.h"
#include <sstream>
#include <stdexcept>

namespace {
std::uint64_t fixtureCurrent = 8192;
std::optional<std::uint64_t> fixtureNative = 8192;
bool fixtureOffline = true, fixtureFeature = true, fixtureSerial = true;
std::uint64_t partitionEnd = 1024 * 1024;
unsigned closes = 0, layoutQueries = 0, nativeQueries = 0;
HANDLE WINAPI FixtureCreate(LPCWSTR,DWORD,DWORD,LPSECURITY_ATTRIBUTES,DWORD,DWORD,HANDLE) {
    return reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(1));
}
BOOL WINAPI FixtureClose(HANDLE) { ++closes; return TRUE; }
std::optional<STORAGE_BUS_TYPE> FixtureBus(HANDLE) { return BusTypeUsb; }
bool FixtureSystem(unsigned) { return false; }
std::optional<bool> FixtureOffline(HANDLE) { return fixtureOffline; }
bool FixtureIdentify(HANDLE,std::array<UCHAR,kIdentifySize>& data) {
    data.fill(0);
    data[120] = static_cast<UCHAR>(fixtureCurrent);
    data[121] = static_cast<UCHAR>(fixtureCurrent >> 8);
    data[122] = static_cast<UCHAR>(fixtureCurrent >> 16);
    data[123] = static_cast<UCHAR>(fixtureCurrent >> 24);
    data[165] = fixtureFeature ? 4 : 0;
    std::string serial(20, ' ');
    serial.replace(0, 7, fixtureSerial ? "FIXTURE" : "CHANGED");
    for (std::size_t index = 0; index < serial.size(); ++index)
        data[20 + (index ^ 1)] = static_cast<UCHAR>(serial[index]);
    return true;
}
std::optional<std::uint64_t> FixtureNative(HANDLE,std::uint64_t) { ++nativeQueries; return fixtureNative; }
DiskLayoutSummary FixtureLayout(HANDLE) {
    ++layoutQueries;
    DiskLayoutSummary layout{};
    layout.querySucceeded = true;
    layout.style = PARTITION_STYLE_MBR;
    layout.logicalSectorBytes = 512;
    layout.lastPartitionEndBytes = partitionEnd;
    return layout;
}
void Check(bool condition,const char* message) { if (!condition) throw std::runtime_error(message); }
}
#define CreateFileW FixtureCreate
#define CloseHandle FixtureClose
#define QueryBusType FixtureBus
#define IsWindowsSystemDisk FixtureSystem
#define QueryDiskOffline FixtureOffline
#define RunIdentify FixtureIdentify
#define QueryCredibleNativeSectors FixtureNative
#define QueryDiskLayout FixtureLayout
#include "../src/physical_store.h"
#undef CreateFileW
#undef CloseHandle
#undef QueryBusType
#undef IsWindowsSystemDisk
#undef QueryDiskOffline
#undef RunIdentify
#undef QueryCredibleNativeSectors
#undef QueryDiskLayout

int main() {
    std::ostringstream diagnostics;
    auto* previous = std::cerr.rdbuf(diagnostics.rdbuf());
    try {
        std::uint64_t base = 0, sectors = 0;
        HANDLE opened = OpenVaultRegion({1,1,"FIXTURE"},base,sectors);
        Check(opened != INVALID_HANDLE_VALUE && base == 6144 && sectors == 2048,"verified native region did not open");
        FixtureClose(opened);
        fixtureCurrent = 6144; // Power loss restores the saved smaller boundary.
        layoutQueries = 0;
        Check(OpenVaultRegion({1,1,"FIXTURE"},base,sectors) == INVALID_HANDLE_VALUE,"concealed source was accepted");
        Check(layoutQueries == 0,"concealed source reached region access");
        Check(diagnostics.str().find("NTH_DIRECT_SESSION_INVALID") != std::string::npos &&
              diagnostics.str().find("NTH_SESSION_NEEDS_OPEN") != std::string::npos &&
              diagnostics.str().find("ATA current sectors: 6144") != std::string::npos &&
              diagnostics.str().find("Use Open HPA files again") != std::string::npos,"concealment refusal lacked recovery diagnostics");
        fixtureCurrent = 8192;
        fixtureNative.reset(); diagnostics.str("");
        Check(OpenVaultRegion({1,1,"FIXTURE"},base,sectors) == INVALID_HANDLE_VALUE,"unknown native maximum was accepted");
        Check(diagnostics.str().find("native ATA capacity could not be verified") != std::string::npos,"native-query failure was misdiagnosed");
        fixtureNative = 8192; fixtureFeature = false; diagnostics.str("");
        Check(OpenVaultRegion({1,1,"FIXTURE"},base,sectors) == INVALID_HANDLE_VALUE,"unsupported feature was accepted");
        Check(diagnostics.str().find("feature requirements") != std::string::npos,"feature refusal was misdiagnosed");
        fixtureFeature = true; fixtureSerial = false; nativeQueries = 0; diagnostics.str("");
        Check(OpenVaultRegion({1,1,"FIXTURE"},base,sectors) == INVALID_HANDLE_VALUE && nativeQueries == 0,"changed serial reached capacity/region access");
        Check(diagnostics.str().find("NTH_DIRECT_SESSION_INVALID") != std::string::npos,"identity failure did not invalidate source session");
        Check(diagnostics.str().find("NTH_SESSION_NEEDS_OPEN") == std::string::npos,"serial mismatch authorized recovery");
        fixtureSerial = true; fixtureOffline = false;
        Check(OpenVaultRegion({1,1,"FIXTURE"},base,sectors) == INVALID_HANDLE_VALUE,"online source accepted");
        Check(diagnostics.str().find("NTH_SESSION_NEEDS_OPEN") != std::string::npos,"online disk lacked recovery marker");
        fixtureOffline = true; partitionEnd = 7000 * 512;
        Check(OpenVaultRegion({1,1,"FIXTURE"},base,sectors) == INVALID_HANDLE_VALUE,"overlapping partition accepted");
        Check(closes == 7,"source guard leaked an opened handle");
        std::cerr.rdbuf(previous);
        std::cout << "ALL PHYSICAL SESSION GUARD TESTS PASSED - native exposure, power-cycle concealment, identity, layout and refusal diagnostics\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr.rdbuf(previous);
        std::cerr << error.what() << "\n";
        return 1;
    }
}
