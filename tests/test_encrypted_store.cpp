#define NTH_STORE_TESTING
#include "../src/nothingthere_store.cpp"

#include <stdexcept>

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

bool Contains(const std::vector<std::uint8_t>& bytes, const std::string& value) {
    return std::search(bytes.begin(), bytes.end(), value.begin(), value.end()) != bytes.end();
}

} // namespace

int main(int argc, char** argv) {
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
        { Store store; Check(store.Create(tripwireImage, 1), "encrypted tripwire image creation failed");
          Check(store.PutTripwire(source, "/bait.pdf"), "encrypted tripwire creation failed");
          Check(!store.PutTripwire(source, "/bait.pdf"), "tripwire creation replaced an existing file"); }
        const auto tripwireRaw = ReadBytes(tripwireImage);
        Check(!Contains(tripwireRaw, marker), "encrypted tripwire leaked file contents");
        SetPassword(wrongPassword);
        { Store store; Check(!store.Open(tripwireImage), "wrong password unlocked a tripwire image"); }
        SetPassword(password);
        { Store store; Check(store.Open(tripwireImage, true), "encrypted tripwire image failed to reopen read-only");
          Check(store.SimulateTripwire("/bait.pdf"), "encrypted tripwire did not trigger the simulation");
          Check(store.Get("/bait.pdf", output), "encrypted bait export failed"); }
        Check(ReadBytes(output) == recovered && ReadBytes(tripwireImage) == tripwireRaw,
              "tripwire open changed the file bytes or the image");

        g_testRegion = TestRegion{tripwireImage, 0, 2048};
        { Store store; Check(store.Open("region"), "timed tripwire fixture did not open");
          Check(store.PutTripwire(source, "/timed-bait.pdf", 5), "timed tripwire creation failed");
          Check(store.Rename("/timed-bait.pdf", "/renamed-timed.pdf"), "timed tripwire rename failed"); }
        { Store store; Check(store.Open("region"), "timed tripwire metadata did not reopen");
          Check(store.TripwireMinutes("/renamed-timed.pdf") == 5 && store.ExportTripwireMinutes() == 5 &&
                store.TripwireMinutes("/bait.pdf") == 0, "timed tripwire policy did not round trip");
          Check(store.Verify(), "verification could not read timed tripwire metadata and contents"); }
        g_testRegion.reset();

        nthcrypto::Wipe(g_storePassword);
        std::cout << "ALL ENCRYPTED STORE TESTS PASSED - raw plaintext absent, correct-password round trip, wrong-password rejection and tamper detection\n";
        return 0;
    } catch (const std::exception& error) {
        nthcrypto::Wipe(g_storePassword);
        std::cerr << error.what() << "\n";
        return 2;
    }
}
