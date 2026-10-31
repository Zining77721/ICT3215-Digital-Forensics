#define NTH_STORE_TESTING
#include "../src/nothingthere_store.cpp"
#include <functional>
#include <stdexcept>

void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

std::string ReadFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    Require(static_cast<bool>(input), "read fixture");
    return {std::istreambuf_iterator<char>(input), {}};
}

void WriteFile(const std::string& path, const std::string& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    Require(static_cast<bool>(output.write(bytes.data(), bytes.size())), "write fixture");
}

std::string Export(Store& store, const std::string& path, const std::string& output) {
    Require(store.Get(path, output), "export expected file");
    return ReadFile(output);
}

std::string Listing(Store& store) {
    std::ostringstream output;
    auto previous = std::cout.rdbuf(output.rdbuf());
    store.List();
    std::cout.rdbuf(previous);
    return output.str();
}

void CheckCanaries(const std::string& disk) {
    const auto bytes = ReadFile(disk);
    Require(bytes.substr(0, 512) == std::string(512, 'K') &&
        bytes.substr(bytes.size() - 512) == std::string(512, 'K'), "allocator crossed region boundary");
}

std::string FreshDisk(const std::string& root) {
    const auto disk = root + "\\allocation-disk.bin";
    WriteFile(disk, std::string(1024 * 1024 + 1024, 'K'));
    g_testRegion = TestRegion{disk, 1, 2048};
    { Store store; Require(store.Create("region", 1), "create reusable store"); }
    return disk;
}

void TestReuse(const std::string& root) {
    const auto disk = FreshDisk(root), source = root + "\\allocation-source.bin", output = root + "\\allocation-out.bin";
    const std::string a(900 * 512, 'A'), b(900 * 512, 'B'), c(200 * 512, 'C'), fragmented(940 * 512, 'F');
    { Store store; Require(store.Open("region"), "open reuse fixture");
      WriteFile(source, a); Require(store.Put(source, "/a"), "put a");
      WriteFile(source, b); Require(store.Put(source, "/b"), "put b");
      WriteFile(source, c); Require(store.Put(source, "/c"), "put c");
      Require(store.Delete("/a"), "delete large file"); }
    { Store store; Require(store.Open("region"), "reopen freed ranges");
      WriteFile(source, fragmented); Require(store.Put(source, "/fragmented"), "file did not span separate free ranges");
      Require(Export(store, "/b", output) == b && Export(store, "/c", output) == c &&
        Export(store, "/fragmented", output) == fragmented, "fragmented allocation changed data");
      Require(store.Delete("/fragmented"), "delete fragmented file");
      Require(store.Delete("/b") && store.Delete("/c"), "free remaining files"); }
    std::string emptyListing;
    { Store store; Require(store.Open("region"), "open empty reusable store"); emptyListing = Listing(store); }
    // Repeated replacement and deletion must not consume journal space.
    for (int cycle = 0; cycle < 15; ++cycle) {
        { Store store; Require(store.Open("region"), "reopen repeated replacement");
          WriteFile(source, std::string(100 * 512, static_cast<char>('a' + cycle)));
          Require(store.Put(source, "/repeat"), "put repeat");
          WriteFile(source, std::string(200 * 512, static_cast<char>('A' + cycle)));
          Require(store.Put(source, "/repeat"), "replace repeat");
          Require(Export(store, "/repeat", output) == ReadFile(source), "replacement changed bytes");
          Require(store.Delete("/repeat"), "delete repeat"); }
        { Store store; Require(store.Open("region"), "reopen repeat deletion");
          Require(Listing(store) == emptyListing, "repeated replacement/deletion leaked storage"); }
    }
    { Store store; Require(store.Open("region"), "open full deletion");
      WriteFile(source, std::string(2046 * 512, 'X')); Require(store.Put(source, "/full"), "fill data space"); }
    { Store store; Require(store.Open("region"), "open full store");
      Require(store.Delete("/full"), "full store cannot delete a file");
      Require(store.Put(source, "/refilled"), "released full store could not refill");
      Require(store.Verify(), "verify refilled store"); }
    CheckCanaries(disk);
}

