#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

namespace {

constexpr UINT kTaskComplete = WM_APP + 1;
constexpr int kAppIconResource = 101;

enum ControlId {
    ID_HEADER = 90,
    ID_DISK = 100,
    ID_SERIAL,
    ID_SIZE,
    ID_IMAGE,
    ID_VAULT_PATH,
    ID_NEW_PATH,
    ID_LOCAL_FILE,
    ID_OUTPUT,
    ID_STATUS,
    ID_LIST_DISKS = 200,
    ID_ATA_TEST,
    ID_PLAN,
    ID_OFFLINE,
    ID_WRITE_IMAGE,
    ID_CREATE_HPA,
    ID_RESTORE,
    ID_READ_IMAGE,
    ID_DESTROY,
    ID_BROWSE_IMAGE,
    ID_NEW_VAULT,
    ID_LIST_VAULT,
    ID_VERIFY_VAULT,
    ID_MKDIR,
    ID_IMPORT,
    ID_EXPORT,
    ID_RENAME,
    ID_DELETE,
    ID_BROWSE_LOCAL,
    ID_CLEAR_LOG,
    ID_HELP,
    ID_OPEN_HIDDEN,
    ID_SAVE_AND_HIDE,
    ID_SHOW_NORMAL,
    ID_ONLINE,
};

enum class GuidedFlow {
    None,
    OpenHidden,
    SaveAndHide,
};

struct GuidedState {
    GuidedFlow flow{GuidedFlow::None};
    int stage{};
    std::wstring disk;
    std::wstring serial;
    std::wstring size;
    std::wstring image;
};

struct Task {
    HWND window{};
    std::wstring command;
    std::wstring display;
    std::string standardInput;
    bool parseVaultList{};
};

struct TaskResult {
    DWORD exitCode{1};
    std::wstring display;
    std::string output;
    bool parseVaultList{};
};

HINSTANCE g_instance{};
HFONT g_font{};
HFONT g_titleFont{};
HFONT g_headingFont{};
HBRUSH g_headerBrush{};
HWND g_disk{};
HWND g_serial{};
HWND g_size{};
HWND g_image{};
HWND g_vaultPath{};
HWND g_newPath{};
HWND g_localFile{};
HWND g_output{};
HWND g_status{};
HWND g_vaultList{};
HWND g_tooltip{};
bool g_busy{};
std::vector<HWND> g_actionButtons;
GuidedState g_guided;

std::wstring GetText(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring value(static_cast<std::size_t>(length) + 1, L'\0');
    if (length) GetWindowTextW(control, value.data(), length + 1);
    value.resize(static_cast<std::size_t>(length));
    return value;
}

void SetText(HWND control, const std::wstring& value) {
    SetWindowTextW(control, value.c_str());
}

std::wstring Quote(const std::wstring& value) {
    std::wstring result = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t character : value) {
        if (character == L'\\') {
            ++backslashes;
        } else if (character == L'\"') {
            result.append(backslashes * 2 + 1, L'\\');
            result.push_back(L'\"');
            backslashes = 0;
        } else {
            result.append(backslashes, L'\\');
            backslashes = 0;
            result.push_back(character);
        }
    }
    result.append(backslashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

std::wstring AppDirectory() {
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(nullptr, path.data(),
                                            static_cast<DWORD>(path.size()));
    std::wstring result(path.data(), length);
    const auto slash = result.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : result.substr(0, slash);
}

std::wstring ToolPath(const wchar_t* name) {
    return AppDirectory() + L"\\" + name;
}

std::wstring BuildCommand(const std::wstring& executable,
                          const std::vector<std::wstring>& arguments) {
    std::wstring command = Quote(executable);
    for (const auto& argument : arguments) {
        command.push_back(L' ');
        command += Quote(argument);
    }
    return command;
}

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                     static_cast<int>(text.size()), nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (length == 0) {
        codePage = CP_ACP;
        flags = 0;
        length = MultiByteToWideChar(codePage, flags, text.data(),
                                     static_cast<int>(text.size()), nullptr, 0);
    }
    std::wstring result(static_cast<std::size_t>(std::max(0, length)), L'\0');
    if (length) {
        MultiByteToWideChar(codePage, flags, text.data(),
                            static_cast<int>(text.size()), result.data(), length);
    }
    return result;
}

std::string NarrowAscii(const std::wstring& text) {
    std::string result;
    result.reserve(text.size());
    for (wchar_t character : text)
        result.push_back(character <= 0x7f ? static_cast<char>(character) : '?');
    return result;
}

void AppendLog(const std::wstring& text) {
    const int length = GetWindowTextLengthW(g_output);
    SendMessageW(g_output, EM_SETSEL, length, length);
    std::wstring normalized = text;
    for (std::size_t pos = 0; (pos = normalized.find(L"\n", pos)) != std::wstring::npos;
         pos += 2) {
        if (pos == 0 || normalized[pos - 1] != L'\r') normalized.insert(pos++, 1, L'\r');
    }
    SendMessageW(g_output, EM_REPLACESEL, FALSE,
                 reinterpret_cast<LPARAM>(normalized.c_str()));
    SendMessageW(g_output, EM_SCROLLCARET, 0, 0);
}

void WriteAuditLog(const std::wstring& text) {
    const auto path = AppDirectory() + L"\\nothingthere-gui.log";
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t prefix[96]{};
    swprintf_s(prefix, L"\r\n[%04u-%02u-%02u %02u:%02u:%02u] ", time.wYear,
               time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond);
    const std::wstring record = std::wstring(prefix) + text;
    const int bytesNeeded = WideCharToMultiByte(CP_UTF8, 0, record.data(),
                                                static_cast<int>(record.size()),
                                                nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>(std::max(0, bytesNeeded)), '\0');
    if (bytesNeeded) {
        WideCharToMultiByte(CP_UTF8, 0, record.data(),
                            static_cast<int>(record.size()), utf8.data(), bytesNeeded,
                            nullptr, nullptr);
        DWORD written = 0;
        WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    }
    CloseHandle(file);
}

void SetBusy(bool busy, const wchar_t* status) {
    g_busy = busy;
    for (HWND button : g_actionButtons) EnableWindow(button, !busy);
    SetText(g_status, status);
}

DWORD WINAPI TaskThread(void* parameter) {
    std::unique_ptr<Task> task(static_cast<Task*>(parameter));
    auto result = std::make_unique<TaskResult>();
    result->display = task->display;
    result->parseVaultList = task->parseVaultList;

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE outputRead = nullptr;
    HANDLE outputWrite = nullptr;
    HANDLE inputRead = nullptr;
    HANDLE inputWrite = nullptr;
    if (!CreatePipe(&outputRead, &outputWrite, &security, 0) ||
        !SetHandleInformation(outputRead, HANDLE_FLAG_INHERIT, 0) ||
        !CreatePipe(&inputRead, &inputWrite, &security, 0) ||
        !SetHandleInformation(inputWrite, HANDLE_FLAG_INHERIT, 0)) {
        result->output = "Could not create process pipes.\r\n";
        PostMessageW(task->window, kTaskComplete, 0,
                     reinterpret_cast<LPARAM>(result.release()));
        return 0;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = outputWrite;
    startup.hStdError = outputWrite;
    startup.hStdInput = inputRead;
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> mutableCommand(task->command.begin(), task->command.end());
    mutableCommand.push_back(L'\0');
    const std::wstring workingDirectory = AppDirectory();
    const BOOL created = CreateProcessW(
        nullptr, mutableCommand.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
        nullptr, workingDirectory.c_str(), &startup, &process);
    CloseHandle(outputWrite);
    CloseHandle(inputRead);
    if (!created) {
        result->output = "Could not start command. Windows error " +
                         std::to_string(GetLastError()) + "\r\n";
        CloseHandle(outputRead);
        CloseHandle(inputWrite);
        PostMessageW(task->window, kTaskComplete, 0,
                     reinterpret_cast<LPARAM>(result.release()));
        return 0;
    }

    if (!task->standardInput.empty()) {
        DWORD written = 0;
        WriteFile(inputWrite, task->standardInput.data(),
                  static_cast<DWORD>(task->standardInput.size()), &written, nullptr);
    }
    CloseHandle(inputWrite);

    std::array<char, 4096> buffer{};
    DWORD read = 0;
    while (ReadFile(outputRead, buffer.data(), static_cast<DWORD>(buffer.size()),
                    &read, nullptr) && read != 0) {
        result->output.append(buffer.data(), read);
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    GetExitCodeProcess(process.hProcess, &result->exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(outputRead);
    PostMessageW(task->window, kTaskComplete, 0,
                 reinterpret_cast<LPARAM>(result.release()));
    return 0;
}

void RunAsync(HWND window, const std::wstring& command,
              const std::wstring& display, const std::string& input = {},
              bool parseVaultList = false) {
    if (g_busy) return;
    AppendLog(L"\r\n> " + display + L"\r\n");
    WriteAuditLog(L"START " + display + L"\r\n");
    auto task = std::make_unique<Task>();
    task->window = window;
    task->command = command;
    task->display = display;
    task->standardInput = input;
    task->parseVaultList = parseVaultList;
    HANDLE thread = CreateThread(nullptr, 0, TaskThread, task.get(), 0, nullptr);
    if (!thread) {
        MessageBoxW(window, L"Could not start the background operation.",
                    L"NothingThere", MB_OK | MB_ICONERROR);
        return;
    }
    task.release();
    CloseHandle(thread);
    SetBusy(true, L"Operation running...");
}

HWND AddControl(HWND parent, const wchar_t* className, const wchar_t* text,
                DWORD style, int x, int y, int width, int height, int id = 0,
                DWORD extendedStyle = 0) {
    HWND control = CreateWindowExW(
        extendedStyle, className, text, WS_CHILD | WS_VISIBLE | style,
        x, y, width, height, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        g_instance, nullptr);
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    return control;
}

HWND AddButton(HWND parent, const wchar_t* text, int x, int y, int width,
               int id, bool dangerous = false) {
    HWND button = AddControl(parent, L"BUTTON", text,
                             WS_TABSTOP | BS_PUSHBUTTON | BS_FLAT, x, y, width, 32, id);
    if (dangerous) SetWindowLongPtrW(button, GWLP_USERDATA, 1);
    g_actionButtons.push_back(button);
    return button;
}

void AddTip(HWND control, const wchar_t* text) {
    if (!g_tooltip || !control) return;
    TOOLINFOW tip{sizeof(tip)};
    tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    tip.hwnd = GetParent(control);
    tip.uId = reinterpret_cast<UINT_PTR>(control);
    tip.lpszText = const_cast<wchar_t*>(text);
    SendMessageW(g_tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
}

bool IsUnsignedNumber(const std::wstring& value) {
    return !value.empty() && std::all_of(value.begin(), value.end(),
        [](wchar_t character) { return character >= L'0' && character <= L'9'; });
}

bool RequireDiskNumber(HWND window, std::wstring& disk) {
    disk = GetText(g_disk);
    if (IsUnsignedNumber(disk)) return true;
    MessageBoxW(window,
        L"Enter only the physical disk number, for example 2.\n\n"
        L"Use Detect disks and verify the model and size before continuing.",
        L"Valid disk number required", MB_OK | MB_ICONWARNING);
    SetFocus(g_disk);
    return false;
}

bool Require(HWND window, HWND control, const wchar_t* name,
             std::wstring& value) {
    value = GetText(control);
    if (!value.empty()) return true;
    std::wstring message = std::wstring(L"Enter or select ") + name + L" first.";
    MessageBoxW(window, message.c_str(), L"Missing value", MB_OK | MB_ICONWARNING);
    SetFocus(control);
    return false;
}

std::optional<std::wstring> ChooseFile(HWND window, bool save,
                                       const wchar_t* title,
                                       const wchar_t* filter,
                                       const wchar_t* defaultExtension = nullptr) {
    std::vector<wchar_t> path(32768);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.lpstrTitle = title;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrDefExt = defaultExtension;
    dialog.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST |
                   (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    const BOOL selected = save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
    if (!selected) return std::nullopt;
    return std::wstring(path.data());
}

bool Confirm(HWND window, const wchar_t* title, const std::wstring& message) {
    return MessageBoxW(window, message.c_str(), title,
                       MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

void RunHardware(HWND window, const std::vector<std::wstring>& arguments,
                 const std::wstring& display, const std::string& input = {}) {
    const auto executable = ToolPath(L"nothingthere.exe");
    RunAsync(window, BuildCommand(executable, arguments), display, input);
}

void RunStore(HWND window, const std::vector<std::wstring>& arguments,
              const std::wstring& display, bool parseVaultList = false) {
    const auto executable = ToolPath(L"nothingthere-store.exe");
    RunAsync(window, BuildCommand(executable, arguments), display, {}, parseVaultList);
}

std::wstring OfflineCommand(const std::wstring& disk) {
    return L"powershell.exe -NoProfile -Command \"$ErrorActionPreference='Stop'; "
           L"Set-Disk -Number " + disk + L" -IsOffline $true; "
           L"Write-Output 'Disk is offline and ready for protected raw access.'\"";
}

std::wstring OnlineAndOpenCommand(const std::wstring& disk) {
    return L"powershell.exe -NoProfile -Command \"$ErrorActionPreference='Stop'; "
           L"Set-Disk -Number " + disk + L" -IsOffline $false; "
           L"$letter = Get-Partition -DiskNumber " + disk +
           L" | Get-Volume | Where-Object DriveLetter | Select-Object -First 1 -ExpandProperty DriveLetter; "
           L"if ($letter) { Start-Process explorer.exe ($letter + ':\\'); "
           L"Write-Output ('Normal disk is online at ' + $letter + ':\\') } "
           L"else { Write-Output 'Disk is online, but it has no Windows volume or drive letter.' }\"";
}

void ResetGuided() {
    g_guided = {};
}

void ContinueGuided(HWND window) {
    if (g_guided.flow == GuidedFlow::OpenHidden) {
        if (g_guided.stage == 1) {
            g_guided.stage = 2;
            const std::wstring phrase = L"RESTORE NATIVE PHYSICALDRIVE" + g_guided.disk;
            RunHardware(window,
                {L"--restore-native", L"--disk", g_guided.disk,
                 L"--serial", g_guided.serial},
                L"Guided step 2/5: expose the hidden range",
                NarrowAscii(phrase) + "\r\n");
        } else if (g_guided.stage == 2) {
            g_guided.stage = 3;
            RunHardware(window,
                {L"--read-hpa-image", L"--disk", g_guided.disk,
                 L"--image", g_guided.image, L"--size-mib", g_guided.size,
                 L"--serial", g_guided.serial},
                L"Guided step 3/5: read the HPA into a working vault");
        } else if (g_guided.stage == 3) {
            g_guided.stage = 4;
            RunStore(window, {L"verify", g_guided.image},
                     L"Guided step 4/5: verify the recovered vault");
        } else if (g_guided.stage == 4) {
            g_guided.stage = 5;
            RunStore(window, {L"list", g_guided.image},
                     L"Guided step 5/5: display concealed files", true);
        } else {
            ResetGuided();
            SetText(g_status, L"Hidden vault is open — import, export, rename or delete files below");
            MessageBoxW(window,
                L"The HPA was exposed, copied into a verified working vault, and its files are now listed.\n\n"
                L"Make changes in the Vault files section. When finished, click “Save changes && return to normal disk”.",
                L"Hidden vault opened", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }

    if (g_guided.flow == GuidedFlow::SaveAndHide) {
        if (g_guided.stage == 1) {
            g_guided.stage = 2;
            const std::wstring phrase = L"WRITE HPA IMAGE PHYSICALDRIVE" + g_guided.disk;
            RunHardware(window,
                {L"--write-hpa-image", L"--disk", g_guided.disk,
                 L"--image", g_guided.image, L"--serial", g_guided.serial},
                L"Guided step 2/4: write and verify the updated vault",
                NarrowAscii(phrase) + "\r\n");
        } else if (g_guided.stage == 2) {
            g_guided.stage = 3;
            const std::wstring phrase = L"CREATE HPA PHYSICALDRIVE" + g_guided.disk;
            RunHardware(window,
                {L"--create-hpa", L"--disk", g_guided.disk,
                 L"--size-mib", g_guided.size, L"--serial", g_guided.serial},
                L"Guided step 3/4: conceal the vault with an HPA",
                NarrowAscii(phrase) + "\r\n");
        } else if (g_guided.stage == 3) {
            g_guided.stage = 4;
            RunAsync(window, OnlineAndOpenCommand(g_guided.disk),
                     L"Guided step 4/4: bring the normal NTFS disk online");
        } else {
            ResetGuided();
            SetText(g_status, L"Normal disk mode — concealed vault protected, Windows volume online");
            MessageBoxW(window,
                L"The vault was written and verified, the HPA was enabled, and the normal Windows volume was brought online.\n\n"
                L"The visible drive may show a small amount used by NTFS metadata. That is normal.",
                L"Returned to normal disk mode", MB_OK | MB_ICONINFORMATION);
        }
    }
}

void CaptureAtaSerial(const std::wstring& output) {
    const auto identify = output.find(L"ATA IDENTIFY succeeded:");
    if (identify == std::wstring::npos) return;
    const auto serialLabel = output.find(L"serial:", identify);
    if (serialLabel == std::wstring::npos) return;
    auto begin = serialLabel + 7;
    while (begin < output.size() && (output[begin] == L' ' || output[begin] == L'\t')) ++begin;
    auto end = output.find_first_of(L"\r\n", begin);
    std::wstring serial = output.substr(begin, end == std::wstring::npos ?
                                        std::wstring::npos : end - begin);
    while (!serial.empty() && iswspace(serial.back())) serial.pop_back();
    if (!serial.empty()) SetText(g_serial, serial);
}

void PopulateVaultList(const std::wstring& output) {
    ListView_DeleteAllItems(g_vaultList);
    std::wistringstream lines(output);
    std::wstring line;
    int row = 0;
    while (std::getline(lines, line)) {
        if (line.rfind(L"DIR", 0) != 0 && line.rfind(L"FILE", 0) != 0) continue;
        std::wistringstream fields(line);
        std::wstring type;
        std::wstring size;
        std::wstring path;
        fields >> type >> size >> path;
        if (path.empty()) continue;
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.pszText = path.data();
        const int inserted = ListView_InsertItem(g_vaultList, &item);
        ListView_SetItemText(g_vaultList, inserted, 1, type.data());
        ListView_SetItemText(g_vaultList, inserted, 2, size.data());
        ++row;
    }
}

void HandleCommand(HWND window, int id) {
    std::wstring disk, serial, size, image, vaultPath, newPath, local;
    switch (id) {
        case ID_LIST_DISKS:
            RunHardware(window, {L"--list"}, L"List physical disks");
            break;
        case ID_ATA_TEST:
            if (RequireDiskNumber(window, disk))
                RunHardware(window, {L"--disk", disk}, L"ATA test on PhysicalDrive" + disk);
            break;
        case ID_PLAN:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_size, L"the HPA size", size))
                RunHardware(window, {L"--plan-hpa", L"--disk", disk, L"--size-mib", size},
                            L"Read-only HPA plan for PhysicalDrive" + disk);
            break;
        case ID_OFFLINE:
            if (RequireDiskNumber(window, disk)) {
                RunAsync(window, OfflineCommand(disk),
                         L"Set PhysicalDrive" + disk + L" offline");
            }
            break;
        case ID_WRITE_IMAGE:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_image, L"the vault image", image) &&
                Confirm(window, L"Overwrite final disk range",
                        L"This writes the entire vault image into the final sectors of the selected disposable disk. Continue?")) {
                const std::wstring phrase = L"WRITE HPA IMAGE PHYSICALDRIVE" + disk;
                RunHardware(window, {L"--write-hpa-image", L"--disk", disk,
                            L"--image", image, L"--serial", serial},
                            L"Write and verify vault image on PhysicalDrive" + disk,
                            NarrowAscii(phrase) + "\r\n");
            }
            break;
        case ID_CREATE_HPA:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size) &&
                Confirm(window, L"Create temporary HPA",
                        L"This changes the drive's reported capacity. Continue only after the planner and image write pass.")) {
                const std::wstring phrase = L"CREATE HPA PHYSICALDRIVE" + disk;
                RunHardware(window, {L"--create-hpa", L"--disk", disk,
                            L"--size-mib", size, L"--serial", serial},
                            L"Create temporary HPA on PhysicalDrive" + disk,
                            NarrowAscii(phrase) + "\r\n");
            }
            break;
        case ID_RESTORE:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Confirm(window, L"Expose native capacity",
                        L"Restore the drive's full native capacity and expose the HPA range?")) {
                const std::wstring phrase = L"RESTORE NATIVE PHYSICALDRIVE" + disk;
                RunHardware(window, {L"--restore-native", L"--disk", disk,
                            L"--serial", serial},
                            L"Restore native capacity on PhysicalDrive" + disk,
                            NarrowAscii(phrase) + "\r\n");
            }
            break;
        case ID_READ_IMAGE:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size)) {
                const auto selected = ChooseFile(window, true, L"Save exposed vault image",
                    L"NothingThere vault (*.nth)\0*.nth\0All files\0*.*\0", L"nth");
                if (selected) {
                    SetText(g_image, *selected);
                    RunHardware(window, {L"--read-hpa-image", L"--disk", disk,
                                L"--image", *selected, L"--size-mib", size,
                                L"--serial", serial},
                                L"Read exposed HPA into " + *selected);
                }
            }
            break;
        case ID_DESTROY:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the HPA size", size) &&
                Confirm(window, L"Permanently zero hidden range",
                        L"This permanently overwrites and verifies the complete final range with zeros. This cannot be undone. Continue?")) {
                const std::wstring phrase = L"DESTROY HPA PHYSICALDRIVE" + disk;
                RunHardware(window, {L"--destroy-hpa", L"--disk", disk,
                            L"--size-mib", size, L"--serial", serial},
                            L"Destroy HPA data on PhysicalDrive" + disk,
                            NarrowAscii(phrase) + "\r\n");
            }
            break;
        case ID_BROWSE_IMAGE: {
            const auto selected = ChooseFile(window, false, L"Select NothingThere vault",
                L"NothingThere vault (*.nth)\0*.nth\0All files\0*.*\0");
            if (selected) SetText(g_image, *selected);
            break;
        }
        case ID_BROWSE_LOCAL: {
            const auto selected = ChooseFile(window, false, L"Select local file",
                L"Text files (*.txt)\0*.txt\0All files\0*.*\0");
            if (selected) SetText(g_localFile, *selected);
            break;
        }
        case ID_NEW_VAULT:
            if (!Require(window, g_size, L"the vault size", size)) break;
            image = GetText(g_image);
            if (image.empty()) {
                const auto selected = ChooseFile(window, true, L"Create NothingThere vault",
                    L"NothingThere vault (*.nth)\0*.nth\0All files\0*.*\0", L"nth");
                if (!selected) break;
                image = *selected;
                SetText(g_image, image);
            }
            RunStore(window, {L"create", image, size}, L"Create vault " + image);
            break;
        case ID_LIST_VAULT:
            if (Require(window, g_image, L"the vault image", image))
                RunStore(window, {L"list", image}, L"List vault contents", true);
            break;
        case ID_VERIFY_VAULT:
            if (Require(window, g_image, L"the vault image", image))
                RunStore(window, {L"verify", image}, L"Verify vault integrity");
            break;
        case ID_MKDIR:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_vaultPath, L"the vault path", vaultPath))
                RunStore(window, {L"mkdir", image, vaultPath}, L"Create directory " + vaultPath);
            break;
        case ID_IMPORT:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_localFile, L"the local file", local) &&
                Require(window, g_vaultPath, L"the destination vault path", vaultPath))
                RunStore(window, {L"put", image, local, vaultPath}, L"Import file to " + vaultPath);
            break;
        case ID_EXPORT:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_vaultPath, L"the source vault path", vaultPath)) {
                const auto selected = ChooseFile(window, true, L"Export concealed file",
                    L"Text files (*.txt)\0*.txt\0All files\0*.*\0", L"txt");
                if (selected) RunStore(window, {L"get", image, vaultPath, *selected},
                                       L"Export " + vaultPath + L" to " + *selected);
            }
            break;
        case ID_RENAME:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_vaultPath, L"the current vault path", vaultPath) &&
                Require(window, g_newPath, L"the new vault path", newPath))
                RunStore(window, {L"rename", image, vaultPath, newPath},
                         L"Rename " + vaultPath + L" to " + newPath);
            break;
        case ID_DELETE:
            if (Require(window, g_image, L"the vault image", image) &&
                Require(window, g_vaultPath, L"the vault path", vaultPath) &&
                Confirm(window, L"Delete vault entry", L"Delete " + vaultPath + L" from the live vault namespace?"))
                RunStore(window, {L"delete", image, vaultPath}, L"Delete " + vaultPath);
            break;
        case ID_HELP:
            MessageBoxW(window,
                L"NORMAL DISK MODE\n"
                L"The NTFS partition appears in File Explorer. The HPA vault is outside Windows' visible capacity.\n\n"
                L"OPEN HIDDEN VAULT\n"
                L"1. Takes the disk offline.\n"
                L"2. Exposes native capacity.\n"
                L"3. Reads the HPA into a local working vault.\n"
                L"4. Verifies CRC and lists its files.\n\n"
                L"SAVE CHANGES & RETURN\n"
                L"1. Writes and verifies the working vault.\n"
                L"2. Re-enables the HPA.\n"
                L"3. Brings the NTFS partition online and opens File Explorer.\n\n"
                L"Never initialize, format, or extend the unallocated HPA range. The current HPA is temporary and normally clears after a drive power cycle.",
                L"NothingThere guided workflow", MB_OK | MB_ICONINFORMATION);
            break;
        case ID_OPEN_HIDDEN:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the hidden-area size", size)) {
                const auto selected = ChooseFile(window, true,
                    L"Save a new working copy of the hidden vault",
                    L"NothingThere vault (*.nth)\0*.nth\0All files\0*.*\0", L"nth");
                if (!selected) break;
                if (GetFileAttributesW(selected->c_str()) != INVALID_FILE_ATTRIBUTES) {
                    MessageBoxW(window,
                        L"Choose a new filename. HPA recovery deliberately refuses to overwrite an existing evidence file.",
                        L"New filename required", MB_OK | MB_ICONWARNING);
                    break;
                }
                if (!Confirm(window, L"Open hidden vault",
                    L"The normal Windows volume will temporarily disappear while the disk is offline.\n\n"
                    L"NothingThere will expose the HPA, read it into the selected working file, verify it, and display its contents. Continue?"))
                    break;
                SetText(g_image, *selected);
                g_guided = {GuidedFlow::OpenHidden, 1, disk, serial, size, *selected};
                RunAsync(window, OfflineCommand(disk),
                         L"Guided step 1/5: take the disk offline");
            }
            break;
        case ID_SAVE_AND_HIDE:
            if (RequireDiskNumber(window, disk) &&
                Require(window, g_serial, L"the ATA serial", serial) &&
                Require(window, g_size, L"the hidden-area size", size) &&
                Require(window, g_image, L"the working vault image", image) &&
                Confirm(window, L"Save and conceal vault",
                    L"NothingThere will overwrite the configured final disk range with this working vault, verify every byte, enable the HPA, and return the normal NTFS volume to File Explorer.\n\nContinue?")) {
                g_guided = {GuidedFlow::SaveAndHide, 1, disk, serial, size, image};
                RunAsync(window, OfflineCommand(disk),
                         L"Guided step 1/4: take the disk offline");
            }
            break;
        case ID_SHOW_NORMAL:
        case ID_ONLINE:
            if (RequireDiskNumber(window, disk) &&
                Confirm(window, L"Open normal disk",
                    L"Only continue if Test ATA reports HPA state: enabled.\n\n"
                    L"This brings the Windows partition online and opens it in File Explorer. It does not create or conceal an HPA."))
                RunAsync(window, OnlineAndOpenCommand(disk),
                         L"Bring PhysicalDrive" + disk + L" online and open File Explorer");
            break;
        case ID_CLEAR_LOG:
            SetText(g_output, L"");
            break;
        default:
            break;
    }
}

