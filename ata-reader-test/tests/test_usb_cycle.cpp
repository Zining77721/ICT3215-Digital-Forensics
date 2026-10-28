// Intercept every discovery/open/ioctl used by FindUsbCyclePlan. No real USB
// devices or physical disks are enumerated, opened or cycled by these tests.
#include "../src/ata_transport.h"
#include <setupapi.h>
#include <cfgmgr32.h>
#include <usbioctl.h>
#include <cstring>
#include <stdexcept>
HDEVINFO WINAPI FakeClassDevs(const GUID*,PCWSTR,HWND,DWORD);
BOOL WINAPI FakeEnumInterfaces(HDEVINFO,PSP_DEVINFO_DATA,const GUID*,DWORD,PSP_DEVICE_INTERFACE_DATA);
BOOL WINAPI FakeInterfaceDetail(HDEVINFO,PSP_DEVICE_INTERFACE_DATA,PSP_DEVICE_INTERFACE_DETAIL_DATA_W,DWORD,PDWORD,PSP_DEVINFO_DATA);
BOOL WINAPI FakeDestroyList(HDEVINFO);
CONFIGRET WINAPI FakeNodeId(DEVINST,PWSTR,ULONG,ULONG);
CONFIGRET WINAPI FakeNodeProperty(DEVINST,ULONG,PULONG,PVOID,PULONG,ULONG);
CONFIGRET WINAPI FakeParent(PDEVINST,DEVINST,ULONG);
HANDLE WINAPI FakeOpen(PCWSTR,DWORD,DWORD,LPSECURITY_ATTRIBUTES,DWORD,DWORD,HANDLE);
BOOL WINAPI FakeClose(HANDLE);
BOOL WINAPI FakeControl(HANDLE,DWORD,LPVOID,DWORD,LPVOID,DWORD,LPDWORD,LPOVERLAPPED);
#define SetupDiGetClassDevsW FakeClassDevs
#define SetupDiEnumDeviceInterfaces FakeEnumInterfaces
#define SetupDiGetDeviceInterfaceDetailW FakeInterfaceDetail
#define SetupDiDestroyDeviceInfoList FakeDestroyList
#define CM_Get_Device_IDW FakeNodeId
#define CM_Get_DevNode_Registry_PropertyW FakeNodeProperty
#define CM_Get_Parent FakeParent
#define CreateFileW FakeOpen
#define CloseHandle FakeClose
#define DeviceIoControl FakeControl
#include "../src/usb_cycle.h"
#undef SetupDiGetClassDevsW
#undef SetupDiEnumDeviceInterfaces
#undef SetupDiGetDeviceInterfaceDetailW
#undef SetupDiDestroyDeviceInfoList
#undef CM_Get_Device_IDW
#undef CM_Get_DevNode_Registry_PropertyW
#undef CM_Get_Parent
#undef CreateFileW
#undef CloseHandle
#undef DeviceIoControl

