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

        nthcrypto::Wipe(g_storePassword);
        std::cout << "ALL ENCRYPTED STORE TESTS PASSED - raw plaintext absent, correct-password round trip, wrong-password rejection and tamper detection\n";
        return 0;
    } catch (const std::exception& error) {
        nthcrypto::Wipe(g_storePassword);
        std::cerr << error.what() << "\n";
        return 2;
    }
}
