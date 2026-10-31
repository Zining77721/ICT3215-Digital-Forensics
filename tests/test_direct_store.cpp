#define NTH_STORE_TESTING
#include "../src/nothingthere_store.cpp"
#include <stdexcept>

void Check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

std::string ReadTestFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), {});
}

void TestBatchImports(const std::string& root) {
    const auto disk = root + "\\batch-disk.bin";
    const auto first = root + "\\first.pdf", second = root + "\\second.png";
    const auto output = root + "\\batch-export.bin";
    auto write = [](const std::string& path, std::size_t size, char value) {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        const std::string data(size, value);
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
    };
    write(disk, 1024 * 1024 + 1024, 'X');
    g_testRegion = TestRegion{disk, 1, 2048}; // 1 MiB bounded store with canaries on each side.
    { Store store; Check(store.Create("region", 1), "create batch store"); }
    const auto before = ReadTestFile(disk);
    // Both files individually fit; their combined data exceeds the store.
    write(first, 1024 * 512, 'A'); write(second, 1024 * 512, 'B');
    { Store store; Check(store.Open("region"), "open batch capacity test");
      Check(!store.PutMany({{first, "/first.pdf"}, {second, "/second.png"}}), "oversized batch accepted");
      Check(!store.Get("/first.pdf", output) && !store.Get("/second.png", output), "oversized batch partially imported");
      Check(store.Verify(), "capacity refusal damaged journal"); }
    Check(ReadTestFile(disk) == before, "capacity refusal wrote bytes before validating the whole batch");
    { Store store; Check(store.Open("region"), "open invalid-source batch test");
      Check(!store.PutMany({{first, "/first.pdf"}, {second + ".missing", "/second.png"}}), "missing later source accepted");
      Check(!store.PutMany({{first, "/same"}, {second, "/same"}}), "duplicate destination accepted");
      Check(!store.PutMany({{first, "/first.pdf"}, {second, "/missing/second.png"}}), "missing parent accepted"); }
    Check(ReadTestFile(disk) == before, "invalid later source or destination partially imported");
    // Two small file descriptors fit inside the superblocks. Data fills the rest.
    write(first, 1023 * 512, 'A'); write(second, 1023 * 512, 'B');
    { Store store; Check(store.Open("region"), "open exact-fit batch test");
      Check(store.PutMany({{first, "/first.pdf"}, {second, "/second.png"}}), "exact-fit batch refused"); }
    { Store store; Check(store.Open("region"), "reopen successful batch");
      Check(store.Verify(), "successful batch verification");
      Check(store.Get("/first.pdf", output) && ReadTestFile(output) == ReadTestFile(first), "first binary batch file changed");
      Check(store.Get("/second.png", output) && ReadTestFile(output) == ReadTestFile(second), "second binary batch file changed"); }
    const auto full = ReadTestFile(disk);
    { Store store; Check(store.Open("region"), "open full same-size replacement");
      Check(!store.PutMany({{first, "/first.pdf"}, {second, "/second.png"}}), "unsafe full-store data overwrite accepted"); }
    Check(ReadTestFile(disk) == full, "rejected safe-write staging changed existing files");
    write(first, 0, 'A'); write(second, 0, 'B');
    { Store store; Check(store.Open("region"), "open full replacement batch test");
      Check(store.PutMany({{first, "/first.pdf"}, {second, "/second.png"}}), "empty replacements could not release full-store data"); }
    { Store store; Check(store.Open("region"), "reopen released batch");
      Check(store.Get("/first.pdf", output) && ReadTestFile(output).empty(), "empty replacement missing");
      Check(store.Verify(), "released batch corrupt"); }
    Check(full.substr(0, 512) == before.substr(0, 512) &&
        full.substr(full.size() - 512) == before.substr(before.size() - 512), "batch import crossed HPA bounds");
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
        // Moving files/folders is a journal rename, with no export/re-import.
        { Store s; Check(s.Open("region"), "open move test");
          Check(s.Mkdir("/destination"), "create move destination");
          Check(s.Rename("/docs/renamed.txt", "/destination/renamed.txt"), "move file into folder"); }
        { Store s; Check(s.Open("region"), "reopen after file move");
          Check(!s.Get("/docs/renamed.txt", output), "old file path survived move");
          Check(s.Get("/destination/renamed.txt", output), "moved file missing");
          Check(s.Rename("/destination/renamed.txt", "/renamed.txt"), "move file to root");
          Check(s.Rename("/renamed.txt", "/docs/renamed.txt"), "move file back into folder");
          Check(s.Rename("/docs", "/destination/docs"), "move populated folder"); }
        { Store s; Check(s.Open("region"), "reopen after folder move");
          Check(s.Get("/destination/docs/renamed.txt", output), "folder move lost child");
          Check(!s.Rename("/destination/docs/renamed.txt", "/destination/docs/renamed.txt"), "move collision accepted");
          Check(s.Rename("/destination/docs", "/docs"), "move populated folder back to root");
          Check(s.Delete("/destination"), "remove empty move destination"); Check(s.Verify(), "verify move journal"); }
        { std::ifstream a(source,std::ios::binary),b(output,std::ios::binary);
          Check(std::string(std::istreambuf_iterator<char>(a),{}) == std::string(std::istreambuf_iterator<char>(b),{}), "moves changed file contents"); }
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
        TestBatchImports(root);
        std::cout << "ALL DIRECT REGION TESTS PASSED - persistence, CRUD, recovery, batch capacity/preflight, exact fit, bounds and outside-region canaries\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 2; }
}
