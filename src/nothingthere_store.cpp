#include "physical_store.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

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
constexpr std::uint32_t kVersion = 1;
constexpr std::uint64_t kFirstRecordSector = 2;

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
#pragma pack(pop)

static_assert(sizeof(Superblock) == kSectorSize, "superblock must occupy one sector");
static_assert(sizeof(RecordHeader) == 56, "record header layout changed");

enum class RecordType : std::uint32_t {
    Put = 1,
    Mkdir = 2,
    Delete = 3,
    Rename = 4,
};

struct Node {
    bool directory{};
    std::uint64_t dataSector{};
    std::uint64_t dataSize{};
    std::uint32_t dataCrc32{};
    std::int64_t timestamp{};
};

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
#ifdef NTH_STORE_TESTING
struct TestRegion { std::string path; std::uint64_t base, count; };
std::optional<TestRegion> g_testRegion;
#endif

class SectorImage {
public:
    ~SectorImage() {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    }

    bool Open(const std::string& path, bool create, std::uint64_t bytes = 0) {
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
                    if (std::memcmp(old.data(), "NTHFS1", 6) == 0) {
                        std::cerr << "An HPA filesystem already exists. Open its files or explicitly erase it first.\n";
                        return false;
                    }
                }
            }
            return true;
        }
        handle_ = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE,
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

    bool Read(std::uint64_t sector, std::uint8_t* buffer, std::uint32_t count = 1) {
        return Transfer(sector, buffer, count, false);
    }

    bool Write(std::uint64_t sector, const std::uint8_t* buffer,
               std::uint32_t count = 1) {
        return Transfer(sector, const_cast<std::uint8_t*>(buffer), count, true);
    }

    bool Flush() { return ataData_ ? AtaFlushCache(handle_) : FlushFileBuffers(handle_) != FALSE; }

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
                std::vector<std::uint8_t> check(static_cast<std::size_t>(bytes64));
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
            std::vector<std::uint8_t> check(static_cast<std::size_t>(bytes64));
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
        super_.version = kVersion;
        super_.sectorSize = kSectorSize;
        super_.totalSectors = image_.SectorCount();
        super_.nextFreeSector = kFirstRecordSector;
        super_.nextSequence = 1;
        if (!WriteSuperblocks()) return false;
        std::cout << "Created NothingThere filesystem image: " << imagePath << "\n"
                  << "  size: " << sizeMiB << " MiB\n"
                  << "  sectors: " << super_.totalSectors << "\n";
        return true;
    }

    bool Open(const std::string& imagePath) {
        if (!image_.Open(imagePath, false)) return false;
        std::array<std::uint8_t, kSectorSize> first{}, second{};
        if (!image_.Read(0, first.data()) || !image_.Read(1, second.data())) return false;
        const auto one = DecodeSuperblock(first);
        const auto two = DecodeSuperblock(second);
        if (!one && !two) {
            std::cerr << "No valid NothingThere superblock was found.\n";
            return false;
        }
        super_ = one && two
            ? (one->nextSequence >= two->nextSequence ? *one : *two)
            : (one ? *one : *two);
        if (super_.totalSectors != image_.SectorCount() ||
            super_.nextFreeSector < kFirstRecordSector ||
            super_.nextFreeSector > super_.totalSectors) {
            std::cerr << "Superblock bounds do not match the image.\n";
            return false;
        }
        return Scan();
    }

    bool Mkdir(const std::string& rawPath) {
        const auto path = NormalizePath(rawPath);
        if (!path) return BadPath();
        if (nodes_.count(*path)) {
            std::cerr << "Path already exists.\n";
            return false;
        }
        if (!DirectoryExists(ParentPath(*path))) return false;
        if (!Append(RecordType::Mkdir, *path, {})) return false;
        nodes_[*path] = Node{true, 0, 0, 0, Now()};
        return true;
    }

    bool Put(const std::string& source, const std::string& rawPath) {
        return PutMany({{source, rawPath}});
    }

    bool PutMany(const std::vector<std::pair<std::string, std::string>>& files) {
        if (files.empty() || super_.nextFreeSector > super_.totalSectors) return false;
        struct PendingPut {
            std::string path;
            std::ifstream input;
            std::size_t size{};
            std::vector<std::uint8_t> data;
        };
        std::vector<PendingPut> pending;
        std::set<std::string> destinations;
        auto remaining = super_.totalSectors - super_.nextFreeSector;
        // The store stays exclusively open throughout this preflight and import.
        // Include a header and sector padding for every file, even replacements.
        for (const auto& file : files) {
            const auto path = NormalizePath(file.second);
            if (!path) return BadPath();
            if (!DirectoryExists(ParentPath(*path))) return false;
            if (!destinations.insert(*path).second || (nodes_.count(*path) && nodes_[*path].directory)) {
                std::cerr << "Duplicate destination or a directory exists at the file path. No files imported.\n";
                return false;
            }
            PendingPut item;
            item.path = *path;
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
            const auto sectors = 1 + (static_cast<std::uint64_t>(length) + kSectorSize - 1) / kSectorSize;
            if (sectors > remaining) {
                std::cerr << "NothingThere store is full. The complete import does not fit; no files imported.\n";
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
        for (const auto& item : pending) {
            const auto sector = super_.nextFreeSector;
            if (!Append(RecordType::Put, item.path, item.data)) return false;
            nodes_[item.path] = Node{false, sector + 1, static_cast<std::uint64_t>(item.size),
                                    Crc32(item.data.data(), item.size), Now()};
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
        std::vector<std::uint8_t> data;
        if (!ReadNodeData(found->second, data, true)) return false;
        std::ofstream stream(output, std::ios::binary | std::ios::trunc);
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
            std::vector<std::uint8_t> data;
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

    bool ShowText(const std::string& rawPath) {
        const auto path = NormalizePath(rawPath);
        if (!path) return BadPath();
        const auto found = nodes_.find(*path);
        if (found == nodes_.end() || found->second.directory) {
            std::cerr << "File does not exist.\n";
            return false;
        }
        constexpr std::uint64_t kMaximumPreviewBytes = 1024ULL * 1024ULL;
        if (found->second.dataSize > kMaximumPreviewBytes) {
            std::cerr << "Text preview is limited to 1 MiB. Export the file instead.\n";
            return false;
        }
        std::vector<std::uint8_t> data;
        if (!ReadNodeData(found->second, data, true)) return false;
        if (std::find(data.begin(), data.end(), static_cast<std::uint8_t>(0)) !=
            data.end()) {
            std::cerr << "The selected file contains NUL bytes and is not treated as text. "
                         "Export it instead.\n";
            return false;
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
                    std::cerr << "Directory is not empty.\n";
                    return false;
                }
            }
        }
        if (!Append(RecordType::Delete, *path, {})) return false;
        nodes_.erase(*path);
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
        const std::vector<std::uint8_t> payload(newPath->begin(), newPath->end());
        if (!Append(RecordType::Rename, *oldPath, payload)) return false;
        ApplyRename(*oldPath, *newPath);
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
        const auto used = super_.nextFreeSector;
        std::cout << "\nAppend space: " << used << "/" << super_.totalSectors
                  << " sectors used, " << (super_.totalSectors - used)
                  << " sectors available\n";
    }

    bool Verify() {
        std::size_t checked = 0;
        for (const auto& item : nodes_) {
            if (item.second.directory) continue;
            std::vector<std::uint8_t> data;
            if (!ReadNodeData(item.second, data, true)) {
                std::cerr << "Verification failed for " << item.first << "\n";
                return false;
            }
            ++checked;
        }
        std::cout << "VERIFY PASS - journal, bounds, and CRC-32 checked for "
                  << checked << " live file(s).\n";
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
            std::cerr << "Parent directory does not exist: " << path << "\n";
            return false;
        }
        return true;
    }

    std::optional<Superblock> DecodeSuperblock(
        std::array<std::uint8_t, kSectorSize> sector) {
        Superblock value{};
        std::memcpy(&value, sector.data(), sizeof(value));
        const std::array<char, 8> magic{'N','T','H','F','S','1','\0','\0'};
        if (!std::equal(magic.begin(), magic.end(), value.magic) ||
            value.version != kVersion || value.sectorSize != kSectorSize) {
            return std::nullopt;
        }
        const auto stored = value.crc32;
        std::memset(sector.data() + offsetof(Superblock, crc32), 0,
                    sizeof(value.crc32));
        if (Crc32(sector.data(), sector.size()) != stored) return std::nullopt;
        return value;
    }

    bool WriteSuperblocks() {
        std::array<std::uint8_t, kSectorSize> sector{};
        super_.crc32 = 0;
        std::memcpy(sector.data(), &super_, sizeof(super_));
        super_.crc32 = Crc32(sector.data(), sector.size());
        std::memcpy(sector.data(), &super_, sizeof(super_));
        // Backup first: after interruption, opening chooses the newest valid copy.
        return image_.Write(1, sector.data()) && image_.Flush() &&
               image_.Write(0, sector.data()) && image_.Flush();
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
                header.version != kVersion || header.pathSize == 0 ||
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
            const auto dataSectors =
                (header.dataSize + kSectorSize - 1) / kSectorSize;
            if (dataSectors > super_.nextFreeSector - sector - 1) {
                std::cerr << "Record data exceeds filesystem boundary.\n";
                return false;
            }
            const auto type = static_cast<RecordType>(header.type);
            if (type == RecordType::Put) {
                nodes_[path] = Node{false, sector + 1, header.dataSize,
                                    header.dataCrc32, header.timestamp};
            } else if (type == RecordType::Mkdir) {
                if (header.dataSize != 0) return false;
                nodes_[path] = Node{true, 0, 0, 0, header.timestamp};
            } else if (type == RecordType::Delete) {
                if (header.dataSize != 0) return false;
                nodes_.erase(path);
            } else if (type == RecordType::Rename) {
                Node payloadNode{false, sector + 1, header.dataSize,
                                 header.dataCrc32, header.timestamp};
                std::vector<std::uint8_t> payload;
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

    bool Append(RecordType type, const std::string& path,
                const std::vector<std::uint8_t>& data) {
        const auto dataSectors =
            (static_cast<std::uint64_t>(data.size()) + kSectorSize - 1) / kSectorSize;
        if (super_.nextFreeSector > super_.totalSectors ||
            1 + dataSectors > super_.totalSectors - super_.nextFreeSector) {
            std::cerr << "NothingThere store is full.\n";
            return false;
        }
        std::array<std::uint8_t, kSectorSize> headerSector{};
        RecordHeader header{};
        const std::array<char, 8> magic{'N','T','H','R','E','C','1','\0'};
        std::copy(magic.begin(), magic.end(), header.magic);
        header.version = kVersion;
        header.type = static_cast<std::uint32_t>(type);
        header.sequence = super_.nextSequence;
        header.timestamp = Now();
        header.dataSize = data.size();
        header.pathSize = static_cast<std::uint32_t>(path.size());
        header.dataCrc32 = Crc32(data.data(), data.size());
        std::memcpy(headerSector.data(), &header, sizeof(header));
        std::memcpy(headerSector.data() + sizeof(header), path.data(), path.size());
        header.headerCrc32 = Crc32(headerSector.data(), headerSector.size());
        std::memcpy(headerSector.data(), &header, sizeof(header));

        if (!image_.Write(super_.nextFreeSector, headerSector.data())) return false;
        for (std::uint64_t index = 0; index < dataSectors; ++index) {
            std::array<std::uint8_t, kSectorSize> dataSector{};
            const auto offset = static_cast<std::size_t>(index * kSectorSize);
            const auto count = std::min<std::size_t>(kSectorSize, data.size() - offset);
            if (count) std::memcpy(dataSector.data(), data.data() + offset, count);
            if (!image_.Write(super_.nextFreeSector + 1 + index, dataSector.data()))
                return false;
        }
        if (!image_.Flush()) return false;
        super_.nextFreeSector += 1 + dataSectors;
        ++super_.nextSequence;
        return WriteSuperblocks();
    }

    bool ReadNodeData(const Node& node, std::vector<std::uint8_t>& data,
                      bool verifyCrc) {
        if (node.dataSize > std::numeric_limits<std::size_t>::max()) return false;
        const auto sectors = (node.dataSize + kSectorSize - 1) / kSectorSize;
        if (node.dataSector > super_.totalSectors ||
            sectors > super_.totalSectors - node.dataSector) return false;
        data.resize(static_cast<std::size_t>(node.dataSize));
        for (std::uint64_t index = 0; index < sectors; ++index) {
            std::array<std::uint8_t, kSectorSize> sector{};
            if (!image_.Read(node.dataSector + index, sector.data())) return false;
            const auto offset = static_cast<std::size_t>(index * kSectorSize);
            const auto count = std::min<std::size_t>(kSectorSize, data.size() - offset);
            if (count) std::memcpy(data.data() + offset, sector.data(), count);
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
};

void Usage(const char* executable) {
    std::cout << "NothingThere custom filesystem v0.5\n\n"
              << "Direct: --disk N --size-mib M --serial SERIAL COMMAND [arguments]\n"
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

#ifndef NTH_STORE_TESTING
int main(int argc, char** argv) {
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
            rewritten = {argv[0], argv[7], "physical HPA storage"};
            for (int i = 8; i < argc; ++i) rewritten.emplace_back(argv[i]);
            if (rewritten[1] == "create") rewritten.push_back(size);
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
    if (!store.Open(argv[2])) return 2;
    if (command == "export-stream" && argc == 3)
        return store.ExportStream(GetStdHandle(STD_OUTPUT_HANDLE)) ? 0 : 3;
    if (command == "mkdir" && argc == 4) return store.Mkdir(argv[3]) ? 0 : 3;
    if (command == "put" && argc == 5) return store.Put(argv[3], argv[4]) ? 0 : 3;
    if (command == "put-many" && argc >= 5 && (argc - 3) % 2 == 0) {
        std::vector<std::pair<std::string, std::string>> files;
        for (int i = 3; i < argc; i += 2) files.emplace_back(argv[i], argv[i + 1]);
        return store.PutMany(files) ? 0 : 3;
    }
    if (command == "get" && argc == 5) return store.Get(argv[3], argv[4]) ? 0 : 3;
    if (command == "show" && argc == 4) return store.ShowText(argv[3]) ? 0 : 3;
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
