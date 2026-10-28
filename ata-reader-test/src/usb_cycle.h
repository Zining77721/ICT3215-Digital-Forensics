#pragma once
#include "ata_transport.h"
#include <setupapi.h>
#include <cfgmgr32.h>
#include <usbioctl.h>
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")

namespace {
constexpr GUID kCycleDiskInterface{0x53f56307,0xb6bf,0x11d0,{0x94,0xf2,0x00,0xa0,0xc9,0x1e,0xfb,0x8b}};
constexpr GUID kCycleHubInterface{0xf18a0e88,0xc30c,0x11d0,{0x88,0x15,0x00,0xa0,0xc9,0x06,0xbe,0xd8}};

struct CycleInterface { DEVINST node{}; std::wstring path; };
struct UsbCyclePlan { DEVINST disk{}, bridge{}, hub{}; std::wstring hubPath, bridgeId, driverKey; ULONG port{}; };

std::optional<std::vector<CycleInterface>> CycleInterfaces(const GUID& guid) {
    HDEVINFO list = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (list == INVALID_HANDLE_VALUE) return std::nullopt;
    std::vector<CycleInterface> result;
    bool okay = true;
    for (DWORD i = 0;; ++i) {
        SP_DEVICE_INTERFACE_DATA entry{}; entry.cbSize = sizeof(entry);
        if (!SetupDiEnumDeviceInterfaces(list, nullptr, &guid, i, &entry)) {
            okay = GetLastError() == ERROR_NO_MORE_ITEMS; break;
        }
        DWORD size = 0;
        SetupDiGetDeviceInterfaceDetailW(list, &entry, nullptr, 0, &size, nullptr);
        if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) || size > 65536) { okay=false; break; }
        std::vector<BYTE> buffer(size);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
        detail->cbSize = sizeof(*detail);
        SP_DEVINFO_DATA device{}; device.cbSize = sizeof(device);
        if (!SetupDiGetDeviceInterfaceDetailW(list, &entry, detail, size, nullptr, &device)) { okay=false; break; }
        result.push_back({device.DevInst, detail->DevicePath});
    }
    SetupDiDestroyDeviceInfoList(list);
    if (!okay) return std::nullopt;
    return result;
}

std::wstring CycleNodeId(DEVINST node) {
    WCHAR id[MAX_DEVICE_ID_LEN]{};
    return CM_Get_Device_IDW(node, id, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS ? id : L"";
}

std::wstring CycleNodeProperty(DEVINST node, ULONG property) {
    WCHAR value[1024]{}; ULONG size=sizeof(value), type=0;
    if (CM_Get_DevNode_Registry_PropertyW(node, property, &type, value, &size, 0) != CR_SUCCESS ||
        type != REG_SZ || size < sizeof(WCHAR) || size > sizeof(value)) return {};
    value[1023] = 0;
    return value;
}

bool CycleDescendsFrom(DEVINST node, DEVINST ancestor) {
    for (unsigned depth=0; depth<32; ++depth) {
        if (node == ancestor) return true;
        DEVINST parent{};
        if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS || parent == node) return false;
        node = parent;
    }
    return false;
}

std::wstring CyclePortDriverKey(HANDLE hub, ULONG port) {
    std::array<BYTE,4096> buffer{};
    auto* name = reinterpret_cast<USB_NODE_CONNECTION_DRIVERKEY_NAME*>(buffer.data());
    name->ConnectionIndex = port;
    DWORD returned = 0;
    if (!DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_DRIVERKEY_NAME,
        name, sizeof(*name), buffer.data(), static_cast<DWORD>(buffer.size()), &returned, nullptr) ||
        name->ActualLength <= offsetof(USB_NODE_CONNECTION_DRIVERKEY_NAME, DriverKeyName) ||
        name->ActualLength > buffer.size() || returned < name->ActualLength) return {};
    const auto count = (name->ActualLength - offsetof(USB_NODE_CONNECTION_DRIVERKEY_NAME, DriverKeyName)) / sizeof(WCHAR);
    const auto* end = std::find(name->DriverKeyName, name->DriverKeyName + count, L'\0');
    if (end == name->DriverKeyName + count) return {};
    return std::wstring(name->DriverKeyName, static_cast<std::size_t>(end-name->DriverKeyName));
}

