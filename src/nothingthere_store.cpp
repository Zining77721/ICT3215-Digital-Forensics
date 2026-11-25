#include "physical_store.h"
#include "store_crypto.h"
#include "tripwire_marker.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

constexpr std::uint32_t kSectorSize = 512;
constexpr std::uint32_t kLegacyVersion = 1;
constexpr std::uint32_t kVersion = 2;
constexpr std::uint32_t kEncryptedVersion = 3;
constexpr std::uint64_t kFirstRecordSector = 2;
constexpr std::size_t kMaxTextBytes = 1024 * 1024;

#pragma pack(push, 1)
struct Superblock {
    char magic[8];
    std::uint32_t version;
    std::uint32_t sectorSize;
    std::uint64_t totalSectors;
    std::uint64_t nextFreeSector;
    std::uint64_t nextSequence;
    std::uint32_t crc32;
    std::uint8_t reserved[kSectorSize - 44];
};

struct RecordHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t type;
    std::uint64_t sequence;
    std::int64_t timestamp;
    std::uint64_t dataSize;
    std::uint32_t pathSize;
    std::uint32_t dataCrc32;
    std::uint32_t headerCrc32;
    std::uint32_t reserved;
};

struct SnapshotRoot {
    char magic[8];
    std::uint64_t firstSector; // Zero means the snapshot is inline in this superblock.
    std::uint64_t bytes;
    std::uint32_t crc32;
    std::uint32_t reserved;
};

struct CryptoHeader {
    char magic[8];
    std::uint8_t salt[nthcrypto::kSaltBytes];
    std::uint32_t pbkdf2Iterations;
    std::uint8_t verifierNonce[nthcrypto::kNonceBytes];
    std::uint8_t verifierTag[nthcrypto::kTagBytes];
    std::uint8_t metadataHmac[nthcrypto::kHmacBytes];
};
#pragma pack(pop)

static_assert(sizeof(Superblock) == kSectorSize, "superblock must occupy one sector");
static_assert(sizeof(RecordHeader) == 56, "record header layout changed");

enum class RecordType : std::uint32_t {
    Put = 1,
    Mkdir = 2,
    Delete = 3,
    Rename = 4,
};

struct Extent {
    std::uint64_t start{}, count{};
};

struct Node {
    bool directory{};
    std::uint64_t dataSector{};
    std::uint64_t dataSize{};
    std::uint32_t dataCrc32{};
    std::int64_t timestamp{};
    std::vector<Extent> extents;
    nthcrypto::Nonce nonce{};
    nthcrypto::Tag tag{};
    bool tripwire{};
    unsigned tripwireMinutes{}; // Legacy on-disk field; all physical tripwires now erase.
};

constexpr std::uint32_t kDirectoryEntry = 1;
constexpr std::uint32_t kTripwireEntry = 2;
constexpr unsigned kMaxTripwireMinutes = 10080;
constexpr int kTripwireEraseExitCode = 72;

constexpr std::size_t kInlineSnapshotBytes = sizeof(Superblock::reserved) - sizeof(SnapshotRoot);
constexpr std::size_t kEncryptedInlineSnapshotBytes =
    sizeof(Superblock::reserved) - sizeof(SnapshotRoot) - sizeof(CryptoHeader);
constexpr std::size_t kMetadataPayload = kSectorSize - sizeof(std::uint64_t);

std::uint64_t DataSectors(std::uint64_t bytes) {
    return bytes / kSectorSize + (bytes % kSectorSize != 0);
}

template<class T> void Pack(nthmem::Bytes& bytes, const T& value) {
    const auto* begin = reinterpret_cast<const std::uint8_t*>(&value);
    bytes.insert(bytes.end(), begin, begin + sizeof(value));
}

template<class T> bool Unpack(const nthmem::Bytes& bytes, std::size_t& position, T& value) {
    if (position > bytes.size() || sizeof(value) > bytes.size() - position) return false;
    std::memcpy(&value, bytes.data() + position, sizeof(value));
    position += sizeof(value);
    return true;
}

std::uint32_t Crc32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320u &
                                static_cast<std::uint32_t>(-
                                    static_cast<std::int32_t>(crc & 1u)));
        }
    }
    return ~crc;
}

std::string WinError(DWORD error) {
    LPSTR buffer = nullptr;
    const DWORD length = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, 0, reinterpret_cast<LPSTR>(&buffer), 0, nullptr);
    std::string message = length && buffer ? std::string(buffer, length) : "unknown error";
    if (buffer) LocalFree(buffer);
    while (!message.empty() &&
           (message.back() == '\r' || message.back() == '\n' || message.back() == ' ')) {
        message.pop_back();
    }
    return message;
}

std::optional<PhysicalStoreTarget> g_physicalTarget;
nthmem::Bytes g_storePassword;
bool g_allowLegacyCloseVerification{};
bool g_allowLegacyPhysicalAccess{};
#ifdef NTH_STORE_TESTING
struct TestRegion { std::string path; std::uint64_t base, count; };
std::optional<TestRegion> g_testRegion;
struct TestIoFault { std::int64_t after; bool tear; bool fired{}; };
std::optional<TestIoFault> g_testIoFault;
std::uint64_t g_testIoCalls{};
bool TestIoFails() {
    ++g_testIoCalls;
    if (!g_testIoFault) return false;
    if (g_testIoFault->fired || g_testIoFault->after-- == 0) {
        g_testIoFault->fired = true;
        return true;
    }
    return false;
}
#endif

class SectorImage {
public:
    ~SectorImage() {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    }

    bool Open(const std::string& path, bool create, std::uint64_t bytes = 0, bool readOnly = false) {
#ifdef NTH_STORE_TESTING
        // File-backed region harness, compiled only into the test executable.
        if (g_testRegion) {
            handle_ = CreateFileA(g_testRegion->path.c_str(), GENERIC_READ | GENERIC_WRITE,
                0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle_ == INVALID_HANDLE_VALUE) return false;
            baseSector_ = g_testRegion->base;
            sectors_ = g_testRegion->count;
            physical_ = true;
            LARGE_INTEGER length{};
            return GetFileSizeEx(handle_, &length) &&
                baseSector_ + sectors_ <= static_cast<std::uint64_t>(length.QuadPart) / 512 &&
                (!create || bytes == sectors_ * 512);
        }
#endif
        if (g_physicalTarget) {
            handle_ = OpenVaultRegion(*g_physicalTarget, baseSector_, sectors_);
            if (handle_ == INVALID_HANDLE_VALUE) return false;
            physical_ = true;
            ataData_ = true;
            if (create) {
                if (bytes != sectors_ * kSectorSize) return false;
                // Never silently reinitialise an existing vault, including its backup.
                for (std::uint64_t n = 0; n < 2; ++n) {
                    std::array<std::uint8_t, kSectorSize> old{};
                    if (!Read(n, old.data())) return false;
                    if (std::memcmp(old.data(), "NTHFS1", 6) == 0 || nthtripwire::LooksLikeMarker(old.data())) {
                        std::cerr << "A vault already exists. Open it, or erase it before creating a replacement.\n";
                        return false;
                    }
                }
                std::array<std::uint8_t, kSectorSize> anchor{};
                if (!Read(sectors_ - 1, anchor.data()) || nthtripwire::LooksLikeMarker(anchor.data())) {
                    std::cerr << "A pending tripwire marker must be erased before creating storage.\n";
                    return false;
                }
            }
            return true;
        }
        handle_ = CreateFileA(path.c_str(), readOnly ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ, nullptr,
                              create ? CREATE_NEW : OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            std::cerr << "Cannot open image: " << WinError(GetLastError()) << "\n";
            return false;
        }
        if (create) {
            LARGE_INTEGER length{};
            if (bytes > static_cast<std::uint64_t>(std::numeric_limits<LONGLONG>::max())) {
                std::cerr << "Image is too large.\n";
                return false;
            }
            length.QuadPart = static_cast<LONGLONG>(bytes);
            if (!SetFilePointerEx(handle_, length, nullptr, FILE_BEGIN) ||
                !SetEndOfFile(handle_)) {
                std::cerr << "Cannot size image: " << WinError(GetLastError()) << "\n";
                return false;
            }
        }
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(handle_, &size) || size.QuadPart < 0 ||
            size.QuadPart % kSectorSize != 0) {
            std::cerr << "Image size is invalid or not sector aligned.\n";
            return false;
        }
        sectors_ = static_cast<std::uint64_t>(size.QuadPart) / kSectorSize;
        return true;
    }

    std::uint64_t SectorCount() const { return sectors_; }
    std::uint64_t BaseSector() const { return baseSector_; }
    bool IsPhysical() const { return physical_; }

    bool Read(std::uint64_t sector, std::uint8_t* buffer, std::uint32_t count = 1) {
        return Transfer(sector, buffer, count, false);
    }

    bool Write(std::uint64_t sector, const std::uint8_t* buffer,
               std::uint32_t count = 1) {
#ifdef NTH_STORE_TESTING
        if (TestIoFails()) {
            if (g_testIoFault->tear && sector < sectors_ && count == 1) {
                std::array<std::uint8_t, kSectorSize> torn{};
                if (Transfer(sector, torn.data(), 1, false)) {
                    std::copy(buffer, buffer + kSectorSize / 2, torn.begin());
                    Transfer(sector, torn.data(), 1, true);
                }
            }
            return false;
        }
#endif
        return Transfer(sector, const_cast<std::uint8_t*>(buffer), count, true);
    }

    bool Flush() {
#ifdef NTH_STORE_TESTING
        if (TestIoFails()) return false;
#endif
        return ataData_ ? AtaFlushCache(handle_) : FlushFileBuffers(handle_) != FALSE;
    }

