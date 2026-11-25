#define NTH_STORE_TESTING
#define NTH_STORE_COMMAND_TESTING
#define main StoreCommandMain
#include "../src/nothingthere_store.cpp"
#undef main

#include <stdexcept>
#include <sstream>

namespace {

void Check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void SetPassword(const std::string& password) {
    nthcrypto::Wipe(g_storePassword);
    g_storePassword.assign(password.begin(), password.end());
}

std::vector<std::uint8_t> ReadBytes(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}

void WriteBytes(const std::string& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    Check(static_cast<bool>(file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size())), "fixture restore failed");
}

bool Contains(const std::vector<std::uint8_t>& bytes, const std::string& value) {
    return std::search(bytes.begin(), bytes.end(), value.begin(), value.end()) != bytes.end();
}

int RunPhysicalCommand(const std::string& password, std::vector<std::string> operation,
                       std::string& output, std::string& errors, const std::string& serial = "FIXTURE",
                       const std::string& accessFlag = {}) {
    // g_testRegion redirects every storage access to a disposable file. No device API is used.
    std::vector<std::string> args{"store", accessFlag.empty() ? (password.empty() ? "--no-password" : "--password-stdin") : accessFlag,
        "--disk", "1", "--size-mib", "1", "--serial", serial};
    args.insert(args.end(), operation.begin(), operation.end());
    std::vector<char*> pointers;
    for (auto& arg : args) pointers.push_back(arg.data());
    std::istringstream input("NTHPASS1 " + std::to_string(password.size()) + "\n" + password);
    std::ostringstream stdoutCapture, stderrCapture;
    auto* oldInput = std::cin.rdbuf(input.rdbuf());
    auto* oldOutput = std::cout.rdbuf(stdoutCapture.rdbuf());
    auto* oldErrors = std::cerr.rdbuf(stderrCapture.rdbuf());
    const int result = StoreCommandMain(static_cast<int>(pointers.size()), pointers.data());
    std::cin.rdbuf(oldInput); std::cin.clear();
    std::cout.rdbuf(oldOutput); std::cerr.rdbuf(oldErrors);
    g_physicalTarget.reset();
    Check(g_storePassword.empty(), "backend retained password state after returning");
    output = stdoutCapture.str(); errors = stderrCapture.str();
    return result;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 8 && std::string(argv[1]) == "--disk") {
        // Subprocess fixture for the real export wrapper. This test binary never
        // dispatches a physical command unless all I/O is redirected to a file.
        const DWORD required = GetEnvironmentVariableA("NTH_TEST_TRIPWIRE_REGION", nullptr, 0);
        if (required < 2 || required > 32768) return 1;
        std::vector<char> path(required);
        if (GetEnvironmentVariableA("NTH_TEST_TRIPWIRE_REGION", path.data(), required) != required - 1) return 1;
        g_testRegion = TestRegion{path.data(), 0, 2048};
        return StoreCommandMain(argc, argv);
    }
    if (argc != 2) return 1;
    const std::string root = argv[1];
    const auto image = root + "\\encrypted-store.nth";
    const auto legacyImage = root + "\\legacy-store.nth";
    const auto source = root + "\\known-secret.pdf";
    const auto output = root + "\\recovered.pdf";
    const std::string password = "Correct Horse Battery Staple 2026!";
    const std::string wrongPassword = "Incorrect Password 2026!";
    const std::string marker = "NOTHINGTHERE-CONFIDENTIAL-MARKER-7F4C19";
    const std::string payload = "%PDF-1.7\r\n" + marker + "\r\nsecret forensic evidence\r\n%%EOF\r\n";

    try {
        { std::ofstream file(source, std::ios::binary); file.write(payload.data(), payload.size()); }
        SetPassword("");
        { Store store; Check(store.Create(legacyImage, 1), "legacy fixture create failed"); }
        SetPassword(password);
        { Store store; Check(!store.Open(legacyImage), "legacy vault silently accepted as encrypted"); }
        g_allowLegacyCloseVerification = true;
        { Store store; Check(store.Open(legacyImage), "legacy close compatibility open failed");
          Check(store.Verify(), "legacy close compatibility verify failed"); }
        g_allowLegacyCloseVerification = false;
        SetPassword(password);
        { Store store; Check(store.Create(image, 2), "encrypted create failed"); }
        { Store store; Check(store.Open(image), "encrypted open failed");
          Check(store.Put(source, "/evidence/../invalid") == false, "invalid path accepted");
          Check(store.Mkdir("/evidence"), "encrypted mkdir failed");
          Check(store.Put(source, "/evidence/known-secret.pdf"), "encrypted put failed");
          Check(store.Verify(), "encrypted verification failed"); }

        const auto raw = ReadBytes(image);
        Check(!Contains(raw, marker), "raw vault leaked the known plaintext marker");
        Check(!Contains(raw, "%PDF-1.7"), "raw vault leaked the source file signature");
        Check(!Contains(raw, password), "raw vault stored the password");
        Check(Contains(raw, "/evidence/known-secret.pdf"), "expected authenticated plaintext filename missing");

        SetPassword(wrongPassword);
        { Store store; Check(!store.Open(image), "wrong password unlocked encrypted vault"); }

        SetPassword(password);
        { Store store; Check(store.Open(image), "correct password no longer unlocks vault");
          Check(store.Get("/evidence/known-secret.pdf", output), "encrypted export failed"); }
        const auto recovered = ReadBytes(output);
        Check(std::string(recovered.begin(), recovered.end()) == payload, "decrypted bytes differ from source");

        // The first allocated data sector is sector 2 for this one-file fixture.
        // Flip one ciphertext byte in the disposable image: metadata still opens,
        // but AES-GCM must refuse the altered file during verification.
        { std::fstream file(image, std::ios::in | std::ios::out | std::ios::binary);
          file.seekg(2 * 512 + 7); char byte{}; file.read(&byte, 1);
          byte ^= 0x40; file.seekp(2 * 512 + 7); file.write(&byte, 1); }
        { Store store; Check(store.Open(image), "tampered image metadata did not open");
          Check(!store.Verify(), "ciphertext tampering was not detected"); }

        const auto tripwireImage = root + "\\encrypted-tripwire.nth";
        { Store store; Check(store.Create(tripwireImage, 1), "encrypted tripwire fixture creation failed");
          Check(!store.GenerateTripwire("/bait.pdf"), "image storage accepted tripwire generation"); }
        g_testRegion = TestRegion{tripwireImage, 0, 2048};
        { Store store; Check(store.Open("region"), "physical tripwire fixture failed to open");
          Check(store.GenerateTripwire("/bait.pdf"), "encrypted tripwire creation failed");
          Check(!store.GenerateTripwire("/bait.pdf"), "tripwire creation replaced an existing file");
          Check(store.Get("/bait.pdf", output), "generated bait fixture could not be read"); }
        const auto generatedBait = ReadBytes(output);
        Check(generatedBait.size() >= 1024 && generatedBait.size() <= 16384 &&
              std::find(generatedBait.begin(), generatedBait.end(), 0) == generatedBait.end(), "generated bait is not bounded text");
        const auto tripwireRaw = ReadBytes(tripwireImage);
        Check(!Contains(tripwireRaw, "Notes\r\n\r\n"), "encrypted tripwire leaked generated text");
        SetPassword(wrongPassword);
        { Store store; Check(!store.Open(tripwireImage), "wrong password unlocked a tripwire image"); }
        SetPassword(password);
        { Store store; Check(store.Open("region"), "encrypted tripwire fixture failed to reopen");
          Check(store.Get("/bait.pdf", output), "encrypted bait export failed"); }
        Check(ReadBytes(output) == generatedBait && ReadBytes(tripwireImage) == tripwireRaw,
              "tripwire open changed the file bytes or the image");

        { Store store; Check(store.Open("region"), "timed tripwire fixture did not open");
          // Emulate a vault written by v0.8.4, retaining its old duration bits.
          Check(store.PutMany({{source, "/timed-bait.pdf"}}, true, 5), "legacy timed fixture creation failed");
          Check(store.Rename("/timed-bait.pdf", "/renamed-timed.pdf"), "timed tripwire rename failed"); }
        { Store store; Check(store.Open("region"), "timed tripwire metadata did not reopen");
          Check(store.IsDestructiveTripwire("/renamed-timed.pdf") && store.ExportTriggersTripwire() &&
                store.IsDestructiveTripwire("/bait.pdf"), "existing tripwires did not become destructive");
          Check(store.GenerateTripwire("/new-bait.txt"), "destructive tripwire creation failed");
          Check(store.Get("/new-bait.txt", output), "generated rename fixture could not be read");
          const auto beforeRename = ReadBytes(output);
          Check(store.Rename("/new-bait.txt", "/new-bait.pdf") && store.IsDestructiveTripwire("/new-bait.pdf"),
                "changing the extension disarmed generated bait");
          Check(store.Rename("/new-bait.pdf", "/new-bait") && store.IsDestructiveTripwire("/new-bait") &&
                store.Get("/new-bait", output) && ReadBytes(output) == beforeRename,
                "removing the extension changed/disarmed generated bait");
          Check(store.Put(source, "/ordinary.pdf"), "ordinary fixture import failed");
          Check(store.Verify(), "verification could not read tripwire metadata and contents"); }
        std::string creationOutput, creationErrors;
        Check(RunPhysicalCommand(password, {"create-erase-tripwire", "/cli-bait.txt"}, creationOutput, creationErrors) == 0,
              "physical generated creation still required a source file");
        const auto beforeTrigger = ReadBytes(tripwireImage);
        for (const auto* removed : {"create-tripwire", "simulate-tripwire"}) {
            Check(RunPhysicalCommand(password, {removed, "/bait.pdf"}, creationOutput, creationErrors) == 1 &&
                creationErrors == "Unknown command.\n" && ReadBytes(tripwireImage) == beforeTrigger,
                "removed demo command remained available or modified a vault");
        }
        Check(RunPhysicalCommand(password, {"create-erase-tripwire", source, "/imported-bait.txt"}, creationOutput, creationErrors) == 1 &&
              ReadBytes(tripwireImage) == beforeTrigger, "the removed tripwire-import syntax still created a file");
        const auto blockedExport = root + "\\blocked-export.pdf";
        for (const auto& path : {"/renamed-timed.pdf", "/new-bait"}) {
            for (const auto& operation : std::vector<std::vector<std::string>>{
                    {"show", path}, {"edit-text", path}, {"get", path, blockedExport}, {"export-stream"}}) {
                std::string outputText, errors;
                WriteBytes(tripwireImage, beforeTrigger);
                Check(RunPhysicalCommand(password, operation, outputText, errors) == kTripwireEraseExitCode &&
                      errors == "NTH_TRIPWIRE_ERASE\n" && outputText.empty(),
                      "physical bait read/export did not refuse before returning contents");
                const auto marked = ReadBytes(tripwireImage);
                Check(marked != beforeTrigger && std::equal(marked.begin() + 1024, marked.end() - 512, beforeTrigger.begin() + 1024) &&
                      GetFileAttributesA(blockedExport.c_str()) == INVALID_FILE_ATTRIBUTES,
                      "trigger did not persist markers or changed payload before the erase workflow");
                Check(RunPhysicalCommand(password, {"list"}, outputText, errors) == 2 &&
                      errors.find("NTH_TRIPWIRE_ERASE_PENDING") != std::string::npos && outputText.empty(),
                      "a fresh backend without local receipts reopened a marked vault");
                Check(RunPhysicalCommand(password, {"erase-tripwire"}, outputText, errors) == 0,
                      "authenticated marker recovery failed");
                const auto erased = ReadBytes(tripwireImage);
                Check(std::all_of(erased.begin(), erased.end(), [](auto byte) { return byte == 0; }),
                      "marker recovery did not erase the complete region");
            }
        }
        WriteBytes(tripwireImage, beforeTrigger);
        for (const auto& operation : std::vector<std::vector<std::string>>{{"list"}, {"verify"}, {"get", "/ordinary.pdf", output}}) {
            std::string outputText, errors;
            Check(RunPhysicalCommand(password, operation, outputText, errors) == 0 && errors.find("NTH_TRIPWIRE_ERASE") == std::string::npos,
                  "ordinary access or verification triggered destruction");
        }
        std::string outputText, errors;
        Check(RunPhysicalCommand(password, {"show", "/new-bait"}, outputText, errors) == 72, "marker fixture did not arm");
        const auto marked = ReadBytes(tripwireImage);
        Check(RunPhysicalCommand(wrongPassword, {"erase-tripwire"}, outputText, errors) == 3 && ReadBytes(tripwireImage) == marked,
              "wrong password authorized erasure recovery");
        Check(RunPhysicalCommand(password, {"erase-tripwire"}, outputText, errors, "DIFFERENT-DISK") == 3 && ReadBytes(tripwireImage) == marked,
              "marker was accepted for a different ATA serial");
        auto tamperedMarker = marked;
        for (const auto sector : nthtripwire::MarkerSectors(2048)) tamperedMarker[sector * 512 + 100] ^= 1;
        WriteBytes(tripwireImage, tamperedMarker);
        Check(RunPhysicalCommand(password, {"erase-tripwire"}, outputText, errors) == 3 && ReadBytes(tripwireImage) == tamperedMarker,
              "tampered marker authorized recovery writes");
        // Fail before payload, during payload, at its flush and during final header clearing.
        for (const int failure : {6, 8, 22, 25, 27}) {
            WriteBytes(tripwireImage, marked);
            g_testIoFault = TestIoFault{failure, false};
            Check(RunPhysicalCommand(password, {"erase-tripwire"}, outputText, errors) == 3,
                  "injected marker-preserving erase failure was ignored");
            g_testIoFault.reset();
            Check(RunPhysicalCommand(password, {"list"}, outputText, errors) == 2 &&
                  errors.find("NTH_TRIPWIRE_ERASE_PENDING") != std::string::npos,
                  "interrupted erasure lost its portable pending marker");
            Check(RunPhysicalCommand(password, {"erase-tripwire"}, outputText, errors) == 0,
                  "an interrupted marker-preserving erase could not resume");
        }
        // A tear while arming must not allow fallback to untouched normal roots.
        for (const int failure : {0, 2, 4}) {
            WriteBytes(tripwireImage, beforeTrigger);
            g_testIoFault = TestIoFault{failure, true};
            Check(RunPhysicalCommand(password, {"show", "/new-bait"}, outputText, errors) == 3,
                  "failed marker persistence was reported as durable");
            g_testIoFault.reset();
            Check(RunPhysicalCommand(password, {"get", "/ordinary.pdf", blockedExport}, outputText, errors) == 2 &&
                  errors.find("NTH_TRIPWIRE_ERASE_PENDING") != std::string::npos,
                  "a torn marker write allowed fallback to normal filesystem roots");
        }
        WriteBytes(tripwireImage, beforeTrigger); // Unmarked fixture for the real export-wrapper subprocess test.
        Check(RunPhysicalCommand("", {"verify"}, outputText, errors) == 2 &&
            errors.find("NTH_PASSWORD_REJECTED") != std::string::npos && ReadBytes(tripwireImage) == beforeTrigger,
            "blank password bypassed encryption or modified an encrypted vault");
        std::cout << "TRIPWIRE DISPATCH/MARKER TESTS PASSED - portable denial, authenticated recovery, all triggers, interrupted/torn writes and marker-last erasure\n";
        g_testRegion.reset();

        for (const bool encrypted : {false, true}) {
            const auto existingImage = root + (encrypted ? "\\required-encrypted.nth" : "\\existing-plain.nth");
            const auto selectedPassword = encrypted ? password : std::string{};
            if (encrypted) {
                WriteBytes(existingImage, std::vector<std::uint8_t>(1024 * 1024, 0));
            } else {
                // Manufacture an existing legacy fixture through the image API,
                // never through physical-vault creation.
                SetPassword("");
                Store legacy;
                Check(legacy.Create(existingImage, 1), "existing unencrypted fixture setup failed");
            }
            g_testRegion = TestRegion{existingImage, 0, 2048};
            SetEnvironmentVariableA("NTH_VAULT_PASSWORD", password.c_str());
            if (encrypted) {
                Check(RunPhysicalCommand(password, {"create"}, outputText, errors) == 0,
                    "encrypted physical creation failed");
            } else {
                const auto before = ReadBytes(existingImage);
                for (const auto* flag : {"--no-password", "--legacy-no-password"}) {
                    Check(RunPhysicalCommand("", {"create"}, outputText, errors, "FIXTURE", flag) == 1 &&
                        errors.find("creation requires an encryption password") != std::string::npos && ReadBytes(existingImage) == before,
                        "blank creation borrowed an inherited password or changed existing storage");
                }
            }
            SetEnvironmentVariableA("NTH_VAULT_PASSWORD", nullptr);
            const auto created = ReadBytes(existingImage);
            Superblock header{};
            std::memcpy(&header, created.data(), sizeof(header));
            Check(header.version == (encrypted ? kEncryptedVersion : kVersion), "creation used the wrong encryption format");
            Check(RunPhysicalCommand(selectedPassword, {"mkdir", "/evidence"}, outputText, errors) == 0 &&
                RunPhysicalCommand(selectedPassword, {"put", source, "/evidence/file.pdf"}, outputText, errors) == 0 &&
                RunPhysicalCommand(selectedPassword, {"verify"}, outputText, errors) == 0 &&
                RunPhysicalCommand(selectedPassword, {"get", "/evidence/file.pdf", output}, outputText, errors) == 0,
                "encrypted or existing legacy vault did not reopen, verify or round-trip a file");
            Check(ReadBytes(output) == std::vector<std::uint8_t>(payload.begin(), payload.end()), "exported bytes differ");
            const auto stored = ReadBytes(existingImage);
            Check(Contains(stored, marker) != encrypted, "raw storage did not match the selected encryption mode");
            if (!encrypted) {
                Check(RunPhysicalCommand("", {"create-erase-tripwire", "/bait.txt"}, outputText, errors) == 3 &&
                    ReadBytes(existingImage) == stored, "unencrypted vault accepted tripwire creation");
                Check(RunPhysicalCommand("", {"verify"}, outputText, errors, "FIXTURE", "--legacy-no-password") == 0,
                    "existing legacy access flag stopped working");
                Check(RunPhysicalCommand("", {"create"}, outputText, errors, "FIXTURE", "--password-stdin") == 1 &&
                    ReadBytes(existingImage) == stored, "empty encrypted password framing silently created plaintext storage");
            }
            g_testRegion.reset();
        }
        std::cout << "REQUIRED ENCRYPTION TESTS PASSED - encrypted creation, blank creation refusal without writes, existing legacy round trip and encrypted blank rejection\n";

        // Generation must not alter a full vault when its random payload cannot fit.
        const auto fullImage = root + "\\full-generated.nth";
        const auto fullSource = root + "\\full-source.bin";
        { std::ofstream file(fullSource, std::ios::binary); const std::string full(2046 * 512, 'X'); file.write(full.data(), full.size()); }
        SetPassword(password);
        { Store store; Check(store.Create(fullImage, 1), "full generation fixture create failed");
          Check(store.Put(fullSource, "/full"), "full generation fixture fill failed"); }
        const auto fullBefore = ReadBytes(fullImage);
        g_testRegion = TestRegion{fullImage, 0, 2048};
        { Store store; Check(store.Open("region") && !store.GenerateTripwire("/does-not-fit.txt"), "generation accepted a full vault"); }
        g_testRegion.reset();
        Check(ReadBytes(fullImage) == fullBefore, "failed generation modified the full vault");

        nthcrypto::Wipe(g_storePassword);
        std::cout << "ALL ENCRYPTED STORE TESTS PASSED - raw plaintext absent, correct-password round trip, wrong-password rejection and tamper detection\n";
        return 0;
    } catch (const std::exception& error) {
        nthcrypto::Wipe(g_storePassword);
        std::cerr << error.what() << "\n";
        return 2;
    }
}