void TestMetadataReserve(const std::string& root) {
    const auto disk = FreshDisk(root), source = root + "\\allocation-source.bin", output = root + "\\allocation-out.bin";
    { Store store; Require(store.Open("region"), "open metadata growth");
      for (int n = 0; n < 30; ++n) Require(store.Mkdir("/directory-" + std::to_string(n)), "grow metadata"); }
    std::string emptyListing;
    const auto beforeRefusal = ReadFile(disk);
    { Store store; Require(store.Open("region"), "open metadata capacity"); emptyListing = Listing(store);
      // The snapshot is external; all payload sectors cannot be consumed because
      // a second metadata snapshot must remain possible for deletion.
      WriteFile(source, std::string(2045 * 512, 'X'));
      Require(!store.Put(source, "/too-big"), "metadata reserve was not enforced"); }
    Require(ReadFile(disk) == beforeRefusal, "metadata capacity refusal wrote data");
    for (int cycle = 0; cycle < 12; ++cycle) {
        { Store store; Require(store.Open("region"), "open metadata reuse cycle");
          WriteFile(source, std::string(2034 * 512, 'D'));
          Require(store.Put(source, "/large"), "reserved metadata prevented valid import");
          Require(Export(store, "/large", output) == ReadFile(source), "large payload mismatch");
          Require(store.Delete("/large"), "metadata reserve did not allow deletion"); }
        { Store store; Require(store.Open("region"), "reopen metadata deletion");
          Require(Listing(store) == emptyListing, "metadata snapshots leaked sectors"); }
    }
    CheckCanaries(disk);
}