private:
    bool Transfer(std::uint64_t sector, std::uint8_t* buffer,
                  std::uint32_t count, bool write) {
        if (count == 0 || sector >= sectors_ || count > sectors_ - sector) {
            std::cerr << "Refused out-of-range sector access.\n";
            return false;
        }
        const std::uint64_t bytes64 = static_cast<std::uint64_t>(count) * kSectorSize;
        if (bytes64 > std::numeric_limits<DWORD>::max()) return false;
        if (ataData_) {
            if (!AtaTransferSectors28(handle_, baseSector_ + sector, buffer, count, write)) return false;
            if (write) {
                if (!AtaFlushCache(handle_)) return false;
                nthmem::Bytes check(static_cast<std::size_t>(bytes64));
                if (!AtaTransferSectors28(handle_, baseSector_ + sector, check.data(), count, false) ||
                    !std::equal(check.begin(), check.end(), buffer)) {
                    std::cerr << "ATA HPA storage write read-back mismatch.\n";
                    return false;
                }
            }
            return true;
        }
        LARGE_INTEGER offset{};
        offset.QuadPart = static_cast<LONGLONG>((baseSector_ + sector) * kSectorSize);
        if (!SetFilePointerEx(handle_, offset, nullptr, FILE_BEGIN)) return false;
        DWORD transferred = 0;
        const bool ok = write
            ? WriteFile(handle_, buffer, static_cast<DWORD>(bytes64), &transferred, nullptr) != FALSE
            : ReadFile(handle_, buffer, static_cast<DWORD>(bytes64), &transferred, nullptr) != FALSE;
        if (!ok || transferred != bytes64) {
            std::cerr << (write ? "Image write" : "Image read")
                      << " failed: " << WinError(GetLastError()) << "\n";
            return false;
        }
        if (write && physical_) {
            // Verify only touched sectors; normal file operations never copy the whole vault.
            if (!FlushFileBuffers(handle_) || !SetFilePointerEx(handle_, offset, nullptr, FILE_BEGIN))
                return false;
            nthmem::Bytes check(static_cast<std::size_t>(bytes64));
            DWORD read = 0;
            if (!ReadFile(handle_, check.data(), static_cast<DWORD>(bytes64), &read, nullptr) ||
                read != bytes64 || !std::equal(check.begin(), check.end(), buffer)) {
                std::cerr << "Direct sector write read-back mismatch.\n";
                return false;
            }
        }
        return true;
    }

    HANDLE handle_{INVALID_HANDLE_VALUE};
    std::uint64_t sectors_{};
    std::uint64_t baseSector_{};
    bool physical_{};
    bool ataData_{};
};

std::optional<std::string> NormalizePath(std::string path, bool allowRoot = false) {
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path.empty() || path.front() != '/') path.insert(path.begin(), '/');
    std::string normalized;
    normalized.reserve(path.size());
    bool slash = false;
    for (char character : path) {
        if (character == '/') {
            if (!slash) normalized.push_back('/');
            slash = true;
        } else {
            if (static_cast<unsigned char>(character) < 0x20) return std::nullopt;
            normalized.push_back(character);
            slash = false;
        }
    }
    while (normalized.size() > 1 && normalized.back() == '/') normalized.pop_back();
    std::size_t start = 1;
    while (start <= normalized.size()) {
        const auto end = normalized.find('/', start);
        const auto part = normalized.substr(start, end - start);
        if (part == "." || part == ".." || part.empty()) return std::nullopt;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if ((!allowRoot && normalized == "/") ||
        normalized.size() > kSectorSize - sizeof(RecordHeader)) {
        return std::nullopt;
    }
    return normalized;
}

std::string ParentPath(const std::string& path) {
    const auto slash = path.find_last_of('/');
    return slash == 0 ? "/" : path.substr(0, slash);
}

class Store {
public:
    ~Store() { nthcrypto::Wipe(encryptionKey_); }

    bool Create(const std::string& imagePath, std::uint64_t sizeMiB) {
        if (sizeMiB == 0 ||
            sizeMiB > std::numeric_limits<std::uint64_t>::max() / (1024ULL * 1024ULL)) {
            std::cerr << "Invalid image size.\n";
            return false;
        }
        const auto bytes = sizeMiB * 1024ULL * 1024ULL;
        if (bytes / kSectorSize < 128 || !image_.Open(imagePath, true, bytes)) return false;
        super_ = {};
        const std::array<char, 8> magic{'N','T','H','F','S','1','\0','\0'};
        std::copy(magic.begin(), magic.end(), super_.magic);
        super_.version = g_storePassword.empty() ? kVersion : kEncryptedVersion;
        super_.sectorSize = kSectorSize;
        super_.totalSectors = image_.SectorCount();
        super_.nextFreeSector = kFirstRecordSector;
        super_.nextSequence = 1;
        if (super_.version == kEncryptedVersion && !InitialiseEncryption(super_)) return false;
        const auto snapshot = Serialize(nodes_);
        if (!SetSnapshotRoot(super_, snapshot, {})) return false;
        if (!WriteSuperblocks(super_)) return false;
        matchingRoots_ = {true, true};
        std::cout << "Created NothingThere filesystem image: " << imagePath << "\n"
                  << "  size: " << sizeMiB << " MiB\n"
                  << "  sectors: " << super_.totalSectors << "\n"
                  << "  encryption: " << (super_.version == kEncryptedVersion ?
                      "AES-256-GCM (password required)" : "none") << "\n";
        return true;
    }

    bool Open(const std::string& imagePath, bool readOnly = false) {
        if (!image_.Open(imagePath, false, 0, readOnly)) return false;
        if (PendingMarker()) {
            std::cerr << "NTH_TRIPWIRE_ERASE_PENDING\n"
                      << "This vault is marked for erasure on disk. File access is refused; finish erasure recovery.\n";
            return false;
        }
        std::array<std::uint8_t, kSectorSize> first{}, second{};
        if (!image_.Read(0, first.data()) || !image_.Read(1, second.data())) return false;
        const auto one = DecodeSuperblock(first);
        const auto two = DecodeSuperblock(second);
        if (!one && !two) {
            std::cerr << "No valid vault header found.\n";
            return false;
        }
        std::vector<Superblock> candidates;
        if (one) candidates.push_back(*one);
        if (two) candidates.push_back(*two);
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            return a.nextSequence > b.nextSequence;
        });
        bool rejectedPassword = false, acceptedPassword = false;
        for (const auto& candidate : candidates) {
            super_ = candidate;
            nodes_.clear(); metadataSectors_.clear();
            if (super_.totalSectors != image_.SectorCount() || super_.totalSectors < 128) continue;
            if (super_.version == kEncryptedVersion) {
                if (g_storePassword.empty()) {
                    std::cerr << "This vault is encrypted. Enter its password.\n";
                    std::cerr << "NTH_PASSWORD_REJECTED\n";
                    return false;
                }
                bool tagMismatch = false;
                if (!UnlockEncryption(super_, tagMismatch)) {
                    rejectedPassword |= tagMismatch;
                    continue;
                }
                acceptedPassword = true;
            } else if (!g_storePassword.empty()) {
                if (!g_allowLegacyCloseVerification) {
                    std::cerr << "This vault is unencrypted. Leave the password blank.\n";
                    return false;
                }
                std::cerr << "Vault verified for concealment. Its contents remain unencrypted.\n";
            }
            const bool loaded = super_.version == kLegacyVersion ?
                (super_.nextFreeSector >= 2 && super_.nextFreeSector <= super_.totalSectors && Scan()) : LoadSnapshot();
            if (!loaded || !ValidateNodes(nodes_, metadataSectors_)) continue;
            matchingRoots_[0] = one && std::memcmp(&*one, &candidate, sizeof(candidate)) == 0;
            matchingRoots_[1] = two && std::memcmp(&*two, &candidate, sizeof(candidate)) == 0;
            return true;
        }
        if (rejectedPassword && !acceptedPassword) std::cerr << "NTH_PASSWORD_REJECTED\n";
        std::cerr << (g_storePassword.empty() ? "No valid filesystem snapshot was found.\n" :
            "Unlock failed: the password is incorrect or encrypted storage is damaged.\n");
        return false;
    }

    bool ArmTripwireErasure() {
        if (!image_.IsPhysical() || !encrypted_) return false;
        nthtripwire::Marker marker{};
        std::memcpy(marker.magic, "NTHERASE", 8);
        marker.version = 1;
        marker.sectorBytes = kSectorSize;
        marker.regionSectors = image_.SectorCount();
        marker.nativeSectors = image_.BaseSector() + image_.SectorCount();
        const auto crypto = ReadCryptoHeader(super_);
        std::memcpy(marker.salt, crypto.salt, sizeof(marker.salt));
        marker.iterations = crypto.pbkdf2Iterations;
        nthcrypto::Hmac binding{}, authentication{};
        if (!MarkerDeviceBinding(encryptionKey_, binding)) return false;
        std::memcpy(marker.deviceBinding, binding.data(), binding.size());
        if (!nthcrypto::ComputeHmac(encryptionKey_, MarkerAuthenticatedBytes(marker), authentication)) return false;
        std::memcpy(marker.authentication, authentication.data(), authentication.size());
        if (!PersistMarker(marker)) {
            std::cerr << "NTH_STORE_REOPEN_REQUIRED\nNTH_TRIPWIRE_ERASE_PENDING\n"
                      << "Could not verify durable tripwire markers. File contents were not returned.\n";
            return false;
        }
        return true;
    }

    bool ErasePendingTripwire(const std::string& imagePath) {
        if (!image_.Open(imagePath, false) || !image_.IsPhysical()) return false;
        std::optional<nthtripwire::Marker> accepted;
        for (const auto sector : nthtripwire::MarkerSectors(image_.SectorCount())) {
            nthtripwire::Marker candidate{};
            if (!image_.Read(sector, reinterpret_cast<std::uint8_t*>(&candidate))) return false;
            if (!nthtripwire::ValidShape(candidate) || candidate.regionSectors != image_.SectorCount() ||
                candidate.nativeSectors != image_.BaseSector() + image_.SectorCount()) continue;
            if (accepted && std::memcmp(&*accepted, &candidate, sizeof(candidate)) == 0) continue;
            nthcrypto::Salt salt{};
            std::memcpy(salt.data(), candidate.salt, salt.size());
            nthcrypto::Key key{};
            nthmem::ScopedWipe wipeKey(key);
            nthcrypto::Hmac authentication{}, binding{};
            if (!nthcrypto::DeriveKey(g_storePassword, salt, candidate.iterations, key) ||
                !nthcrypto::ComputeHmac(key, MarkerAuthenticatedBytes(candidate), authentication) ||
                !nthcrypto::ConstantTimeEqual(authentication.data(), candidate.authentication, authentication.size()) ||
                !MarkerDeviceBinding(key, binding) ||
                !nthcrypto::ConstantTimeEqual(binding.data(), candidate.deviceBinding, binding.size())) continue;
            if (accepted && std::memcmp(&*accepted, &candidate, sizeof(candidate)) != 0) {
                std::cerr << "Conflicting authenticated tripwire markers; erasure refused.\n";
                return false;
            }
            accepted = candidate;
        }
        if (!accepted) {
            std::cerr << "No authenticated tripwire marker matches this disk, region and password. Erasure refused.\n";
            return false;
        }
        // Repair an interrupted marker write before touching the remaining payload.
        if (!PersistMarker(*accepted)) return false;
        if (!nthtripwire::ErasePayloadThenMarkers(image_.SectorCount(),
                [&](auto sector, auto* data, auto count) { return image_.Read(sector, data, count); },
                [&](auto sector, const auto* data, auto count) { return image_.Write(sector, data, count); },
                [&]() { return image_.Flush(); })) {
            std::cerr << "Tripwire erase/verification failed. Surviving markers continue to block file access.\n";
            return false;
        }
        std::cout << "TRIPWIRE ERASE PASS - all reserved sectors zeroed and verified; disk markers cleared last.\n";
        return true;
    }