namespace {
std::string mode;
bool unrelated=false;
void Check(bool condition,const char* message) { if (!condition) throw std::runtime_error(message); }
HANDLE Handle(unsigned value) { return reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(value)); }
std::vector<DEVINST> DiskNodes() {
    std::vector<DEVINST> nodes{100};
    if (mode=="multi") nodes.push_back(101);
    if (unrelated) nodes.push_back(110);
    return nodes;
}
}
HDEVINFO WINAPI FakeClassDevs(const GUID* guid,PCWSTR,HWND,DWORD) { return Handle(guid->Data1==kCycleDiskInterface.Data1 ? 1 : 2); }
BOOL WINAPI FakeEnumInterfaces(HDEVINFO list,PSP_DEVINFO_DATA,const GUID*,DWORD index,PSP_DEVICE_INTERFACE_DATA entry) {
    const auto count=list==Handle(1) ? DiskNodes().size() : (mode=="nohub" ? 0u : 1u);
    if (index>=count) { SetLastError(ERROR_NO_MORE_ITEMS); return FALSE; }
    entry->Reserved=index;
    return TRUE;
}
BOOL WINAPI FakeInterfaceDetail(HDEVINFO list,PSP_DEVICE_INTERFACE_DATA entry,
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail,DWORD,PDWORD required,PSP_DEVINFO_DATA device) {
    if (required) *required=1024;
    if (!detail) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    const auto node=list==Handle(1) ? DiskNodes()[entry->Reserved] : 300;
    device->DevInst=node;
    const auto path=node==300 ? L"hub" : node==100 ? L"disk1" : node==101 ? L"disk2" : L"unrelated";
    wcscpy_s(detail->DevicePath,128,path);
    return TRUE;
}
BOOL WINAPI FakeDestroyList(HDEVINFO) { return TRUE; }
CONFIGRET WINAPI FakeNodeId(DEVINST node,PWSTR value,ULONG size,ULONG) {
    const auto id=node==200 ? L"USB\\VID_152D&PID_576B\\FIXTURE" : node==210 ? L"USB\\VID_OTHER\\OTHER" : L"SCSI\\DISK";
    wcscpy_s(value,size,id); return CR_SUCCESS;
}
CONFIGRET WINAPI FakeNodeProperty(DEVINST,ULONG property,PULONG type,PVOID buffer,PULONG size,ULONG) {
    const std::wstring value=property==CM_DRP_DRIVER ? L"selected-driver-key" : mode=="composite" ? L"usbccgp" : L"UASPStor";
    const auto bytes=static_cast<ULONG>((value.size()+1)*sizeof(WCHAR));
    if (*size<bytes) return CR_BUFFER_SMALL;
    *type=REG_SZ; *size=bytes; std::memcpy(buffer,value.c_str(),bytes); return CR_SUCCESS;
}
CONFIGRET WINAPI FakeParent(PDEVINST parent,DEVINST node,ULONG) {
    if (node==100 || node==101) *parent=200;
    else if (node==110) *parent=210;
    else if (node==200 || node==210) *parent=300;
    else return CR_NO_SUCH_DEVNODE;
    return CR_SUCCESS;
}
HANDLE WINAPI FakeOpen(PCWSTR path,DWORD,DWORD,LPSECURITY_ATTRIBUTES,DWORD,DWORD,HANDLE) {
    if (!wcscmp(path,L"disk1")) return Handle(11);
    if (!wcscmp(path,L"disk2")) return Handle(12);
    if (!wcscmp(path,L"unrelated")) return Handle(17);
    if (!wcscmp(path,L"hub")) return Handle(20);
    throw std::runtime_error("Unexpected device opened by discovery");
}
BOOL WINAPI FakeClose(HANDLE) { return TRUE; }
BOOL WINAPI FakeControl(HANDLE device,DWORD code,LPVOID input,DWORD,LPVOID output,DWORD,LPDWORD returned,LPOVERLAPPED) {
    if (code==IOCTL_STORAGE_GET_DEVICE_NUMBER) {
        auto& value=*static_cast<STORAGE_DEVICE_NUMBER*>(output);
        value.DeviceType=FILE_DEVICE_DISK;
        value.DeviceNumber=device==Handle(11) ? 1 : device==Handle(12) ? 2 : 7;
        *returned=sizeof(value); return TRUE;
    }
    Check(device==Handle(20),"Hub query sent to an unrelated device");
    if (code==IOCTL_USB_GET_NODE_INFORMATION) {
        auto& value=*static_cast<USB_NODE_INFORMATION*>(output);
        value.u.HubInformation.HubDescriptor.bNumberOfPorts=4;
        *returned=sizeof(value); return TRUE;
    }
    if (code==IOCTL_USB_GET_NODE_CONNECTION_DRIVERKEY_NAME) {
        const auto port=static_cast<USB_NODE_CONNECTION_DRIVERKEY_NAME*>(input)->ConnectionIndex;
        const std::wstring key=mode!="wrongkey" && (port==3 || (mode=="ambiguous" && port==4)) ? L"selected-driver-key" : L"unrelated-key";
        auto& value=*static_cast<USB_NODE_CONNECTION_DRIVERKEY_NAME*>(output);
        value.ActualLength=static_cast<ULONG>(offsetof(USB_NODE_CONNECTION_DRIVERKEY_NAME,DriverKeyName)+(key.size()+1)*sizeof(WCHAR));
        std::memcpy(value.DriverKeyName,key.c_str(),(key.size()+1)*sizeof(WCHAR));
        *returned=value.ActualLength; return TRUE;
    }
    if (code==IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX) {
        auto& value=*static_cast<USB_NODE_CONNECTION_INFORMATION_EX*>(output);
        value.ConnectionStatus=DeviceConnected;
        value.DeviceIsHub=mode=="hub";
        *returned=sizeof(value); return TRUE;
    }
    throw std::runtime_error("Discovery attempted a USB cycle or unexpected ioctl");
}
int main() {
    try {
        const auto plan=FindUsbCyclePlan(1);
        Check(plan && plan->port==3 && plan->bridge==200 && plan->hub==300,"Incorrect exact USB port mapping");
        unrelated=true;
        Check(FindUsbCyclePlan(1).has_value(),"Unrelated disks incorrectly prevented targeted mapping");
        Check(!FindUsbCyclePlan(9),"Wrong physical disk number was accepted");
        unrelated=false;
        for (const std::string refusal : {"multi","nohub","composite","wrongkey","ambiguous","hub"}) {
            mode=refusal;
            Check(!FindUsbCyclePlan(1),"Unsafe or ambiguous USB topology was accepted");
        }
        std::cout << "ALL USB MAPPING TESTS PASSED - exact port, unrelated devices, multi-LUN, composite, hub and ambiguity guards\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
