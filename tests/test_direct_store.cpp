#define NTH_STORE_TESTING
#include "../src/nothingthere_store.cpp"
#include <stdexcept>

void Check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

int main(int argc, char** argv) {
    // Runner supplies a fresh, disposable directory. This test never opens a physical disk.
    if (argc != 2) return 1;
    const std::string root = argv[1];
    const auto diskPath = root + "\\bounded-disk.bin";
    const auto source = root + "\\source.txt", output = root + "\\export.txt";
    try {
        std::vector<std::uint8_t> baseline(8 * 1024 * 1024, 0xa5);
        { std::ofstream f(diskPath, std::ios::binary); f.write(reinterpret_cast<char*>(baseline.data()), baseline.size()); }
        { std::ofstream f(source, std::ios::binary); f << "Direct filesystem round trip\r\n"; }
        g_testRegion = TestRegion{diskPath, 4096, 8192}; // 2 MiB prefix, 4 MiB vault, 2 MiB suffix.
        { Store s; Check(s.Create("region", 4), "create"); }
        { Store s; Check(s.Open("region"), "reopen"); Check(s.Mkdir("/docs"), "mkdir"); Check(s.Put(source,"/docs/file.txt"),"put"); }
        { Store s; Check(s.Open("region"),"persistence"); Check(s.Verify(),"verify"); Check(s.Get("/docs/file.txt",output),"export");
          Check(s.Rename("/docs/file.txt","/docs/renamed.txt"),"rename"); }
        { std::ifstream a(source,std::ios::binary),b(output,std::ios::binary);
          Check(std::string(std::istreambuf_iterator<char>(a),{}) == std::string(std::istreambuf_iterator<char>(b),{}),"roundtrip bytes"); }
        { SectorImage region; Check(region.Open("region",false),"open bounded region");
          std::array<std::uint8_t,512> data{};
          Check(!region.Write(8192,data.data()),"one-past-end write must fail");
          Check(!region.Read(UINT64_MAX,data.data()),"overflow read must fail");
          Check(!region.Write(8191,data.data(),2),"straddling write must fail"); }
        // A damaged primary superblock must fall back to the valid backup.
        { std::fstream f(diskPath,std::ios::in|std::ios::out|std::ios::binary); f.seekp(2 * 1024 * 1024); f.put('X'); }
        { Store s; Check(s.Open("region"),"backup superblock recovery"); Check(s.Verify(),"backup verification");
          Check(s.Delete("/docs/renamed.txt"),"delete"); Check(s.Delete("/docs"),"delete directory"); }
        // Allocator must stop at the region edge even when the containing file has spare bytes.
        { std::ofstream f(source,std::ios::binary); std::vector<char> big(4*1024*1024,'x'); f.write(big.data(),big.size()); }
        { Store s; Check(s.Open("region"),"reopen full test"); Check(!s.Put(source,"/too-large.txt"),"full region refusal"); Check(s.Verify(),"failed import preserves journal"); }
        std::ifstream disk(diskPath,std::ios::binary);
        std::vector<std::uint8_t> actual(baseline.size()); disk.read(reinterpret_cast<char*>(actual.data()),actual.size());
        Check(std::equal(actual.begin(),actual.begin()+2*1024*1024,baseline.begin()),"prefix changed");
        Check(std::equal(actual.begin()+6*1024*1024,actual.end(),baseline.begin()+6*1024*1024),"suffix changed");
        std::cout << "ALL DIRECT REGION TESTS PASSED - persistence, CRUD, recovery, bounds and outside-region canaries\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 2; }
}