private:
    bool PendingMarker() {
        if (image_.SectorCount() < 4) return true;
        for (const auto sector : nthtripwire::MarkerSectors(image_.SectorCount())) {
            std::array<std::uint8_t, kSectorSize> bytes{};
            // An unreadable marker location must not permit fallback to a backup root.
            if (!image_.Read(sector, bytes.data()) || nthtripwire::LooksLikeMarker(bytes.data())) return true;
        }
        return false;
    }

    static nthmem::Bytes MarkerAuthenticatedBytes(nthtripwire::Marker marker) {
        std::memset(marker.authentication, 0, sizeof(marker.authentication));
        const auto* begin = reinterpret_cast<const std::uint8_t*>(&marker);
        return {begin, begin + sizeof(marker)};
    }

    static bool MarkerDeviceBinding(const nthcrypto::Key& key, nthcrypto::Hmac& binding) {
        const std::string serial = g_physicalTarget ? NormalizeSerialForComparison(g_physicalTarget->serial) : "";
        const std::string context = "NothingThere tripwire device v1/" + serial;
        return nthcrypto::ComputeHmac(key, nthmem::Bytes(context.begin(), context.end()), binding);
    }

    bool PersistMarker(const nthtripwire::Marker& marker) {
        for (const auto sector : nthtripwire::MarkerSectors(image_.SectorCount())) {
            if (!image_.Write(sector, reinterpret_cast<const std::uint8_t*>(&marker)) || !image_.Flush()) return false;
            nthtripwire::Marker check{};
            if (!image_.Read(sector, reinterpret_cast<std::uint8_t*>(&check)) ||
                std::memcmp(&marker, &check, sizeof(marker)) != 0) return false;
        }
        return true;
    }