bool CyclePortIsLeaf(HANDLE hub, ULONG port) {
    std::array<BYTE,4096> buffer{};
    auto* connection = reinterpret_cast<USB_NODE_CONNECTION_INFORMATION_EX*>(buffer.data());
    connection->ConnectionIndex=port;
    DWORD returned=0;
    return DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX,
        connection, sizeof(*connection), buffer.data(), static_cast<DWORD>(buffer.size()), &returned, nullptr) &&
        returned >= sizeof(*connection) && connection->ConnectionStatus == DeviceConnected && !connection->DeviceIsHub;
}

std::optional<UsbCyclePlan> FindUsbCyclePlan(unsigned number) {
    const auto disks = CycleInterfaces(kCycleDiskInterface);
    if (!disks) return std::nullopt;
    std::optional<DEVINST> diskNode;
    for (const auto& disk : *disks) {
        HANDLE h=CreateFileW(disk.path.c_str(), 0, FILE_SHARE_READ|FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        STORAGE_DEVICE_NUMBER value{}; DWORD returned=0;
        const bool match=DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0,
            &value, sizeof(value), &returned, nullptr) && returned >= sizeof(value) &&
            value.DeviceType == FILE_DEVICE_DISK && value.DeviceNumber == number;
        CloseHandle(h);
        if (match) { if (diskNode) return std::nullopt; diskNode=disk.node; }
    }
    if (!diskNode) return std::nullopt;
    UsbCyclePlan plan{}; plan.disk=*diskNode;
    DEVINST node=*diskNode;
    for (unsigned depth=0; depth<16; ++depth) {
        const auto id=CycleNodeId(node);
        if (id.rfind(L"USB\\VID_",0) == 0) {
            // Do not reset composite devices, hubs, controllers, or a multi-LUN bridge.
            const auto service=CycleNodeProperty(node, CM_DRP_SERVICE);
            if (id.find(L"&MI_") != std::wstring::npos ||
                (_wcsicmp(service.c_str(),L"UASPStor") && _wcsicmp(service.c_str(),L"USBSTOR"))) return std::nullopt;
            plan.bridge=node; plan.bridgeId=id;
            plan.driverKey=CycleNodeProperty(node, CM_DRP_DRIVER);
            if (plan.driverKey.empty() || CM_Get_Parent(&plan.hub,node,0) != CR_SUCCESS) return std::nullopt;
            break;
        }
        DEVINST parent{};
        if (CM_Get_Parent(&parent,node,0) != CR_SUCCESS) return std::nullopt;
        node=parent;
    }
    if (plan.bridgeId.empty()) return std::nullopt;
    unsigned descendants=0;
    for (const auto& disk : *disks) if (CycleDescendsFrom(disk.node,plan.bridge)) ++descendants;
    if (descendants != 1) return std::nullopt;
    const auto hubs=CycleInterfaces(kCycleHubInterface);
    if (!hubs) return std::nullopt;
    for (const auto& hub : *hubs) if (hub.node == plan.hub) {
        if (!plan.hubPath.empty()) return std::nullopt;
        plan.hubPath=hub.path;
    }
    if (plan.hubPath.empty()) return std::nullopt;
    HANDLE hub=CreateFileW(plan.hubPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ|FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, 0, nullptr);
    if (hub == INVALID_HANDLE_VALUE) return std::nullopt;
    USB_NODE_INFORMATION information{}; information.NodeType=UsbHub; DWORD returned=0;
    const bool queried=DeviceIoControl(hub,IOCTL_USB_GET_NODE_INFORMATION,&information,sizeof(information),
        &information,sizeof(information),&returned,nullptr) && returned >= sizeof(information);
    if (queried) for (ULONG port=1; port<=information.u.HubInformation.HubDescriptor.bNumberOfPorts; ++port) {
        const auto key=CyclePortDriverKey(hub,port);
        if (!key.empty() && !_wcsicmp(key.c_str(),plan.driverKey.c_str()) && CyclePortIsLeaf(hub,port)) {
            if (plan.port) { plan.port=0; break; }
            plan.port=port;
        }
    }
    CloseHandle(hub);
    if (!plan.port) return std::nullopt;
    return plan;
}

