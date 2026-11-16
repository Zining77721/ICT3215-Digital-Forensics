#pragma once

#include <windows.h>
#include <sstream>
#include <string>
#include "sensitive_memory.h"

struct TextDocument {
    std::wstring path, crc;
    nthmem::WideString text;
    std::string endings;
    bool bom{};
    bool readOnly{};

    bool Load(std::string_view output) {
        text.clear();
        endings.clear();
        bom = readOnly = false;
        constexpr char marker[] = "\nNTH_EDIT_TEXT ";
        const auto start = output.find(marker);
        if (start == std::string::npos) return false;
        const auto end = output.find('\n', start + sizeof(marker) - 1);
        if (end == std::string::npos) return false;
        std::istringstream header(std::string(output.substr(start + sizeof(marker) - 1, end - start - sizeof(marker) + 1)));
        unsigned long checksum{};
        std::size_t length{};
        if (!(header >> checksum >> length) || length > 1024 * 1024 || length != output.size() - end - 1) return false;
        crc = std::to_wstring(checksum);
        auto bytes = output.substr(end + 1);
        bom = bytes.compare(0, 3, "\xef\xbb\xbf") == 0;
        if (bom) bytes.remove_prefix(3);
        if (bytes.find('\0') != std::string::npos) return false;
        if (bytes.empty()) return true;
        int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        readOnly = count == 0;
        const UINT page = readOnly ? CP_ACP : CP_UTF8;
        if (readOnly) count = MultiByteToWideChar(page, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        nthmem::WideString decoded(count, L'\0');
        if (!MultiByteToWideChar(page, 0, bytes.data(), static_cast<int>(bytes.size()), decoded.data(), count)) return false;
        // The Windows edit control uses CRLF. Remember each original line ending for Save.
        for (std::size_t i = 0; i < decoded.size(); ++i) {
            if (decoded[i] != L'\n' && decoded[i] != L'\r') { text += decoded[i]; continue; }
            char ending = static_cast<char>(decoded[i]);
            if (ending == '\r' && i + 1 < decoded.size() && decoded[i + 1] == L'\n') { ending = 'B'; ++i; }
            endings += ending;
            text += L"\r\n";
        }
        return true;
    }

    bool Encode(std::wstring_view edited, nthmem::String& bytes) const {
        if (readOnly) return false;
        nthmem::WideString normalized;
        std::size_t line = 0;
        for (std::size_t i = 0; i < edited.size(); ++i) {
            if (edited[i] != L'\r' && edited[i] != L'\n') { normalized += edited[i]; continue; }
            if (edited[i] == L'\r' && i + 1 < edited.size() && edited[i + 1] == L'\n') ++i;
            const char ending = line < endings.size() ? endings[line] : endings.empty() ? 'B' : endings.front();
            ++line;
            if (ending != '\n') normalized += L'\r';
            if (ending != '\r') normalized += L'\n';
        }
        bytes = bom ? "\xef\xbb\xbf" : "";
        if (normalized.empty()) return true;
        const auto length = static_cast<int>(normalized.size());
        const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, normalized.data(), length, nullptr, 0, nullptr, nullptr);
        const auto prefix = bytes.size();
        if (!count || prefix + count > 1024 * 1024) return false;
        bytes.resize(prefix + count);
        return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, normalized.data(), length,
                                   bytes.data() + prefix, count, nullptr, nullptr) == count;
    }
};