public:

    bool Mkdir(const std::string& rawPath) {
        const auto path = NormalizePath(rawPath);
        if (!path) return BadPath();
        if (nodes_.count(*path)) {
            std::cerr << "Path already exists.\n";
            return false;
        }
        if (!DirectoryExists(ParentPath(*path))) return false;
        auto updated = nodes_;
        updated[*path] = Node{true, 0, 0, 0, Now(), {}};
        return Commit(std::move(updated), {});
    }

    bool Put(const std::string& source, const std::string& rawPath) {
        return PutMany({{source, rawPath}});
    }

    bool GenerateTripwire(const std::string& rawPath) {
        if (!image_.IsPhysical() || !encrypted_) {
            std::cerr << "Tripwire creation requires an open encrypted physical vault.\n";
            return false;
        }
        const auto path = NormalizePath(rawPath);
        if (!path) return BadPath();
        if (nodes_.count(*path)) {
            std::cerr << "The bait file name is already in use. Choose another name.\n";
            return false;
        }
        if (!DirectoryExists(ParentPath(*path))) return false;
        constexpr std::uint32_t minimumBytes = 1024, maximumBytes = 16 * 1024;
        const auto available = std::min<std::uint64_t>(maximumBytes, FreeSectors(FreeExtents()) * kSectorSize);
        if (available < minimumBytes) return NoSpace();
        const auto span = static_cast<std::uint32_t>(available) - minimumBytes + 1;
        const auto limit = UINT32_MAX - UINT32_MAX % span;
        std::uint32_t sample{};
        do {
            if (!nthcrypto::Random(&sample, sizeof(sample))) return false;
        } while (sample >= limit);
        const auto size = minimumBytes + sample % span;
        nthmem::Bytes entropy(size), content(size);
        if (!nthcrypto::Random(entropy.data(), entropy.size())) return false;
        constexpr std::array<std::string_view, 8> sentences{
            "Review the current notes before the next meeting.\r\n",
            "The working copy contains the latest revisions.\r\n",
            "Confirm the dates and descriptions in the final draft.\r\n",
            "Keep related items together for the next review.\r\n",
            "The remaining details will be updated after discussion.\r\n",
            "Check that each section includes the required information.\r\n",
            "The reference material is arranged in the same order.\r\n",
            "Record any outstanding questions for follow-up.\r\n\r\n"};
        constexpr std::string_view heading = "Notes\r\n\r\n";
        std::copy(heading.begin(), heading.end(), content.begin());
        std::size_t offset = heading.size(), choice = 0;
        while (offset < content.size()) {
            const auto sentence = sentences[entropy[choice++] % sentences.size()];
            const auto bytes = std::min(sentence.size(), content.size() - offset);
            std::copy_n(sentence.begin(), bytes, content.begin() + offset);
            offset += bytes;
        }
        content[size - 2] = '\r'; content[size - 1] = '\n';
        auto updated = nodes_;
        auto& node = updated[*path];
        node = Node{false, 0, size, Crc32(content.data(), content.size()), Now(), {}};
        node.tripwire = true;
        if (super_.version == kEncryptedVersion && !EncryptFileData(node, content)) return false;
        if (!Commit(std::move(updated), {{*path, std::move(content)}})) return false;
        std::cout << "Generated tripwire: " << size << " bytes at " << *path << "\n";
        return true;
    }

    bool IsDestructiveTripwire(const std::string& rawPath) const {
        const auto path = NormalizePath(rawPath);
        if (!image_.IsPhysical() || !path) return false;
        const auto found = nodes_.find(*path);
        return found != nodes_.end() && found->second.tripwire;
    }

    bool ExportTriggersTripwire() const {
        return image_.IsPhysical() && std::any_of(nodes_.begin(), nodes_.end(),
            [](const auto& entry) { return entry.second.tripwire; });
    }

    bool PutMany(const std::vector<std::pair<std::string, std::string>>& files, bool createTripwire = false,
                 unsigned tripwireMinutes = 0) {
        if (files.empty() || writeFailed_) return false;
        struct PendingPut {
            std::string path;
            std::ifstream input;
            std::size_t size{};
            nthmem::Bytes data;
        };
        std::vector<PendingPut> pending;
        std::set<std::string> destinations;
        auto remaining = FreeSectors(FreeExtents());
        // Validate the whole batch and its copy-on-write data before any writes.
        for (const auto& file : files) {
            const auto path = NormalizePath(file.second);
            if (!path) return BadPath();
            if (!DirectoryExists(ParentPath(*path))) return false;
            if (createTripwire && nodes_.count(*path)) {
                std::cerr << "The bait file name is already in use. Choose another name.\n";
                return false;
            }
            if (!destinations.insert(*path).second || (nodes_.count(*path) && nodes_[*path].directory)) {
                std::cerr << "The destination name is duplicated or belongs to a folder. No files imported.\n";
                return false;
            }
            PendingPut item;
            item.path = *path;
            item.input.rdbuf()->pubsetbuf(nullptr, 0);
            item.input.open(file.first, std::ios::binary | std::ios::ate);
            if (!item.input) {
                std::cerr << "Cannot open source file. No files imported.\n";
                return false;
            }
            const auto length = item.input.tellg();
            if (length < 0 || static_cast<std::uint64_t>(length) > std::numeric_limits<std::size_t>::max()) {
                std::cerr << "Source file is too large. No files imported.\n";
                return false;
            }
            const auto sectors = DataSectors(static_cast<std::uint64_t>(length));
            if (sectors > remaining) {
                std::cerr << "Insufficient free space to stage the complete import safely; no files imported.\n";
                return false;
            }
            remaining -= sectors;
            item.size = static_cast<std::size_t>(length);
            pending.push_back(std::move(item));
        }
        // Read every source before starting any writes, so an unreadable later
        // source cannot leave only the earlier files imported.
        for (auto& item : pending) {
            item.data.resize(item.size);
            item.input.seekg(0);
            if (!item.input || (!item.data.empty() && !item.input.read(
                reinterpret_cast<char*>(item.data.data()), static_cast<std::streamsize>(item.size)))) {
                std::cerr << "Could not read the complete source file. No files imported.\n";
                return false;
            }
        }
        auto updated = nodes_;
        std::map<std::string, nthmem::Bytes> data;
        for (auto& item : pending) {
            updated[item.path] = Node{false, 0, static_cast<std::uint64_t>(item.size),
                                     Crc32(item.data.data(), item.size), Now(), {}};
            const auto original = nodes_.find(item.path);
            updated[item.path].tripwire = createTripwire || (original != nodes_.end() && original->second.tripwire);
            updated[item.path].tripwireMinutes = createTripwire ? tripwireMinutes :
                original == nodes_.end() ? 0 : original->second.tripwireMinutes;
            if (super_.version == kEncryptedVersion &&
                !EncryptFileData(updated[item.path], item.data)) {
                std::cerr << "Could not encrypt imported file. No files imported.\n";
                return false;
            }
            data.emplace(item.path, std::move(item.data));
        }
        if (!Commit(std::move(updated), data)) return false;
        for (const auto& item : pending) {
            std::cout << "Stored " << item.size << " bytes at " << item.path << "\n";
        }
        return true;
    }

    bool Get(const std::string& rawPath, const std::string& output) {
        const auto path = NormalizePath(rawPath);
        if (!path) return BadPath();
        const auto found = nodes_.find(*path);
        if (found == nodes_.end() || found->second.directory) {
            std::cerr << "File does not exist.\n";
            return false;
        }
        nthmem::Bytes data;
        if (!ReadNodeData(found->second, data, true)) return false;
        std::ofstream stream;
        stream.rdbuf()->pubsetbuf(nullptr, 0);
        stream.open(output, std::ios::binary | std::ios::trunc);
        if (!stream || (!data.empty() &&
                        !stream.write(reinterpret_cast<const char*>(data.data()),
                                      static_cast<std::streamsize>(data.size())))) {
            std::cerr << "Could not write output file.\n";
            return false;
        }
        std::cout << "Exported " << data.size() << " bytes from " << *path << "\n";
        return true;
    }

    bool ExportStream(HANDLE output) {
        // A private, framed stream consumed by export_zip.ps1. The source stays
        // exclusively open for the whole snapshot; no filesystem writes occur.
        const auto write = [&](const void* data, std::size_t size) {
            const auto* bytes = static_cast<const std::uint8_t*>(data);
            while (size) {
                const auto count = static_cast<DWORD>(std::min<std::size_t>(size, 65536));
                DWORD written = 0;
                if (!WriteFile(output, bytes, count, &written, nullptr) || written == 0) return false;
                bytes += written;
                size -= written;
            }
            return true;
        };
        const std::array<char, 8> magic{'N','T','H','Z','I','P','1','\0'};
        const auto count = static_cast<std::uint64_t>(nodes_.size());
        if (!write(magic.data(), magic.size()) || !write(&count, sizeof(count))) return false;
        for (const auto& item : nodes_) {
            const auto normalized = NormalizePath(item.first);
            if (!normalized || *normalized != item.first) return BadPath();
            nthmem::Bytes data;
            if (!item.second.directory && !ReadNodeData(item.second, data, true)) {
                std::cerr << "ZIP export stopped: file integrity check failed for " << item.first << "\n";
                return false;
            }
            auto name = item.first.substr(1);
            if (item.second.directory) name += '/';
            const auto nameSize = static_cast<std::uint32_t>(name.size());
            const std::uint32_t directory = item.second.directory ? 1 : 0;
            const auto dataSize = static_cast<std::uint64_t>(data.size());
            const auto timestamp = item.second.timestamp;
            if (!write(&nameSize, sizeof(nameSize)) || !write(&directory, sizeof(directory)) ||
                !write(&dataSize, sizeof(dataSize)) || !write(&timestamp, sizeof(timestamp)) ||
                !write(name.data(), name.size()) || !write(data.data(), data.size())) return false;
        }
        const std::array<char, 8> done{'N','T','H','D','O','N','E','\0'};
        return write(done.data(), done.size());
    }

    bool ShowText(const std::string& rawPath, bool forEditor = false) {
        const auto path = NormalizePath(rawPath);
        if (!path) return BadPath();
        const auto found = nodes_.find(*path);
        if (found == nodes_.end() || found->second.directory) {
            std::cerr << "File does not exist.\n";
            return false;
        }
        if (found->second.dataSize > kMaxTextBytes) {
            std::cerr << "This text file exceeds the 1 MiB editor limit. Use Export copy.\n";
            return false;
        }
        nthmem::Bytes data;
        if (!ReadNodeData(found->second, data, true)) return false;
        if (std::find(data.begin(), data.end(), static_cast<std::uint8_t>(0)) !=
            data.end()) {
            std::cerr << "The selected file contains NUL bytes and is not treated as text. "
                         "Export it instead.\n";
            return false;
        }
        if (forEditor) {
            std::cout.flush();
            if (_setmode(_fileno(stdout), _O_BINARY) == -1) return false;
            std::cout << "\nNTH_EDIT_TEXT " << found->second.dataCrc32 << " " << data.size() << "\n";
            if (!data.empty()) std::cout.write(reinterpret_cast<const char*>(data.data()), data.size());
            return static_cast<bool>(std::cout.flush());
        }
        std::cout << "TEXT PREVIEW: " << *path << " (" << data.size()
                  << " bytes; CRC-32 verified)\n"
                  << "--------------------\n";
        if (!data.empty()) {
            std::cout.write(reinterpret_cast<const char*>(data.data()),
                            static_cast<std::streamsize>(data.size()));
        }
        if (data.empty() || data.back() != '\n') std::cout << "\n";
        std::cout << "--------------------\nEND TEXT PREVIEW\n";
        return true;
    }

    bool SaveText(const std::string& rawPath, const std::string& originalCrc,
                  const nthmem::Bytes& data) {
        const auto path = NormalizePath(rawPath);
        if (!path) return BadPath();
        const auto found = nodes_.find(*path);
        if (found == nodes_.end() || found->second.directory ||
            originalCrc != std::to_string(found->second.dataCrc32) || found->second.dataSize > kMaxTextBytes) {
            std::cerr << "The original file changed. Reopen it before saving.\n";
            return false;
        }
        nthmem::Bytes original;
        if (!ReadNodeData(found->second, original, true)) return false;
        auto updated = nodes_;
        updated[*path] = Node{false, 0, data.size(), Crc32(data.data(), data.size()), Now(), {}};
        updated[*path].tripwire = found->second.tripwire;
        updated[*path].tripwireMinutes = found->second.tripwireMinutes;
        auto stored = data;
        if (super_.version == kEncryptedVersion && !EncryptFileData(updated[*path], stored)) {
            std::cerr << "Could not encrypt the edited file.\n";
            return false;
        }
        return Commit(std::move(updated), {{*path, std::move(stored)}});
    }

    bool Delete(const std::string& rawPath) {
        const auto path = NormalizePath(rawPath);
        if (!path) return BadPath();
        const auto found = nodes_.find(*path);
        if (found == nodes_.end()) {
            std::cerr << "Path does not exist.\n";
            return false;
        }
        if (found->second.directory) {
            const std::string prefix = *path + "/";
            for (const auto& item : nodes_) {
                if (item.first.rfind(prefix, 0) == 0) {
                    std::cerr << "Folder is not empty.\n";
                    return false;
                }
            }
        }
        auto updated = nodes_;
        updated.erase(*path);
        if (!Commit(std::move(updated), {})) return false;
        std::cout << "Deleted " << *path << "\n";
        return true;
    }

    bool Rename(const std::string& rawOld, const std::string& rawNew) {
        const auto oldPath = NormalizePath(rawOld);
        const auto newPath = NormalizePath(rawNew);
        if (!oldPath || !newPath) return BadPath();
        const auto found = nodes_.find(*oldPath);
        if (found == nodes_.end() || nodes_.count(*newPath)) {
            std::cerr << "Source is missing or destination already exists.\n";
            return false;
        }
        if (!DirectoryExists(ParentPath(*newPath))) return false;
        if (newPath->rfind(*oldPath + "/", 0) == 0) return BadPath();
        auto updated = nodes_;
        for (const auto& entry : nodes_) {
            if (entry.first != *oldPath && entry.first.rfind(*oldPath + "/", 0) != 0) continue;
            const auto target = *newPath + entry.first.substr(oldPath->size());
            if (nodes_.count(target)) return BadPath();
            updated.erase(entry.first);
            updated.emplace(target, entry.second);
        }
        if (!Commit(std::move(updated), {})) return false;
        std::cout << "Renamed " << *oldPath << " to " << *newPath << "\n";
        return true;
    }

    void List() const {
        std::cout << "TYPE  SIZE        PATH\n";
        for (const auto& item : nodes_) {
            std::cout << (item.second.directory ? "DIR " : "FILE") << "  "
                      << std::setw(10) << (item.second.directory ? 0 : item.second.dataSize)
                      << "  " << item.first << "\n";
        }
        const auto free = FreeSectors(FreeExtents());
        std::cout << "\nStorage space: " << (super_.totalSectors - free) << "/" << super_.totalSectors
                  << " sectors allocated, " << free << " sectors free (" << free * kSectorSize << " bytes).\n";
        if (super_.version == kLegacyVersion)
            std::cout << "Legacy append store: upgrades to reusable allocation on the next successful edit.\n";
        else
            std::cout << "Metadata reserve: " << metadataSectors_.size()
                      << " free sector(s); safe replacements also need space for the new data before the old data is released.\n";
    }

    bool Verify() {
        std::size_t checked = 0;
        for (const auto& item : nodes_) {
            if (item.second.directory) continue;
            nthmem::Bytes data;
            if (!ReadNodeData(item.second, data, true)) {
                std::cerr << "Verification failed for " << item.first << "\n";
                return false;
            }
            ++checked;
        }
        if (super_.version == kEncryptedVersion) {
            std::cout << "VERIFY PASS - metadata HMAC, allocation bounds, AES-256-GCM tags, and CRC-32 checked for "
                      << checked << " live file(s).\n";
        } else {
            std::cout << "VERIFY PASS - filesystem metadata, allocation bounds, and CRC-32 checked for "
                      << checked << " live file(s).\n";
        }
        return true;
    }