#if 0 // Retained temporarily as a layout reference for the guided redesign.
void CreateInterface(HWND window) {
    g_font = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    AddControl(window, L"STATIC", L"NothingThere", SS_LEFT, 22, 14, 300, 35);
    HWND subtitle = AddControl(window, L"STATIC",
        L"Experimental HPA lifecycle and concealed file-store manager",
        SS_LEFT, 24, 46, 600, 20);
    SendMessageW(subtitle, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);

    AddControl(window, L"BUTTON", L"Hardware and HPA", BS_GROUPBOX,
               18, 72, 552, 282);
    AddControl(window, L"STATIC", L"Disk number", SS_LEFT, 36, 105, 88, 20);
    g_disk = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        126, 101, 60, 25, ID_DISK, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"ATA serial", SS_LEFT, 205, 105, 75, 20);
    g_serial = AddControl(window, L"EDIT", L"",
                          WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                          282, 101, 267, 25, ID_SERIAL, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Size (MiB)", SS_LEFT, 36, 140, 88, 20);
    g_size = AddControl(window, L"EDIT", L"64", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        126, 136, 60, 25, ID_SIZE, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Vault image", SS_LEFT, 205, 140, 75, 20);
    g_image = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                         282, 136, 206, 25, ID_IMAGE, WS_EX_CLIENTEDGE);
    AddButton(window, L"Browse...", 493, 134, 56, ID_BROWSE_IMAGE);

    AddButton(window, L"1. Detect disks", 36, 177, 155, ID_LIST_DISKS);
    AddButton(window, L"2. Test ATA", 200, 177, 155, ID_ATA_TEST);
    AddButton(window, L"3. Plan HPA", 364, 177, 155, ID_PLAN);
    AddButton(window, L"Set disk offline", 36, 215, 155, ID_OFFLINE);
    AddButton(window, L"Write vault to disk", 200, 215, 155, ID_WRITE_IMAGE, true);
    AddButton(window, L"Conceal / create HPA", 364, 215, 155, ID_CREATE_HPA, true);
    AddButton(window, L"Expose native capacity", 36, 253, 155, ID_RESTORE, true);
    AddButton(window, L"Read disk to vault", 200, 253, 155, ID_READ_IMAGE);
    AddButton(window, L"Zero and destroy", 364, 253, 155, ID_DESTROY, true);
    AddControl(window, L"STATIC",
        L"Capacity-changing actions are temporary and limited to the guarded 28-bit path.",
        SS_LEFT, 36, 307, 500, 20);

    AddControl(window, L"BUTTON", L"Vault file manager", BS_GROUPBOX,
               588, 72, 562, 382);
    AddControl(window, L"STATIC", L"Vault path", SS_LEFT, 606, 105, 82, 20);
    g_vaultPath = AddControl(window, L"EDIT", L"/documents/known.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 692, 101, 437, 25,
        ID_VAULT_PATH, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"New path", SS_LEFT, 606, 140, 82, 20);
    g_newPath = AddControl(window, L"EDIT", L"/documents/renamed.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 692, 136, 437, 25,
        ID_NEW_PATH, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Local file", SS_LEFT, 606, 175, 82, 20);
    g_localFile = AddControl(window, L"EDIT", L"",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 692, 171, 374, 25,
        ID_LOCAL_FILE, WS_EX_CLIENTEDGE);
    AddButton(window, L"Browse...", 1072, 169, 57, ID_BROWSE_LOCAL);
    g_vaultList = AddControl(window, WC_LISTVIEWW, L"",
        WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
        606, 205, 523, 100, 0, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(g_vaultList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH;
    column.pszText = const_cast<wchar_t*>(L"Path");
    column.cx = 315;
    ListView_InsertColumn(g_vaultList, 0, &column);
    column.pszText = const_cast<wchar_t*>(L"Type");
    column.cx = 80;
    ListView_InsertColumn(g_vaultList, 1, &column);
    column.pszText = const_cast<wchar_t*>(L"Bytes");
    column.cx = 105;
    ListView_InsertColumn(g_vaultList, 2, &column);

    AddButton(window, L"Create vault", 606, 315, 162, ID_NEW_VAULT);
    AddButton(window, L"Refresh contents", 777, 315, 162, ID_LIST_VAULT);
    AddButton(window, L"Verify CRC", 948, 315, 162, ID_VERIFY_VAULT);
    AddButton(window, L"Create folder", 606, 353, 162, ID_MKDIR);
    AddButton(window, L"Import / replace", 777, 353, 162, ID_IMPORT);
    AddButton(window, L"Export file", 948, 353, 162, ID_EXPORT);
    AddButton(window, L"Rename", 606, 391, 162, ID_RENAME);
    AddButton(window, L"Delete", 777, 391, 162, ID_DELETE, true);
    AddButton(window, L"Clear output", 948, 391, 162, ID_CLEAR_LOG);

    AddControl(window, L"BUTTON", L"Operation output and audit evidence", BS_GROUPBOX,
               18, 465, 1132, 334);
    g_output = AddControl(window, L"EDIT",
        L"Start with Detect disks, Test ATA, and Plan HPA.\r\n"
        L"The GUI calls the same guarded command-line backends documented in README.md.\r\n",
        WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        36, 494, 1094, 283, ID_OUTPUT, WS_EX_CLIENTEDGE);
    g_status = AddControl(window, L"STATIC", L"Ready", SS_LEFT,
                          22, 810, 900, 22, ID_STATUS);
}
#endif

void CreateGuidedInterface(HWND window) {
    g_font = CreateFontW(-17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_titleFont = CreateFontW(-30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_headingFont = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_BALLOON, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr, g_instance, nullptr);
    SendMessageW(g_tooltip, TTM_SETMAXTIPWIDTH, 0, 420);

    g_headerBrush = CreateSolidBrush(RGB(28, 55, 82));
    AddControl(window, L"STATIC", L"", SS_OWNERDRAW, 0, 0, 1310, 66, ID_HEADER);
    HWND title = AddControl(window, L"STATIC", L"NothingThere", SS_LEFT,
                            24, 15, 330, 40);
    SetWindowLongPtrW(title, GWLP_USERDATA, 2);
    SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(g_titleFont), TRUE);
    HWND subtitle = AddControl(window, L"STATIC",
        L"Use a SATA disk normally in Windows while a separate HPA vault remains concealed.",
        SS_LEFT, 360, 25, 850, 25);
    SetWindowLongPtrW(subtitle, GWLP_USERDATA, 2);
    AddControl(window, L"STATIC", L"", SS_ETCHEDHORZ, 20, 62, 1250, 2);

    AddControl(window, L"BUTTON", L"Quick guide", BS_GROUPBOX,
               18, 78, 300, 842);
    HWND guideTitle = AddControl(window, L"STATIC", L"Two everyday modes", SS_LEFT,
                                 36, 108, 245, 26);
    SendMessageW(guideTitle, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    AddControl(window, L"STATIC",
        L"NORMAL DISK MODE\n"
        L"Your NTFS volume appears in File Explorer. Its capacity is smaller by the configured HPA size. A small amount of NTFS metadata will appear as used space.",
        SS_LEFT, 36, 142, 250, 105);
    AddControl(window, L"STATIC",
        L"HIDDEN VAULT MODE\n"
        L"The normal volume is taken offline while NothingThere exposes and reads the vault. Concealed files appear in this app—not in File Explorer.",
        SS_LEFT, 36, 257, 250, 105);
    AddControl(window, L"STATIC", L"First-time setup", SS_LEFT,
               36, 378, 245, 25);
    AddControl(window, L"STATIC",
        L"1  Detect the physical disk\n"
        L"2  Test ATA pass-through\n"
        L"3  Create or select a vault\n"
        L"4  Plan and write the HPA\n"
        L"5  Conceal it, then prepare NTFS\n\n"
        L"Always verify the disk number, ATA serial, and PASS results before a changing operation.",
        SS_LEFT, 36, 410, 250, 190);
    HWND warning = AddControl(window, L"STATIC",
        L"IMPORTANT\nThe HPA is temporary. Power cycling normally exposes native capacity. Never extend the visible partition into unallocated space.",
        SS_LEFT, 36, 622, 250, 100);
    SendMessageW(warning, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_headingFont), TRUE);
    HWND help = AddButton(window, L"Help and workflow explanation", 36, 850, 250, ID_HELP);
    AddTip(help, L"Explains normal mode, hidden-vault mode, and the safe return workflow.");

    AddControl(window, L"BUTTON", L"1. Device and vault configuration", BS_GROUPBOX,
               335, 78, 940, 132);
    AddControl(window, L"STATIC", L"Physical disk", SS_LEFT, 354, 108, 92, 20);
    g_disk = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        450, 104, 62, 26, ID_DISK, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"ATA serial", SS_LEFT, 530, 108, 76, 20);
    g_serial = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                          610, 104, 282, 26, ID_SERIAL, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Hidden MiB", SS_LEFT, 910, 108, 82, 20);
    g_size = AddControl(window, L"EDIT", L"64", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                        996, 104, 70, 26, ID_SIZE, WS_EX_CLIENTEDGE);
    HWND detect = AddButton(window, L"Detect disks", 1085, 102, 168, ID_LIST_DISKS);
    AddControl(window, L"STATIC", L"Working vault", SS_LEFT, 354, 153, 92, 20);
    g_image = AddControl(window, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
                         450, 149, 636, 26, ID_IMAGE, WS_EX_CLIENTEDGE);
    HWND browseVault = AddButton(window, L"Browse vault…", 1098, 146, 155, ID_BROWSE_IMAGE);
    AddTip(detect, L"Lists Windows physical disks. Match the USB model, capacity, and serial carefully.");
    AddTip(browseVault, L"Select a local .nth working vault. This file is written to or recovered from the HPA.");

    AddControl(window, L"BUTTON", L"2. Everyday mode controls", BS_GROUPBOX,
               335, 220, 940, 145);
    AddControl(window, L"STATIC",
        L"Use these guided actions after first-time setup. Each action stops immediately if a guarded backend check fails.",
        SS_LEFT, 354, 247, 880, 22);
    HWND openHidden = AddButton(window, L"Open hidden vault", 354, 282, 270, ID_OPEN_HIDDEN);
    HWND saveHide = AddButton(window, L"Save changes && return to normal disk", 638, 282, 330, ID_SAVE_AND_HIDE, true);
    HWND showNormal = AddButton(window, L"Open normal disk in Explorer", 982, 282, 270, ID_SHOW_NORMAL);
    AddControl(window, L"STATIC",
        L"Offline → expose → recover → verify",
        SS_CENTER, 354, 320, 270, 20);
    AddControl(window, L"STATIC",
        L"Verify write → conceal → online",
        SS_CENTER, 638, 320, 330, 20);
    AddControl(window, L"STATIC",
        L"Use only when HPA is enabled",
        SS_CENTER, 982, 320, 270, 20);
    AddTip(openHidden, L"Automates taking the disk offline, exposing native capacity, recovering the HPA to a new .nth file, verifying CRC, and listing files.");
    AddTip(saveHide, L"Writes the current working vault back, verifies it byte-for-byte, enables the HPA, brings NTFS online, and opens File Explorer.");
    AddTip(showNormal, L"Brings an already-prepared NTFS partition online and opens it. This does not conceal the HPA by itself.");

    AddControl(window, L"BUTTON", L"3. Files inside the hidden vault", BS_GROUPBOX,
               335, 375, 940, 300);
    AddControl(window, L"STATIC", L"Vault path", SS_LEFT, 354, 405, 82, 20);
    g_vaultPath = AddControl(window, L"EDIT", L"/documents/known.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 440, 401, 420, 26,
        ID_VAULT_PATH, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"New path", SS_LEFT, 875, 405, 72, 20);
    g_newPath = AddControl(window, L"EDIT", L"/documents/renamed.txt",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 950, 401, 303, 26,
        ID_NEW_PATH, WS_EX_CLIENTEDGE);
    AddControl(window, L"STATIC", L"Local file", SS_LEFT, 354, 443, 82, 20);
    g_localFile = AddControl(window, L"EDIT", L"",
        WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 440, 439, 646, 26,
        ID_LOCAL_FILE, WS_EX_CLIENTEDGE);
    HWND browseLocal = AddButton(window, L"Browse file…", 1098, 436, 155, ID_BROWSE_LOCAL);
    g_vaultList = AddControl(window, WC_LISTVIEWW, L"",
        WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP,
        354, 478, 633, 135, 0, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(g_vaultList,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH;
    column.pszText = const_cast<wchar_t*>(L"Path");
    column.cx = 390;
    ListView_InsertColumn(g_vaultList, 0, &column);
    column.pszText = const_cast<wchar_t*>(L"Type");
    column.cx = 85;
    ListView_InsertColumn(g_vaultList, 1, &column);
    column.pszText = const_cast<wchar_t*>(L"Bytes");
    column.cx = 130;
    ListView_InsertColumn(g_vaultList, 2, &column);
    HWND createVault = AddButton(window, L"Create new vault", 1002, 478, 251, ID_NEW_VAULT);
    HWND refresh = AddButton(window, L"Refresh file list", 1002, 516, 251, ID_LIST_VAULT);
    HWND verify = AddButton(window, L"Verify vault CRC", 1002, 554, 251, ID_VERIFY_VAULT);
    HWND folder = AddButton(window, L"Create folder", 354, 625, 141, ID_MKDIR);
    HWND importFile = AddButton(window, L"Import / replace", 505, 625, 151, ID_IMPORT);
    HWND exportFile = AddButton(window, L"Export selected", 666, 625, 151, ID_EXPORT);
    HWND rename = AddButton(window, L"Rename", 827, 625, 130, ID_RENAME);
    HWND deleteEntry = AddButton(window, L"Delete", 967, 625, 130, ID_DELETE, true);
    AddButton(window, L"Clear output", 1107, 625, 146, ID_CLEAR_LOG);
    AddTip(browseLocal, L"Choose a normal Windows file to import into the working vault.");
    AddTip(createVault, L"Create a blank .nth vault with the configured hidden-area size.");
    AddTip(refresh, L"Read the working vault directory and display its current live entries.");
    AddTip(verify, L"Check superblocks, journal bounds, and CRC-32 for every live file.");
    AddTip(folder, L"Create the directory entered in Vault path.");
    AddTip(importFile, L"Import Local file into Vault path, replacing the live entry if it exists.");
    AddTip(exportFile, L"Export Vault path to a normal local file for independent verification.");
    AddTip(rename, L"Rename Vault path to New path.");
    AddTip(deleteEntry, L"Remove Vault path from the live namespace. Old append-only sectors are not reclaimed in this prototype.");

    AddControl(window, L"BUTTON", L"Advanced setup and evidence tools", BS_GROUPBOX,
               335, 685, 940, 105);
    HWND test = AddButton(window, L"Test ATA", 354, 716, 130, ID_ATA_TEST);
    HWND plan = AddButton(window, L"Plan HPA", 493, 716, 130, ID_PLAN);
    HWND offline = AddButton(window, L"Take offline", 632, 716, 130, ID_OFFLINE);
    HWND online = AddButton(window, L"Bring online", 771, 716, 130, ID_ONLINE);
    HWND write = AddButton(window, L"Write vault", 910, 716, 130, ID_WRITE_IMAGE, true);
    HWND conceal = AddButton(window, L"Conceal HPA", 1049, 716, 130, ID_CREATE_HPA, true);
    HWND expose = AddButton(window, L"Expose", 354, 754, 130, ID_RESTORE, true);
    HWND read = AddButton(window, L"Read HPA", 493, 754, 130, ID_READ_IMAGE);
    HWND destroy = AddButton(window, L"Zero / destroy", 632, 754, 150, ID_DESTROY, true);
    AddTip(test, L"Sends ATA IDENTIFY, READ NATIVE MAX, and DCO IDENTIFY. It also fills the ATA serial field automatically.");
    AddTip(plan, L"Read-only layout check. Requires enough unpartitioned space plus a 1 MiB safety gap.");
    AddTip(offline, L"Raw disk and capacity-changing operations require the selected disk to be offline.");
    AddTip(online, L"Bring the prepared Windows volume online. Confirm the HPA is enabled first.");
    AddTip(write, L"Write the entire .nth image to the configured final disk range and verify every byte.");
    AddTip(conceal, L"Issue temporary ATA SET MAX so the final range is hidden from normal Windows capacity.");
    AddTip(expose, L"Restore native ATA capacity so NothingThere can read or update the hidden range.");
    AddTip(read, L"Read the exposed final range into a new local .nth working file.");
    AddTip(destroy, L"Permanently overwrite the configured final range with zeroes and verify it. This cannot be undone.");

    AddControl(window, L"BUTTON", L"Operation output and audit evidence", BS_GROUPBOX,
               335, 800, 940, 125);
    g_output = AddControl(window, L"EDIT",
        L"READY — Start with Detect disks, Test ATA, and Plan HPA.\r\n"
        L"Hover over any button for help. Full results are also saved to nothingthere-gui.log.\r\n",
        WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        354, 828, 899, 78, ID_OUTPUT, WS_EX_CLIENTEDGE);
    g_status = AddControl(window, L"STATIC",
        L"Ready — verify the physical disk before continuing", SS_LEFT,
        22, 936, 1220, 24, ID_STATUS);
}

LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam,
                                 LPARAM lParam) {
    switch (message) {
        case WM_CREATE:
            CreateGuidedInterface(window);
            return 0;
        case WM_DRAWITEM: {
            const auto* draw = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (draw && draw->CtlID == ID_HEADER) {
                FillRect(draw->hDC, &draw->rcItem, g_headerBrush);
                return TRUE;
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }
        case WM_CTLCOLORSTATIC: {
            HWND control = reinterpret_cast<HWND>(lParam);
            if (GetWindowLongPtrW(control, GWLP_USERDATA) == 2) {
                HDC dc = reinterpret_cast<HDC>(wParam);
                SetTextColor(dc, RGB(255, 255, 255));
                SetBkColor(dc, RGB(28, 55, 82));
                return reinterpret_cast<LRESULT>(g_headerBrush);
            }
            return DefWindowProcW(window, message, wParam, lParam);
        }
        case WM_COMMAND:
            if (HIWORD(wParam) == BN_CLICKED)
                HandleCommand(window, LOWORD(wParam));
            return 0;
        case WM_NOTIFY: {
            const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
            if (notification && notification->hwndFrom == g_vaultList &&
                (notification->code == NM_CLICK || notification->code == NM_DBLCLK)) {
                const int selected = ListView_GetNextItem(g_vaultList, -1, LVNI_SELECTED);
                if (selected >= 0) {
                    std::array<wchar_t, 512> path{};
                    ListView_GetItemText(g_vaultList, selected, 0, path.data(),
                                         static_cast<int>(path.size()));
                    SetText(g_vaultPath, path.data());
                }
            }
            return 0;
        }
        case kTaskComplete: {
            std::unique_ptr<TaskResult> result(
                reinterpret_cast<TaskResult*>(lParam));
            const std::wstring output = Utf8ToWide(result->output);
            if (result->exitCode == 0) CaptureAtaSerial(output);
            if (result->parseVaultList && result->exitCode == 0)
                PopulateVaultList(output);
            AppendLog(output);
            const std::wstring conclusion = L"\r\n[exit code " +
                std::to_wstring(result->exitCode) + L"]\r\n";
            AppendLog(conclusion);
            WriteAuditLog(result->display + L"\r\n" + output + conclusion);
            SetBusy(false, result->exitCode == 0 ? L"Completed successfully" :
                                                   L"Operation failed — inspect output");
            if (result->exitCode != 0) {
                ResetGuided();
                MessageBoxW(window, L"The operation did not complete successfully. Inspect the output panel before continuing.",
                            L"NothingThere", MB_OK | MB_ICONWARNING);
            } else if (g_guided.flow != GuidedFlow::None) {
                ContinueGuided(window);
            }
            return 0;
        }
        case WM_CLOSE:
            if (g_busy) {
                MessageBoxW(window, L"Wait for the current operation to finish before closing.",
                            L"NothingThere", MB_OK | MB_ICONINFORMATION);
                return 0;
            }
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            if (g_font) DeleteObject(g_font);
            if (g_titleFont) DeleteObject(g_titleFont);
            if (g_headingFont) DeleteObject(g_headingFont);
            if (g_headerBrush) DeleteObject(g_headerBrush);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window, message, wParam, lParam);
    }
}

bool IsAdministrator() {
    BOOL member = FALSE;
    SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
    PSID administrators = nullptr;
    if (AllocateAndInitializeSid(&authority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0,
                                 &administrators)) {
        CheckTokenMembership(nullptr, administrators, &member);
        FreeSid(administrators);
    }
    return member != FALSE;
}

} // namespace

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE,
                      _In_ LPWSTR, _In_ int showCommand) {
    g_instance = instance;
    INITCOMMONCONTROLSEX controls{sizeof(controls),
                                  ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = WindowProcedure;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(kAppIconResource));
    windowClass.hIconSm = static_cast<HICON>(LoadImageW(
        instance, MAKEINTRESOURCEW(kAppIconResource), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR));
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    windowClass.lpszClassName = L"NothingThereGuiWindow";
    if (!RegisterClassExW(&windowClass)) return 1;

    HWND window = CreateWindowExW(
        0, windowClass.lpszClassName,
        L"NothingThere — Normal Disk + Hidden HPA Vault",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 1310, 1010, nullptr, nullptr, instance, nullptr);
    if (!window) return 2;
    ShowWindow(window, showCommand);
    UpdateWindow(window);

    if (!IsAdministrator()) {
        MessageBoxW(window,
            L"The GUI is not elevated. Filesystem-image functions will work, but physical-disk and HPA operations require Run as administrator.",
            L"Administrator access required for hardware", MB_OK | MB_ICONWARNING);
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}