// Build an actual v1 journal independently of the v2 writer.
std::string LegacyDisk(const std::string& root, bool full = false) {
    const auto disk = root + "\\allocation-disk.bin";
    std::string bytes(1024 * 1024 + 1024, 'K');
    std::fill(bytes.begin() + 512, bytes.end() - 512, '\0');
    Superblock super{};
    std::memcpy(super.magic, "NTHFS1\0", 8); super.version = 1; super.sectorSize = 512;
    super.totalSectors = 2048; super.nextFreeSector = 2; super.nextSequence = 1;
    auto record = [&](RecordType type, const std::string& path, const std::string& data) {
        RecordHeader header{};
        std::memcpy(header.magic, "NTHREC1", 8); header.version = 1;
        header.type = static_cast<std::uint32_t>(type); header.sequence = super.nextSequence++;
        header.timestamp = 123456789; header.dataSize = data.size();
        header.pathSize = static_cast<std::uint32_t>(path.size());
        header.dataCrc32 = Crc32(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
        std::array<std::uint8_t, 512> sector{};
        std::memcpy(sector.data(), &header, sizeof(header));
        std::memcpy(sector.data() + sizeof(header), path.data(), path.size());
        header.headerCrc32 = Crc32(sector.data(), sector.size());
        std::memcpy(sector.data(), &header, sizeof(header));
        const auto offset = static_cast<std::size_t>((1 + super.nextFreeSector) * 512);
        Require(offset + 512 + data.size() <= bytes.size() - 512, "legacy fixture bounds");
        std::memcpy(bytes.data() + offset, sector.data(), sector.size());
        std::memcpy(bytes.data() + offset + 512, data.data(), data.size());
        super.nextFreeSector += 1 + DataSectors(data.size());
    };
    if (full) record(RecordType::Put, "/full", std::string(2045 * 512, 'L'));
    else {
        record(RecordType::Mkdir, "/docs", "");
        record(RecordType::Put, "/docs/keep", "legacy payload");
        record(RecordType::Put, "/gone", "deleted payload");
        record(RecordType::Delete, "/gone", "");
        record(RecordType::Put, "/replace", "old payload");
        record(RecordType::Put, "/replace", "current payload");
        record(RecordType::Rename, "/docs/keep", "/docs/renamed");
    }
    std::array<std::uint8_t, 512> sector{};
    std::memcpy(sector.data(), &super, sizeof(super));
    super.crc32 = Crc32(sector.data(), sector.size());
    std::memcpy(bytes.data() + 512, &super, sizeof(super));
    std::memcpy(bytes.data() + 1024, &super, sizeof(super));
    WriteFile(disk, bytes); g_testRegion = TestRegion{disk, 1, 2048};
    return disk;
}

void TestLegacy(const std::string& root) {
    auto disk = LegacyDisk(root);
    const auto source = root + "\\allocation-source.bin", output = root + "\\allocation-out.bin";
    const auto original = ReadFile(disk);
    { Store store; Require(store.Open("region"), "read v1 journal");
      Require(Export(store, "/docs/renamed", output) == "legacy payload" &&
        Export(store, "/replace", output) == "current payload" && !store.Get("/gone", output), "legacy replay lost live state");
      Require(store.Verify(), "legacy CRC verification"); }
    Require(ReadFile(disk) == original, "read-only legacy open upgraded or modified the store");
    { Store store; Require(store.Open("region"), "open legacy migration");
      Require(store.Delete("/replace"), "upgrade legacy on edit"); }
    { Store store; Require(store.Open("region"), "reopen upgraded legacy");
      Require(Export(store, "/docs/renamed", output) == "legacy payload", "upgrade damaged retained payload");
      WriteFile(source, std::string(2000 * 512, 'N')); Require(store.Put(source, "/new"), "legacy journal space was not reclaimed");
      Require(store.Verify(), "verify upgraded/reused store"); }
    CheckCanaries(disk);
    disk = LegacyDisk(root, true);
    { Store store; Require(store.Open("region"), "read full legacy store");
      Require(store.Delete("/full"), "inline migration could not delete from full legacy store");
      WriteFile(source, std::string(2046 * 512, 'R')); Require(store.Put(source, "/new"), "full legacy space was not reclaimed");
      Require(Export(store, "/new", output) == ReadFile(source), "full legacy reuse changed data"); }
    CheckCanaries(disk);
}

using Mutation = std::function<bool(Store&)>;
using StateCheck = std::function<void(Store&)>;

void FaultSweep(const std::string& disk, const std::string& baseline, const Mutation& mutate, const StateCheck& check) {
    WriteFile(disk, baseline);
    g_testIoCalls = 0;
    { Store store; Require(store.Open("region"), "open fault reference"); Require(mutate(store), "reference transaction"); }
    const auto calls = g_testIoCalls;
    Require(calls > 4, "fault fixture did not exercise commit I/O");
    for (const bool tear : {false, true}) {
        for (std::uint64_t stop = 0; stop < calls; ++stop) {
            WriteFile(disk, baseline);
            { Store store; Require(store.Open("region"), "open fault fixture");
              g_testIoFault = TestIoFault{static_cast<std::int64_t>(stop), tear};
              Require(!mutate(store) && g_testIoFault->fired, "injected interruption was ignored");
              g_testIoFault.reset();
              Require(!store.Mkdir("/must-reopen"), "failed writer was allowed to continue"); }
            { Store store; Require(store.Open("region"), "interrupted transaction lost both roots");
              Require(store.Verify(), "interruption corrupted live data"); check(store);
              Require(store.Mkdir("/recovered"), "could not resume after interrupted commit");
              Require(store.Verify(), "root repair/reuse corrupted data"); check(store); }
            CheckCanaries(disk);
        }
    }
}

void TestInterruptions(const std::string& root) {
    auto disk = FreshDisk(root);
    const auto first = root + "\\allocation-first.bin", second = root + "\\allocation-second.bin";
    const auto output = root + "\\allocation-out.bin";
    { Store store; Require(store.Open("region"), "open interruption setup");
      for (int n = 0; n < 18; ++n) Require(store.Mkdir("/directory-" + std::to_string(n)), "prepare external metadata");
      WriteFile(first, "old A"); WriteFile(second, "old B");
      Require(store.PutMany({{first, "/first"}, {second, "/second"}}), "prepare batch history"); }
    const auto baseline = ReadFile(disk);
    const std::string newA(1300, 'A'), newB(900, 'B');
    WriteFile(first, newA); WriteFile(second, newB);
    FaultSweep(disk, baseline, [&](Store& s) { return s.PutMany({{first, "/first"}, {second, "/second"}}); }, [&](Store& s) {
        const auto a = Export(s, "/first", output), b = Export(s, "/second", output);
        Require((a == "old A" && b == "old B") || (a == newA && b == newB), "interrupted batch committed a mixture");
    });
    FaultSweep(disk, baseline, [](Store& s) { return s.Delete("/first"); }, [&](Store& s) {
        if (s.Get("/first", output)) Require(ReadFile(output) == "old A", "delete damaged old data");
        Require(Export(s, "/second", output) == "old B", "delete damaged unrelated file");
    });
    FaultSweep(disk, baseline, [](Store& s) { return s.Rename("/first", "/renamed"); }, [&](Store& s) {
        const bool oldExists = s.Get("/first", output);
        if (oldExists) Require(ReadFile(output) == "old A", "rename changed old bytes");
        const bool newExists = s.Get("/renamed", output);
        if (newExists) Require(ReadFile(output) == "old A", "rename changed new bytes");
        Require(oldExists != newExists, "rename lost or duplicated a file");
    });
    // Repair a sole surviving root: fail the repair itself, in both slot arrangements.
    for (const int badSlot : {0, 1}) {
        auto damaged = baseline; damaged[(1 + badSlot) * 512] = 'X';
        for (const bool tear : {false, true}) {
            WriteFile(disk, damaged);
            { Store store; Require(store.Open("region"), "open sole surviving root");
              g_testIoFault = TestIoFault{0, tear};
              Require(!store.Delete("/first"), "root repair fault ignored"); g_testIoFault.reset(); }
            { Store store; Require(store.Open("region") && store.Verify(), "root repair overwrote sole valid root");
              Require(Export(store, "/first", output) == "old A", "failed repair committed delete"); }
        }
    }
    // Leave a newer backup and an older primary. If the newer metadata is
    // corrupted, its old snapshot must still be readable and repairable.
    WriteFile(disk, baseline);
    g_testIoCalls = 0;
    { Store store; Require(store.Open("region"), "open fallback reference");
      Require(store.Put(first, "/first"), "fallback reference replacement"); }
    const auto replacementCalls = g_testIoCalls;
    WriteFile(disk, baseline);
    { Store store; Require(store.Open("region"), "open split-root replacement");
      g_testIoFault = TestIoFault{static_cast<std::int64_t>(replacementCalls - 2), false};
      Require(!store.Put(first, "/first") && g_testIoFault->fired, "did not interrupt primary publication");
      g_testIoFault.reset(); }
    const auto splitRoots = ReadFile(disk);
    // Now interrupt repair of the stale primary itself: the newer backup is
    // the only root referencing the just-committed payload.
    { Store store; Require(store.Open("region"), "open newer backup");
      Require(Export(store, "/first", output) == newA, "newer backup was not selected");
      g_testIoFault = TestIoFault{0, true};
      Require(!store.Delete("/first"), "stale primary repair fault ignored"); g_testIoFault.reset(); }
    { Store store; Require(store.Open("region"), "repair lost newer backup");
      Require(Export(store, "/first", output) == newA && store.Verify(), "newer backup data lost during repair"); }
    auto damagedMetadata = splitRoots;
    Superblock backup{}; SnapshotRoot snapshotRoot{};
    std::memcpy(&backup, damagedMetadata.data() + 1024, sizeof(backup));
    std::memcpy(&snapshotRoot, backup.reserved, sizeof(snapshotRoot));
    Require(snapshotRoot.firstSector >= 2, "fallback fixture did not use external metadata");
    damagedMetadata[static_cast<std::size_t>((1 + snapshotRoot.firstSector) * 512 + 8)] ^= 0x55;
    WriteFile(disk, damagedMetadata);
    { Store store; Require(store.Open("region"), "corrupt new metadata did not fall back to old snapshot");
      Require(Export(store, "/first", output) == "old A", "metadata fallback chose bad snapshot");
      Require(store.Mkdir("/fallback-repair") && store.Verify(), "could not repair after metadata fallback"); }
    // Corrupt a metadata chain link without changing the payload CRC. A cycle
    // must be rejected; it must not hang or permit allocations through it.
    auto cycle = baseline;
    Superblock active{};
    std::memcpy(&active, cycle.data() + 512, sizeof(active));
    std::memcpy(&snapshotRoot, active.reserved, sizeof(snapshotRoot));
    std::memcpy(cycle.data() + (1 + snapshotRoot.firstSector) * 512,
                &snapshotRoot.firstSector, sizeof(snapshotRoot.firstSector));
    WriteFile(disk, cycle);
    { Store store; Require(!store.Open("region"), "cyclic metadata chain accepted"); }
    Require(ReadFile(disk) == cycle, "invalid metadata chain caused writes");
    CheckCanaries(disk);
    disk = LegacyDisk(root);
    const auto legacy = ReadFile(disk);
    FaultSweep(disk, legacy, [](Store& s) { return s.Delete("/replace"); }, [&](Store& s) {
        Require(Export(s, "/docs/renamed", output) == "legacy payload", "interrupted migration damaged legacy data");
        if (s.Get("/replace", output)) Require(ReadFile(output) == "current payload", "migration exposed obsolete version");
    });
}

void TestInvalidAllocation(const std::string& root) {
    const auto disk = FreshDisk(root);
    const auto baseline = ReadFile(disk);
    for (const Extent invalid : {Extent{0, 1}, Extent{2048, 1}, Extent{2047, 2}, Extent{2, 0}, Extent{2, UINT64_MAX}}) {
        auto bytes = baseline;
        std::vector<std::uint8_t> snapshot;
        Pack(snapshot, std::uint64_t{1}); Pack(snapshot, std::uint32_t{0}); Pack(snapshot, std::uint32_t{2});
        Pack(snapshot, std::uint64_t{512}); Pack(snapshot, std::int64_t{0});
        Pack(snapshot, std::uint32_t{0}); Pack(snapshot, std::uint32_t{1});
        snapshot.push_back('/'); snapshot.push_back('x'); Pack(snapshot, invalid.start); Pack(snapshot, invalid.count);
        Superblock super{}; std::memcpy(&super, bytes.data() + 512, sizeof(super));
        SnapshotRoot snapshotRoot{}; std::memcpy(snapshotRoot.magic, "NTHMAP2", 8);
        snapshotRoot.bytes = snapshot.size(); snapshotRoot.crc32 = Crc32(snapshot.data(), snapshot.size());
        std::memset(super.reserved, 0, sizeof(super.reserved));
        std::memcpy(super.reserved, &snapshotRoot, sizeof(snapshotRoot));
        std::memcpy(super.reserved + sizeof(snapshotRoot), snapshot.data(), snapshot.size());
        super.crc32 = 0; super.crc32 = Crc32(reinterpret_cast<const std::uint8_t*>(&super), sizeof(super));
        std::memcpy(bytes.data() + 512, &super, sizeof(super)); std::memcpy(bytes.data() + 1024, &super, sizeof(super));
        WriteFile(disk, bytes);
        { Store store; Require(!store.Open("region"), "invalid extent accepted despite valid metadata CRCs"); }
        Require(ReadFile(disk) == bytes, "invalid allocation caused writes");
        CheckCanaries(disk);
    }
    // Two well-formed file descriptors must not be allowed to own the same sector.
    auto overlap = baseline;
    std::vector<std::uint8_t> snapshot;
    Pack(snapshot, std::uint64_t{2});
    for (const char name : {'a', 'b'}) {
        Pack(snapshot, std::uint32_t{0}); Pack(snapshot, std::uint32_t{2});
        Pack(snapshot, std::uint64_t{512}); Pack(snapshot, std::int64_t{0});
        Pack(snapshot, std::uint32_t{0}); Pack(snapshot, std::uint32_t{1});
        snapshot.push_back('/'); snapshot.push_back(name);
        Pack(snapshot, std::uint64_t{2}); Pack(snapshot, std::uint64_t{1});
    }
    Superblock super{}; std::memcpy(&super, overlap.data() + 512, sizeof(super));
    SnapshotRoot snapshotRoot{}; std::memcpy(snapshotRoot.magic, "NTHMAP2", 8);
    snapshotRoot.bytes = snapshot.size(); snapshotRoot.crc32 = Crc32(snapshot.data(), snapshot.size());
    std::memset(super.reserved, 0, sizeof(super.reserved));
    std::memcpy(super.reserved, &snapshotRoot, sizeof(snapshotRoot));
    std::memcpy(super.reserved + sizeof(snapshotRoot), snapshot.data(), snapshot.size());
    super.crc32 = 0; super.crc32 = Crc32(reinterpret_cast<const std::uint8_t*>(&super), sizeof(super));
    std::memcpy(overlap.data() + 512, &super, sizeof(super)); std::memcpy(overlap.data() + 1024, &super, sizeof(super));
    WriteFile(disk, overlap);
    { Store store; Require(!store.Open("region"), "overlapping file allocations accepted"); }
    Require(ReadFile(disk) == overlap, "overlapping allocations caused writes");
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    try {
        // Keep deliberately injected error output out of the normal test report.
        struct Quiet {
            std::ostringstream sink;
            std::streambuf *out = std::cout.rdbuf(sink.rdbuf()), *err = std::cerr.rdbuf(sink.rdbuf());
            ~Quiet() { std::cout.rdbuf(out); std::cerr.rdbuf(err); }
        };
        { Quiet quiet;
          TestReuse(argv[1]); TestMetadataReserve(argv[1]); TestLegacy(argv[1]);
          TestInterruptions(argv[1]); TestInvalidAllocation(argv[1]); }
        std::cout << "ALL REUSABLE ALLOCATION TESTS PASSED - fragmented reuse, replacements, full deletion, metadata reserve, legacy upgrade, interrupted/torn writes, batch commits and bounds\n";
        return 0;
    } catch (const std::exception& error) {
        g_testIoFault.reset();
        std::cerr << error.what() << "\n";
        return 2;
    }
}