private:
    static std::int64_t Now() {
        return std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }

    bool BadPath() {
        std::cerr << "Invalid store path. Use /name or /directory/name; '..' is refused.\n";
        return false;
    }

    bool DirectoryExists(const std::string& path) {
        if (path == "/") return true;
        const auto found = nodes_.find(path);
        if (found == nodes_.end() || !found->second.directory) {
            std::cerr << "Parent folder does not exist: " << path << "\n";
            return false;
        }
        return true;
    }

    using Nodes = std::map<std::string, Node>;

    static CryptoHeader ReadCryptoHeader(const Superblock& value) {
        CryptoHeader header{};
        std::memcpy(&header, value.reserved + sizeof(value.reserved) - sizeof(header), sizeof(header));
        return header;
    }

    static void WriteCryptoHeader(Superblock& value, const CryptoHeader& header) {
        std::memcpy(value.reserved + sizeof(value.reserved) - sizeof(header), &header, sizeof(header));
    }

    static nthmem::Bytes PasswordCheckAad() {
        constexpr char text[] = "NTHFS3-PASSWORD-CHECK-v1";
        return {text, text + sizeof(text) - 1};
    }

    static nthmem::Bytes FileAad(const Node& node) {
        constexpr char text[] = "NTHFS3-FILE-v1";
        nthmem::Bytes bytes(text, text + sizeof(text) - 1);
        Pack(bytes, node.dataSize);
        Pack(bytes, node.dataCrc32);
        return bytes;
    }

    static nthmem::Bytes MetadataAuthenticatedBytes(
        const Superblock& value, const nthmem::Bytes& snapshot) {
        constexpr char text[] = "NTHFS3-METADATA-v1";
        nthmem::Bytes bytes(text, text + sizeof(text) - 1);
        Pack(bytes, value.totalSectors);
        Pack(bytes, value.nextSequence);
        bytes.insert(bytes.end(), snapshot.begin(), snapshot.end());
        return bytes;
    }

    bool InitialiseEncryption(Superblock& value) {
        if (g_storePassword.size() < 12 || g_storePassword.size() > 1024) {
            std::cerr << "The vault password must contain at least 12 UTF-8 bytes.\n";
            return false;
        }
        CryptoHeader header{};
        std::memcpy(header.magic, "NTHENC3", 7);
        header.pbkdf2Iterations = nthcrypto::kDefaultPbkdf2Iterations;
        nthcrypto::Salt salt{};
        nthcrypto::Nonce nonce{};
        if (!nthcrypto::Random(salt.data(), salt.size()) ||
            !nthcrypto::Random(nonce.data(), nonce.size()) ||
            !nthcrypto::DeriveKey(g_storePassword, salt, header.pbkdf2Iterations, encryptionKey_)) {
            std::cerr << "Could not initialise Windows cryptography.\n";
            return false;
        }
        std::memcpy(header.salt, salt.data(), salt.size());
        std::memcpy(header.verifierNonce, nonce.data(), nonce.size());
        nthmem::Bytes empty, ignored;
        nthcrypto::Tag tag{};
        if (!nthcrypto::Encrypt(encryptionKey_, nonce, empty, PasswordCheckAad(), ignored, tag)) {
            std::cerr << "Could not create the password verifier.\n";
            nthcrypto::Wipe(encryptionKey_);
            return false;
        }
        std::memcpy(header.verifierTag, tag.data(), tag.size());
        WriteCryptoHeader(value, header);
        encrypted_ = true;
        return true;
    }

    bool UnlockEncryption(const Superblock& value, bool& tagMismatch) {
        const auto header = ReadCryptoHeader(value);
        if (std::memcmp(header.magic, "NTHENC3", 7) != 0 ||
            header.pbkdf2Iterations < 100000 || header.pbkdf2Iterations > 10000000) return false;
        nthcrypto::Salt salt{};
        nthcrypto::Nonce nonce{};
        nthcrypto::Tag tag{};
        std::memcpy(salt.data(), header.salt, salt.size());
        std::memcpy(nonce.data(), header.verifierNonce, nonce.size());
        std::memcpy(tag.data(), header.verifierTag, tag.size());
        nthcrypto::Key candidate{};
        nthmem::ScopedWipe wipeCandidate(candidate);
        if (!nthcrypto::DeriveKey(g_storePassword, salt, header.pbkdf2Iterations, candidate)) return false;
        nthmem::Bytes empty, ignored;
        if (!nthcrypto::Decrypt(candidate, nonce, empty, PasswordCheckAad(), tag, ignored, &tagMismatch)) return false;
        encryptionKey_ = candidate;
        encrypted_ = true;
        return true;
    }

    bool EncryptFileData(Node& node, nthmem::Bytes& data) {
        if (!encrypted_ || !nthcrypto::Random(node.nonce.data(), node.nonce.size())) return false;
        nthmem::Bytes cipher;
        if (!nthcrypto::Encrypt(encryptionKey_, node.nonce, data, FileAad(node), cipher, node.tag))
            return false;
        nthcrypto::Wipe(data);
        data = std::move(cipher);
        return true;
    }

    nthmem::Bytes Serialize(const Nodes& nodes) const {
        nthmem::Bytes bytes;
        Pack(bytes, static_cast<std::uint64_t>(nodes.size()));
        for (const auto& entry : nodes) {
            const auto& node = entry.second;
            const std::uint32_t flags = node.directory ? kDirectoryEntry :
                node.tripwire ? kTripwireEntry | (node.tripwireMinutes << 2) : 0;
            Pack(bytes, flags);
            Pack(bytes, static_cast<std::uint32_t>(entry.first.size()));
            Pack(bytes, node.dataSize); Pack(bytes, node.timestamp); Pack(bytes, node.dataCrc32);
            Pack(bytes, static_cast<std::uint32_t>(node.extents.size()));
            bytes.insert(bytes.end(), entry.first.begin(), entry.first.end());
            for (const auto& extent : node.extents) { Pack(bytes, extent.start); Pack(bytes, extent.count); }
            if (super_.version == kEncryptedVersion) {
                bytes.insert(bytes.end(), node.nonce.begin(), node.nonce.end());
                bytes.insert(bytes.end(), node.tag.begin(), node.tag.end());
            }
        }
        return bytes;
    }

    bool SetSnapshotRoot(Superblock& value, const nthmem::Bytes& bytes,
                         const std::vector<std::uint64_t>& sectors) {
        const auto crypto = value.version == kEncryptedVersion ?
            std::optional<CryptoHeader>(ReadCryptoHeader(value)) : std::nullopt;
        std::memset(value.reserved, 0, sizeof(value.reserved));
        SnapshotRoot root{};
        std::memcpy(root.magic, "NTHMAP2", 8);
        root.bytes = bytes.size(); root.crc32 = Crc32(bytes.data(), bytes.size());
        root.firstSector = sectors.empty() ? 0 : sectors.front();
        std::memcpy(value.reserved, &root, sizeof(root));
        if (sectors.empty()) std::memcpy(value.reserved + sizeof(root), bytes.data(), bytes.size());
        if (crypto) {
            auto updated = *crypto;
            nthcrypto::Hmac hmac{};
            if (!nthcrypto::ComputeHmac(encryptionKey_, MetadataAuthenticatedBytes(value, bytes), hmac))
                return false;
            std::memcpy(updated.metadataHmac, hmac.data(), hmac.size());
            WriteCryptoHeader(value, updated);
        }
        return true;
    }

    bool LoadSnapshot() {
        SnapshotRoot root{};
        std::memcpy(&root, super_.reserved, sizeof(root));
        if (std::memcmp(root.magic, "NTHMAP2", 8) != 0 || root.reserved ||
            root.bytes < sizeof(std::uint64_t) || root.bytes > std::numeric_limits<std::size_t>::max() ||
            root.bytes > (super_.totalSectors - 2) * kMetadataPayload) return false;
        nthmem::Bytes bytes;
        if (!root.firstSector) {
            const auto inlineLimit = super_.version == kEncryptedVersion ?
                kEncryptedInlineSnapshotBytes : kInlineSnapshotBytes;
            if (root.bytes > inlineLimit) return false;
            bytes.assign(super_.reserved + sizeof(root), super_.reserved + sizeof(root) + root.bytes);
        } else {
            auto sector = root.firstSector;
            auto remaining = root.bytes;
            std::set<std::uint64_t> visited;
            while (remaining) {
                if (sector < 2 || sector >= super_.totalSectors || !visited.insert(sector).second) return false;
                std::array<std::uint8_t, kSectorSize> block{};
                if (!image_.Read(sector, block.data())) return false;
                metadataSectors_.push_back(sector);
                std::memcpy(&sector, block.data(), sizeof(sector));
                const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, kMetadataPayload));
                bytes.insert(bytes.end(), block.begin() + sizeof(sector), block.begin() + sizeof(sector) + count);
                remaining -= count;
            }
            if (sector != 0) return false;
        }
        if (Crc32(bytes.data(), bytes.size()) != root.crc32) {
            std::cerr << "Filesystem metadata CRC mismatch.\n";
            return false;
        }
        if (super_.version == kEncryptedVersion) {
            const auto header = ReadCryptoHeader(super_);
            nthcrypto::Hmac calculated{};
            if (!nthcrypto::ComputeHmac(encryptionKey_, MetadataAuthenticatedBytes(super_, bytes), calculated) ||
                !nthcrypto::ConstantTimeEqual(calculated.data(), header.metadataHmac, calculated.size())) {
                std::cerr << "Encrypted filesystem metadata authentication failed.\n";
                return false;
            }
        }
        std::size_t position{};
        std::uint64_t count{};
        if (!Unpack(bytes, position, count) || count > bytes.size() / 32) return false;
        for (std::uint64_t index = 0; index < count; ++index) {
            Node node{};
            std::uint32_t flags{}, pathSize{}, extents{};
            if (!Unpack(bytes, position, flags) || !Unpack(bytes, position, pathSize) ||
                !Unpack(bytes, position, node.dataSize) || !Unpack(bytes, position, node.timestamp) ||
                !Unpack(bytes, position, node.dataCrc32) || !Unpack(bytes, position, extents) ||
                pathSize < 2 || pathSize > kSectorSize - sizeof(RecordHeader) || pathSize > bytes.size() - position) return false;
            std::string path(reinterpret_cast<const char*>(bytes.data() + position), pathSize);
            position += pathSize;
            if (extents > (bytes.size() - position) / 16) return false;
            node.directory = flags == kDirectoryEntry;
            node.tripwire = (flags & 3) == kTripwireEntry;
            node.tripwireMinutes = flags >> 2;
            if ((!node.tripwire && flags > kDirectoryEntry) || node.tripwireMinutes > kMaxTripwireMinutes ||
                (node.tripwireMinutes && super_.version != kEncryptedVersion)) return false;
            for (std::uint32_t extent = 0; extent < extents; ++extent) {
                Extent range{};
                if (!Unpack(bytes, position, range.start) || !Unpack(bytes, position, range.count)) return false;
                node.extents.push_back(range);
            }
            if (super_.version == kEncryptedVersion) {
                if (node.nonce.size() + node.tag.size() > bytes.size() - position) return false;
                std::memcpy(node.nonce.data(), bytes.data() + position, node.nonce.size());
                position += node.nonce.size();
                std::memcpy(node.tag.data(), bytes.data() + position, node.tag.size());
                position += node.tag.size();
            }
            node.dataSector = node.extents.empty() ? 0 : node.extents.front().start;
            if (!nodes_.emplace(std::move(path), std::move(node)).second) return false;
        }
        return position == bytes.size();
    }

    bool ValidateNodes(const Nodes& nodes, const std::vector<std::uint64_t>& metadata) const {
        std::vector<Extent> ranges{{0, 2}};
        for (const auto sector : metadata) ranges.push_back({sector, 1});
        for (const auto& entry : nodes) {
            const auto path = NormalizePath(entry.first);
            if (!path || *path != entry.first) return false;
            const auto parent = ParentPath(entry.first);
            const auto found = nodes.find(parent);
            if (parent != "/" && (found == nodes.end() || !found->second.directory)) return false;
            const auto& node = entry.second;
            if (node.directory && (node.dataSize || node.dataCrc32 || !node.extents.empty())) return false;
            std::uint64_t sectors{};
            for (const auto& extent : node.extents) {
                if (extent.start < 2 || extent.start >= super_.totalSectors || !extent.count ||
                    extent.count > super_.totalSectors - extent.start ||
                    extent.count > super_.totalSectors - sectors) return false;
                sectors += extent.count;
                ranges.push_back(extent);
            }
            if (sectors != DataSectors(node.dataSize) || (!node.dataSize && node.dataCrc32)) return false;
        }
        std::sort(ranges.begin(), ranges.end(), [](auto a, auto b) { return a.start < b.start; });
        std::uint64_t end{};
        for (const auto& range : ranges) {
            if (!range.count || range.start < end || range.start >= super_.totalSectors ||
                range.count > super_.totalSectors - range.start) return false;
            end = range.start + range.count;
        }
        return true;
    }

    std::vector<Extent> FreeExtents() const {
        std::vector<Extent> used{{0, 2}};
        if (super_.version == kLegacyVersion) {
            // Until the new root commits, the complete legacy journal must survive.
            if (super_.nextFreeSector > 2) used.push_back({2, super_.nextFreeSector - 2});
        } else {
            for (const auto& entry : nodes_)
                used.insert(used.end(), entry.second.extents.begin(), entry.second.extents.end());
            for (const auto sector : metadataSectors_) used.push_back({sector, 1});
        }
        std::sort(used.begin(), used.end(), [](auto a, auto b) { return a.start < b.start; });
        std::vector<Extent> free;
        std::uint64_t end{};
        for (const auto& extent : used) {
            if (extent.start > end) free.push_back({end, extent.start - end});
            end = std::max(end, extent.start + extent.count);
        }
        if (end < super_.totalSectors) free.push_back({end, super_.totalSectors - end});
        return free;
    }

    static std::uint64_t FreeSectors(const std::vector<Extent>& free) {
        std::uint64_t count{};
        for (const auto& extent : free) count += extent.count;
        return count;
    }

    static bool Allocate(std::vector<Extent>& free, std::uint64_t count, std::vector<Extent>& allocated) {
        for (auto& extent : free) {
            const auto take = std::min(count, extent.count);
            if (take) allocated.push_back({extent.start, take});
            extent.start += take; extent.count -= take; count -= take;
            if (!count) return true;
        }
        return count == 0;
    }

    bool WriteFailure() {
        writeFailed_ = true;
        std::cerr << "NTH_STORE_REOPEN_REQUIRED\n";
        std::cerr << "Storage write interrupted. Reopen the store to determine the committed state before retrying.\n";
        return false;
    }

    bool NoSpace() const {
        std::cerr << "Insufficient free space for safe data staging and metadata reserve. No changes committed.\n";
        if (super_.version == kLegacyVersion)
            std::cerr << "A full legacy journal may need an export/backup and rebuild before it can upgrade.\n";
        return false;
    }

    bool Commit(Nodes updated, const std::map<std::string, nthmem::Bytes>& data) {
        if (writeFailed_ || super_.nextSequence == std::numeric_limits<std::uint64_t>::max()) return false;
        auto free = FreeExtents();
        for (const auto& item : data) {
            auto& node = updated.at(item.first);
            if (!Allocate(free, DataSectors(node.dataSize), node.extents)) return NoSpace();
            node.dataSector = node.extents.empty() ? 0 : node.extents.front().start;
        }
        const auto snapshot = Serialize(updated);
        const auto inlineLimit = super_.version == kEncryptedVersion ?
            kEncryptedInlineSnapshotBytes : kInlineSnapshotBytes;
        const auto metadataCount = snapshot.size() <= inlineLimit ? 0 :
            snapshot.size() / kMetadataPayload + (snapshot.size() % kMetadataPayload != 0);
        std::vector<Extent> metadataRanges;
        if (!Allocate(free, metadataCount, metadataRanges)) return NoSpace();
        std::vector<std::uint64_t> metadata;
        for (const auto& extent : metadataRanges)
            for (std::uint64_t index = 0; index < extent.count; ++index) metadata.push_back(extent.start + index);
        if (!ValidateNodes(updated, metadata)) return BadPath();
        std::uint64_t allocated = 2 + metadataCount;
        for (const auto& entry : updated)
            for (const auto& extent : entry.second.extents) allocated += extent.count;
        // Keep enough space for a subsequent metadata-only transaction (notably
        // deletion), even when file data fills all other allocatable sectors.
        if (allocated > super_.totalSectors || metadataCount > super_.totalSectors - allocated) return NoSpace();
        if (super_.version == kLegacyVersion) {
            for (const auto& entry : nodes_) {
                nthmem::Bytes check;
                if (!entry.second.directory && !ReadNodeData(entry.second, check, true)) return false;
            }
        }

        // Repair only stale/bad root slots first. Never overwrite the sole valid
        // root while synchronising after an interrupted previous commit.
        for (std::size_t slot = 0; slot < matchingRoots_.size(); ++slot) {
            if (!matchingRoots_[slot] && !WriteRoot(slot, super_)) return WriteFailure();
            matchingRoots_[slot] = true;
        }
        for (const auto& item : data) {
            std::size_t offset{};
            for (const auto& extent : updated.at(item.first).extents) {
                for (std::uint64_t index = 0; index < extent.count; ++index) {
                    std::array<std::uint8_t, kSectorSize> block{};
                    nthmem::ScopedWipe wipeBlock(block);
                    const auto count = std::min<std::size_t>(kSectorSize, item.second.size() - offset);
                    if (count) std::memcpy(block.data(), item.second.data() + offset, count);
                    if (!image_.Write(extent.start + index, block.data())) return WriteFailure();
                    offset += count;
                }
            }
        }
        if (!image_.Flush()) return WriteFailure();
        for (const auto& item : data) {
            nthmem::Bytes check;
            if (!ReadNodeData(updated.at(item.first), check, true)) return WriteFailure();
        }
        std::size_t offset{};
        for (std::size_t index = 0; index < metadata.size(); ++index) {
            std::array<std::uint8_t, kSectorSize> block{}, check{};
            const auto next = index + 1 == metadata.size() ? std::uint64_t{} : metadata[index + 1];
            std::memcpy(block.data(), &next, sizeof(next));
            const auto count = std::min<std::size_t>(kMetadataPayload, snapshot.size() - offset);
            std::memcpy(block.data() + sizeof(next), snapshot.data() + offset, count);
            if (!image_.Write(metadata[index], block.data()) || !image_.Read(metadata[index], check.data()) ||
                check != block) return WriteFailure();
            offset += count;
        }
        if (!image_.Flush()) return WriteFailure();
        auto next = super_;
        // A v1 journal upgrades to the reusable v2 layout. An encrypted v3
        // vault must remain v3 after every metadata-only or file transaction;
        // downgrading this marker would disable encryption on the next command.
        next.version = super_.version == kLegacyVersion ? kVersion : super_.version;
        next.nextFreeSector = 2; ++next.nextSequence;
        if (!SetSnapshotRoot(next, snapshot, metadata)) return WriteFailure();
        if (!WriteSuperblocks(next)) return WriteFailure();
        super_ = next; nodes_ = std::move(updated); metadataSectors_ = std::move(metadata);
        matchingRoots_ = {true, true};
        return true;
    }

    std::optional<Superblock> DecodeSuperblock(
        std::array<std::uint8_t, kSectorSize> sector) {
        Superblock value{};
        std::memcpy(&value, sector.data(), sizeof(value));
        const std::array<char, 8> magic{'N','T','H','F','S','1','\0','\0'};
        if (!std::equal(magic.begin(), magic.end(), value.magic) ||
            (value.version != kLegacyVersion && value.version != kVersion &&
             value.version != kEncryptedVersion) || value.sectorSize != kSectorSize) {
            return std::nullopt;
        }
        const auto stored = value.crc32;
        std::memset(sector.data() + offsetof(Superblock, crc32), 0,
                    sizeof(value.crc32));
        if (Crc32(sector.data(), sector.size()) != stored) return std::nullopt;
        return value;
    }

    bool WriteRoot(std::uint64_t slot, Superblock value) {
        std::array<std::uint8_t, kSectorSize> sector{};
        value.crc32 = 0;
        std::memcpy(sector.data(), &value, sizeof(value));
        value.crc32 = Crc32(sector.data(), sector.size());
        std::memcpy(sector.data(), &value, sizeof(value));
        std::array<std::uint8_t, kSectorSize> check{};
        return image_.Write(slot, sector.data()) && image_.Flush() &&
               image_.Read(slot, check.data()) && check == sector;
    }

    bool WriteSuperblocks(const Superblock& value) {
        return WriteRoot(1, value) && WriteRoot(0, value);
    }

    bool Scan() {
        nodes_.clear();
        std::uint64_t sector = kFirstRecordSector;
        std::uint64_t previousSequence = 0;
        while (sector < super_.nextFreeSector) {
            std::array<std::uint8_t, kSectorSize> headerSector{};
            if (!image_.Read(sector, headerSector.data())) return false;
            RecordHeader header{};
            std::memcpy(&header, headerSector.data(), sizeof(header));
            const std::array<char, 8> magic{'N','T','H','R','E','C','1','\0'};
            if (!std::equal(magic.begin(), magic.end(), header.magic) ||
                header.version != kLegacyVersion || header.pathSize == 0 ||
                header.pathSize > kSectorSize - sizeof(RecordHeader) ||
                header.sequence <= previousSequence) {
                std::cerr << "Invalid record header at sector " << sector << ".\n";
                return false;
            }
            const auto storedHeaderCrc = header.headerCrc32;
            std::memset(headerSector.data() + offsetof(RecordHeader, headerCrc32), 0,
                        sizeof(header.headerCrc32));
            if (Crc32(headerSector.data(), headerSector.size()) != storedHeaderCrc) {
                std::cerr << "Record header CRC mismatch at sector " << sector << ".\n";
                return false;
            }
            std::string path(
                reinterpret_cast<char*>(headerSector.data() + sizeof(RecordHeader)),
                header.pathSize);
            const auto normalized = NormalizePath(path);
            if (!normalized || *normalized != path) {
                std::cerr << "Invalid path in record at sector " << sector << ".\n";
                return false;
            }
            const auto dataSectors = DataSectors(header.dataSize);
            if (dataSectors > super_.nextFreeSector - sector - 1) {
                std::cerr << "Record data exceeds filesystem boundary.\n";
                return false;
            }
            const auto type = static_cast<RecordType>(header.type);
            if (type == RecordType::Put) {
                nodes_[path] = Node{false, sector + 1, header.dataSize,
                                    header.dataCrc32, header.timestamp, {}};
            } else if (type == RecordType::Mkdir) {
                if (header.dataSize != 0) return false;
                nodes_[path] = Node{true, 0, 0, 0, header.timestamp, {}};
            } else if (type == RecordType::Delete) {
                if (header.dataSize != 0) return false;
                nodes_.erase(path);
            } else if (type == RecordType::Rename) {
                Node payloadNode{false, sector + 1, header.dataSize,
                                 header.dataCrc32, header.timestamp, {}};
                nthmem::Bytes payload;
                if (!ReadNodeData(payloadNode, payload, true)) return false;
                const std::string newPath(payload.begin(), payload.end());
                const auto normalizedNew = NormalizePath(newPath);
                if (!normalizedNew || *normalizedNew != newPath ||
                    !nodes_.count(path) || nodes_.count(newPath)) return false;
                ApplyRename(path, newPath);
            } else {
                std::cerr << "Unknown record type at sector " << sector << ".\n";
                return false;
            }
            previousSequence = header.sequence;
            sector += 1 + dataSectors;
        }
        if (sector != super_.nextFreeSector) return false;
        for (auto& entry : nodes_)
            if (!entry.second.directory && entry.second.dataSize)
                entry.second.extents.push_back({entry.second.dataSector, DataSectors(entry.second.dataSize)});
        return true;
    }

    void ApplyRename(const std::string& oldPath, const std::string& newPath) {
        std::vector<std::pair<std::string, Node>> replacements;
        const std::string prefix = oldPath + "/";
        for (auto iterator = nodes_.begin(); iterator != nodes_.end();) {
            if (iterator->first == oldPath || iterator->first.rfind(prefix, 0) == 0) {
                const auto suffix = iterator->first.substr(oldPath.size());
                replacements.emplace_back(newPath + suffix, iterator->second);
                iterator = nodes_.erase(iterator);
            } else {
                ++iterator;
            }
        }
        for (auto& item : replacements) nodes_.insert(std::move(item));
    }

    bool ReadNodeData(const Node& node, nthmem::Bytes& data,
                      bool verifyCrc) {
        if (node.dataSize > std::numeric_limits<std::size_t>::max()) return false;
        auto extents = node.extents;
        // Legacy journal records (including rename payloads) are contiguous.
        if (extents.empty() && node.dataSize) extents.push_back({node.dataSector, DataSectors(node.dataSize)});
        data.resize(static_cast<std::size_t>(node.dataSize));
        std::size_t offset{};
        for (const auto& extent : extents) {
            if (extent.start < 2 || extent.start >= super_.totalSectors ||
                extent.count > super_.totalSectors - extent.start) return false;
            for (std::uint64_t index = 0; index < extent.count; ++index) {
                if (offset >= data.size()) return false;
                std::array<std::uint8_t, kSectorSize> sector{};
                nthmem::ScopedWipe wipeSector(sector);
                if (!image_.Read(extent.start + index, sector.data())) return false;
                const auto count = std::min<std::size_t>(kSectorSize, data.size() - offset);
                if (count) std::memcpy(data.data() + offset, sector.data(), count);
                offset += count;
            }
        }
        if (offset != data.size()) return false;
        if (super_.version == kEncryptedVersion) {
            nthmem::Bytes plain;
            if (!nthcrypto::Decrypt(encryptionKey_, node.nonce, data, FileAad(node), node.tag, plain)) {
                nthcrypto::Wipe(data);
                std::cerr << "Encrypted file authentication failed.\n";
                return false;
            }
            nthcrypto::Wipe(data);
            data = std::move(plain);
        }
        if (verifyCrc && Crc32(data.data(), data.size()) != node.dataCrc32) {
            std::cerr << "File data CRC mismatch.\n";
            return false;
        }
        return true;
    }

    SectorImage image_;
    Superblock super_{};
    std::map<std::string, Node> nodes_;
    std::vector<std::uint64_t> metadataSectors_;
    std::array<bool, 2> matchingRoots_{};
    bool writeFailed_{};
    bool encrypted_{};
    nthcrypto::Key encryptionKey_{};
};

