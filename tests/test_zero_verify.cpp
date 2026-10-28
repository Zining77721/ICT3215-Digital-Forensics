// Exercise the actual zero/verify backend with an in-memory, bounded disk.
// No device is opened, queried or written by this test.
#include "../src/physical_store.h"
#include "../src/usb_cycle.h"
#include <stdexcept>
#include <cstring>
HANDLE TestZeroOpen(const PhysicalStoreTarget&,std::uint64_t&,std::uint64_t&);
bool TestZeroTransfer(HANDLE,std::uint64_t,UCHAR*,std::uint32_t,bool);
bool TestZeroFlush(HANDLE);
BOOL WINAPI TestZeroClose(HANDLE);
#define OpenVaultRegion TestZeroOpen
#define AtaTransferSectors28 TestZeroTransfer
#define AtaFlushCache TestZeroFlush
#define CloseHandle TestZeroClose
#define main UnusedHardwareMain
#include "../src/ata_reader_test.cpp"
#undef main
#undef CloseHandle
#undef AtaFlushCache
#undef AtaTransferSectors28
#undef OpenVaultRegion

namespace {
constexpr std::uint64_t base=16, count=2048;
std::vector<UCHAR> media((base+count+16)*512,0xa5);
unsigned writes=0,flushes=0,closes=0;
bool failRead=false,failOpen=false;
void Check(bool okay,const char* message) { if (!okay) throw std::runtime_error(message); }
}
HANDLE TestZeroOpen(const PhysicalStoreTarget&,std::uint64_t& start,std::uint64_t& length) {
    start=base; length=count;
    return failOpen ? INVALID_HANDLE_VALUE : reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(1));
}
bool TestZeroTransfer(HANDLE,std::uint64_t lba,UCHAR* data,std::uint32_t length,bool write) {
    Check(lba>=base && lba+length<=base+count,"Zero/verify escaped its bounded range");
    if (!write && failRead) return false;
    if (write) { ++writes; std::copy_n(data,length*512,media.data()+lba*512); }
    else std::copy_n(media.data()+lba*512,length*512,data);
    return true;
}
bool TestZeroFlush(HANDLE) { ++flushes; return true; }
BOOL WINAPI TestZeroClose(HANDLE) { ++closes; return TRUE; }
int main() {
    try {
        std::fill(media.begin()+base*512,media.begin()+(base+count)*512,UCHAR{0});
        auto before=media;
        Check(ZeroHpaRange(1,1,"FIXTURE",true)==0,"Verification-only rejected zero range");
        Check(media==before && writes==0 && flushes==0,"Verification-only changed media or issued a write/flush");
        media[base*512+37]=0x8f; before=media;
        Check(ZeroHpaRange(1,1,"FIXTURE",true)==95,"Verification-only accepted changed data");
        Check(media==before && writes==0,"Verification-only erased the changed data");
        failRead=true;
        Check(ZeroHpaRange(1,1,"FIXTURE",true)==95,"Verification-only accepted failed read");
        failRead=false; failOpen=true;
        Check(ZeroHpaRange(1,1,"FIXTURE",true)==90,"Verification-only bypassed target guard refusal");
        failOpen=false;
        std::fill(media.begin()+base*512,media.begin()+(base+count)*512,UCHAR{0x37});
        std::istringstream confirmation("DESTROY HPA PHYSICALDRIVE1\n");
        auto* previous=std::cin.rdbuf(confirmation.rdbuf());
        const int result=ZeroHpaRange(1,1,"FIXTURE",false);
        std::cin.rdbuf(previous);
        Check(result==0 && writes>0 && flushes==1,"Explicit destruction no longer erased/flushed the range");
        Check(std::all_of(media.begin()+base*512,media.begin()+(base+count)*512,[](UCHAR b){return b==0;}),"Destruction did not zero all selected bytes");
        Check(std::all_of(media.begin(),media.begin()+base*512,[](UCHAR b){return b==0xa5;}) &&
              std::all_of(media.begin()+(base+count)*512,media.end(),[](UCHAR b){return b==0xa5;}),"Outside-region canaries changed");
        Check(closes==4,"Backend leaked a successfully opened target");
        std::cout << "ALL ZERO VERIFICATION TESTS PASSED - no-write verification, changed data, failures, explicit destruction and bounds\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