int CycleUsbDisk(unsigned number, const std::string& serial, std::uint64_t expectedBytes, bool inspectOnly) {
    HANDLE disk=CreateFileW(PhysicalDrivePath(number).c_str(),GENERIC_READ|GENERIC_WRITE,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
    if (disk == INVALID_HANDLE_VALUE) {
        std::cerr << "Cannot validate disk for USB cycle: " << WindowsErrorMessage(GetLastError()) << ". Run elevated.\n";
        return 120;
    }
    const auto bus=QueryBusType(disk);
    alignas(4096) std::array<UCHAR,kIdentifySize> identify{};
    const bool valid=bus && *bus == BusTypeUsb && !IsWindowsSystemDisk(number) &&
        (inspectOnly || IsDiskOffline(disk)) && RunIdentify(disk,identify) &&
        NormalizeSerialForComparison(IdentifyString(identify,10,10)) == NormalizeSerialForComparison(serial) &&
        CurrentAddressableSectors(identify)*512 == expectedBytes;
    if (!valid) { CloseHandle(disk); std::cerr << "REFUSED: USB cycle identity, offline state or ATA capacity validation failed.\n"; return 121; }
    const auto plan=FindUsbCyclePlan(number);
    if (!plan) { CloseHandle(disk); std::cerr << "REFUSED: no unambiguous single-disk USB storage port could be mapped. Reconnect manually.\n"; return 122; }
    std::wcout << L"USB cycle target: " << plan->bridgeId << L", hub port " << plan->port << L"\n";
    if (inspectOnly) { CloseHandle(disk); std::cout << "USB CYCLE PLAN PASS - read-only; no port cycle requested.\n"; return 0; }
    // Obtain the already-validated parent hub, and recheck the exact connected
    // driver key before issuing the port-scoped request. Never reset the hub itself.
    HANDLE hub=CreateFileW(plan->hubPath.c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
        nullptr,OPEN_EXISTING,0,nullptr);
    if (hub == INVALID_HANDLE_VALUE) { CloseHandle(disk); return 123; }
    const auto key=CyclePortDriverKey(hub,plan->port);
    if (key.empty() || _wcsicmp(key.c_str(),plan->driverKey.c_str()) || !CyclePortIsLeaf(hub,plan->port) ||
        !IsDiskOffline(disk)) {
        CloseHandle(hub); CloseHandle(disk); std::cerr << "REFUSED: USB target changed before cycle.\n"; return 124;
    }
    // All physical-disk handles must be released before the logical disconnect.
    CloseHandle(disk);
    USB_CYCLE_PORT_PARAMS parameters{}; parameters.ConnectionIndex=plan->port;
    DWORD returned=0;
    std::cout << "NTH_USB_CYCLE_REQUESTED\n" << std::flush;
    const bool okay=DeviceIoControl(hub,IOCTL_USB_HUB_CYCLE_PORT,&parameters,sizeof(parameters),
        &parameters,sizeof(parameters),&returned,nullptr) != FALSE;
    const auto error=okay ? ERROR_SUCCESS : GetLastError();
    CloseHandle(hub);
    if (!okay || parameters.StatusReturned != 0) {
        std::cerr << "USB port cycle did not confirm success: Windows " << error << ", USB " << parameters.StatusReturned << ".\n";
        return 125;
    }
    std::cout << "USB port cycle accepted. Re-identify the disk; its number may change.\n";
    return 0;
}
} // namespace