void Usage(const char* executable) {
    std::cout << "NothingThere filesystem v0.9.2\n\n"
              << "Encrypted direct access: --password-stdin --disk N --size-mib M --serial SERIAL COMMAND [arguments]\n"
              << "Existing unencrypted vault access: --legacy-no-password --disk N --size-mib M --serial SERIAL COMMAND [arguments]\n"
              << "Destructive tripwire command: create-erase-tripwire /STORE/PATH (generated text, random 1-16 KiB)\n"
              << "Recovery command: erase-tripwire (physical target and vault password required)\n"
              << "Reading or exporting physical bait requests verified erasure of the complete vault.\n"
              << "Image usage:\n"
              << "  " << executable << " create IMAGE SIZE_MIB\n"
              << "  " << executable << " mkdir IMAGE /PATH\n"
              << "  " << executable << " put IMAGE SOURCE_FILE /STORE/PATH\n"
              << "  " << executable << " put-many IMAGE SOURCE_FILE /STORE/PATH [SOURCE_FILE /STORE/PATH ...]\n"
              << "  " << executable << " get IMAGE /STORE/PATH OUTPUT_FILE\n"
              << "  " << executable << " show IMAGE /STORE/PATH\n"
              << "  " << executable << " delete IMAGE /STORE/PATH\n"
              << "  " << executable << " rename IMAGE /OLD/PATH /NEW/PATH\n"
              << "  " << executable << " list IMAGE\n"
              << "  " << executable << " verify IMAGE\n";
}

} // namespace

#if !defined(NTH_STORE_TESTING) || defined(NTH_STORE_COMMAND_TESTING)
int main(int argc, char** argv) {
    nthcrypto::Wipe(g_storePassword);
    g_storePassword.clear();
    g_allowLegacyPhysicalAccess = false;
    g_allowLegacyCloseVerification = false;
    // Avoid CRT pipe buffers retaining copies of passwords and editor drafts.
    setvbuf(stdin, nullptr, _IONBF, 0);
    setvbuf(stdout, nullptr, _IONBF, 0);
    struct PasswordCleanup {
        ~PasswordCleanup() { nthcrypto::Wipe(g_storePassword); g_storePassword.clear(); }
    } passwordCleanup;

    std::vector<std::string> normalizedArguments;
    for (int index = 0; index < argc; ++index) normalizedArguments.emplace_back(argv[index]);
    bool passwordFromStdin = false;
    if (normalizedArguments.size() > 1 && normalizedArguments[1] == "--password-stdin") {
        passwordFromStdin = true;
        normalizedArguments.erase(normalizedArguments.begin() + 1);
    } else if (normalizedArguments.size() > 1 &&
               (normalizedArguments[1] == "--no-password" || normalizedArguments[1] == "--legacy-no-password")) {
        g_allowLegacyPhysicalAccess = true;
        normalizedArguments.erase(normalizedArguments.begin() + 1);
    }
    std::vector<char*> normalizedPointers;
    for (auto& value : normalizedArguments) normalizedPointers.push_back(value.data());
    argc = static_cast<int>(normalizedPointers.size());
    argv = normalizedPointers.data();

    if (passwordFromStdin) {
        if (_setmode(_fileno(stdin), _O_BINARY) == -1) return 1;
        std::string header;
        if (!std::getline(std::cin, header) || header.rfind("NTHPASS1 ", 0) != 0) {
            std::cerr << "Encrypted vault password input is missing or invalid.\n";
            return 1;
        }
        try {
            std::size_t consumed = 0;
            const auto length = std::stoul(header.substr(9), &consumed, 10);
            if (consumed != header.size() - 9 || length < 12 || length > 1024) throw std::out_of_range("password");
            g_storePassword.resize(length);
            if (!std::cin.read(reinterpret_cast<char*>(g_storePassword.data()), length)) {
                std::cerr << "Encrypted vault password input was incomplete.\n";
                return 1;
            }
        } catch (...) {
            std::cerr << "The vault password must contain between 12 and 1024 UTF-8 bytes.\n";
            return 1;
        }
    } else if (!g_allowLegacyPhysicalAccess) {
        DWORD required = GetEnvironmentVariableA("NTH_VAULT_PASSWORD", nullptr, 0);
        if (required > 1 && required <= 1025) {
            std::vector<char> secret(required);
            if (GetEnvironmentVariableA("NTH_VAULT_PASSWORD", secret.data(), required) == required - 1)
                g_storePassword.assign(secret.begin(), secret.end() - 1);
            SecureZeroMemory(secret.data(), secret.size());
            SetEnvironmentVariableA("NTH_VAULT_PASSWORD", nullptr);
        }
    }

    std::vector<std::string> rewritten;
    std::vector<char*> pointers;
    if (argc >= 8 && std::string(argv[1]) == "--disk") {
        try {
            if (std::string(argv[3]) != "--size-mib" || std::string(argv[5]) != "--serial") return 1;
            const std::string disk = argv[2], size = argv[4];
            if (disk.empty() || size.empty() || disk.find_first_not_of("0123456789") != std::string::npos ||
                size.find_first_not_of("0123456789") != std::string::npos) return 1;
            const auto number = std::stoul(disk);
            const auto mib = std::stoull(size);
            if (number > 63 || mib == 0 || mib > 131071 || std::string(argv[6]).empty()) return 1;
            g_physicalTarget = PhysicalStoreTarget{static_cast<unsigned>(number), mib, argv[6]};
            if (g_storePassword.empty() && !g_allowLegacyPhysicalAccess) {
                std::cerr << "Enter a vault password. Use --legacy-no-password only for existing unencrypted vaults.\n";
                return 1;
            }
            rewritten = {argv[0], argv[7], "physical HPA storage"};
            for (int i = 8; i < argc; ++i) rewritten.emplace_back(argv[i]);
            if (rewritten[1] == "create") {
                if (g_allowLegacyPhysicalAccess || g_storePassword.empty()) {
                    std::cerr << "New vault creation requires an encryption password. Blank access is only for existing unencrypted vaults.\n";
                    return 1;
                }
                rewritten.push_back(size);
            }
            if (rewritten[1] == "verify-for-close") {
                g_allowLegacyCloseVerification = true;
                rewritten[1] = "verify";
            }
            for (auto& value : rewritten) pointers.push_back(value.data());
            argc = static_cast<int>(pointers.size());
            argv = pointers.data();
        } catch (...) { std::cerr << "Invalid direct-access target.\n"; return 1; }
    }
    if (argc < 3) {
        Usage(argv[0]);
        return 1;
    }
    const std::string command = argv[1];
    constexpr std::array<std::string_view, 15> commands{"create", "erase-tripwire", "export-stream", "mkdir", "put",
        "create-erase-tripwire", "put-many", "get", "show", "edit-text", "save-text", "delete", "rename", "list", "verify"};
    if (std::find(commands.begin(), commands.end(), command) == commands.end()) {
        std::cerr << "Unknown command.\n";
        return 1;
    }
    if ((command == "create-erase-tripwire" || command == "erase-tripwire") && !g_physicalTarget) {
        std::cerr << "Tripwire commands require a physical vault target.\n";
        return 1;
    }
    // Read the whole draft before opening the target or emitting ATA diagnostics.
    // A short pipe write must never publish a truncated edit.
    nthmem::Bytes draft;
    if (command == "save-text") {
        if (argc != 6 || _setmode(_fileno(stdin), _O_BINARY) == -1) return 1;
        const std::string length = argv[5];
        if (length.empty() || length.size() > 7 || length.find_first_not_of("0123456789") != std::string::npos ||
            std::stoul(length) > kMaxTextBytes) return 1;
        draft.resize(std::stoul(length));
        if ((!draft.empty() && !std::cin.read(reinterpret_cast<char*>(draft.data()), draft.size())) ||
            std::cin.peek() != EOF || std::find(draft.begin(), draft.end(), 0) != draft.end()) {
            std::cerr << "Invalid or incomplete text editor input.\n";
            return 1;
        }
    }
    // ATA diagnostics use cout too. Keep them out of the binary export pipe.
    if (command == "export-stream") std::cout.rdbuf(std::cerr.rdbuf());
    Store store;
    if (command == "create" && argc == 4) {
        try {
            std::size_t consumed = 0;
            const auto size = std::stoull(argv[3], &consumed, 10);
            if (consumed != std::string(argv[3]).size()) throw std::out_of_range("size");
            return store.Create(argv[2], size) ? 0 : 2;
        } catch (...) {
            std::cerr << "Invalid size.\n";
            return 1;
        }
    }
    if (command == "erase-tripwire" && argc == 3 && g_physicalTarget)
        return store.ErasePendingTripwire(argv[2]) ? 0 : 3;
    if (!store.Open(argv[2])) return 2;
    bool tripwireTriggered = false;
    if (command == "export-stream" && argc == 3) tripwireTriggered = store.ExportTriggersTripwire();
    if (((command == "show" || command == "edit-text") && argc == 4) ||
        (command == "get" && argc == 5)) tripwireTriggered = store.IsDestructiveTripwire(argv[3]);
    if (tripwireTriggered) {
        if (!store.ArmTripwireErasure()) return 3;
        std::cerr << "NTH_TRIPWIRE_ERASE\n";
        return kTripwireEraseExitCode;
    }
    if (command == "export-stream" && argc == 3)
        return store.ExportStream(GetStdHandle(STD_OUTPUT_HANDLE)) ? 0 : 3;
    if (command == "mkdir" && argc == 4) return store.Mkdir(argv[3]) ? 0 : 3;
    if (command == "put" && argc == 5) return store.Put(argv[3], argv[4]) ? 0 : 3;
    if (command == "create-erase-tripwire" && argc == 4 && g_physicalTarget) {
        return store.GenerateTripwire(argv[3]) ? 0 : 3;
    }
    if (command == "put-many" && argc >= 5 && (argc - 3) % 2 == 0) {
        std::vector<std::pair<std::string, std::string>> files;
        for (int i = 3; i < argc; i += 2) files.emplace_back(argv[i], argv[i + 1]);
        return store.PutMany(files) ? 0 : 3;
    }
    if (command == "get" && argc == 5) return store.Get(argv[3], argv[4]) ? 0 : 3;
    if (command == "show" && argc == 4) return store.ShowText(argv[3]) ? 0 : 3;
    if (command == "edit-text" && argc == 4) return store.ShowText(argv[3], true) ? 0 : 3;
    if (command == "save-text") return store.SaveText(argv[3], argv[4], draft) ? 0 : 3;
    if (command == "delete" && argc == 4) return store.Delete(argv[3]) ? 0 : 3;
    if (command == "rename" && argc == 5) return store.Rename(argv[3], argv[4]) ? 0 : 3;
    if (command == "list" && argc == 3) {
        store.List();
        return 0;
    }
    if (command == "verify" && argc == 3) return store.Verify() ? 0 : 3;
    Usage(argv[0]);
    return 1;
}
#endif
