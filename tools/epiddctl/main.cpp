// SPDX-License-Identifier: MS-PL
// epiddctl: install/remove the EpIdd device and plug/unplug its monitor.
//
//   epiddctl install <path\to\EpIdd.inf>
//   epiddctl uninstall
//   epiddctl info
//   epiddctl plug
//   epiddctl unplug
//
// Must run elevated. The plug path doubles as reference code for eprmt:
// open the interface, send IOCTL_EPIDD_PLUG_MONITOR, then map the returned
// adapter LUID + target ID to a GDI device name with QueryDisplayConfig.

#define NOMINMAX
#include <windows.h>

#include <cfgmgr32.h>
#include <devguid.h>
#include <newdev.h>
#include <setupapi.h>

#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "epidd_ioctl.h"

namespace {

void PrintLastError(const wchar_t* what) {
    DWORD error = GetLastError();
    wchar_t* message = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, error, 0, reinterpret_cast<wchar_t*>(&message), 0, nullptr);
    fwprintf(stderr, L"%ls failed: 0x%08lX %ls", what, error, message ? message : L"\n");
    LocalFree(message);
}

class DevInfoList {
public:
    explicit DevInfoList(HDEVINFO set) : set_(set) {}
    ~DevInfoList() {
        if (valid()) SetupDiDestroyDeviceInfoList(set_);
    }
    DevInfoList(const DevInfoList&) = delete;
    DevInfoList& operator=(const DevInfoList&) = delete;

    bool valid() const { return set_ != INVALID_HANDLE_VALUE; }
    HDEVINFO get() const { return set_; }

private:
    HDEVINFO set_;
};

class Handle {
public:
    explicit Handle(HANDLE h = INVALID_HANDLE_VALUE) : h_(h) {}
    ~Handle() {
        if (valid()) CloseHandle(h_);
    }
    Handle(Handle&& other) noexcept : h_(other.h_) { other.h_ = INVALID_HANDLE_VALUE; }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;

    bool valid() const { return h_ != INVALID_HANDLE_VALUE && h_ != nullptr; }
    HANDLE get() const { return h_; }

private:
    HANDLE h_;
};

bool HasHardwareId(HDEVINFO set, SP_DEVINFO_DATA& dev, const wchar_t* wanted) {
    DWORD size = 0;
    SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, nullptr, nullptr, 0, &size);
    if (size == 0) return false;
    std::vector<wchar_t> ids(size / sizeof(wchar_t) + 2, L'\0');
    if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, nullptr,
                                           reinterpret_cast<BYTE*>(ids.data()), size, nullptr)) {
        return false;
    }
    for (const wchar_t* id = ids.data(); *id; id += wcslen(id) + 1) {
        if (_wcsicmp(id, wanted) == 0) return true;
    }
    return false;
}

// Calls fn(set, dev) for every Display-class device (present or not) whose
// hardware IDs include EPIDD_HARDWARE_ID. Returns the number of matches.
template <typename Fn>
int ForEachEpIddDevice(Fn fn) {
    DevInfoList set(SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, 0));
    if (!set.valid()) {
        PrintLastError(L"SetupDiGetClassDevs");
        return -1;
    }
    int count = 0;
    SP_DEVINFO_DATA dev = {sizeof(dev)};
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set.get(), i, &dev); ++i) {
        if (HasHardwareId(set.get(), dev, EPIDD_HARDWARE_ID)) {
            ++count;
            fn(set.get(), dev);
        }
    }
    return count;
}

int Install(const wchar_t* inf_arg) {
    wchar_t inf[MAX_PATH];
    if (!GetFullPathNameW(inf_arg, MAX_PATH, inf, nullptr)) {
        PrintLastError(L"GetFullPathName");
        return 1;
    }

    GUID class_guid;
    wchar_t class_name[MAX_CLASS_NAME_LEN];
    if (!SetupDiGetINFClassW(inf, &class_guid, class_name, MAX_CLASS_NAME_LEN, nullptr)) {
        PrintLastError(L"SetupDiGetINFClass");
        return 1;
    }

    const int existing = ForEachEpIddDevice([](HDEVINFO, SP_DEVINFO_DATA&) {});
    if (existing < 0) return 1;

    // Create the root-enumerated device node once; reinstalling only updates
    // the driver on it.
    const bool create = existing == 0;
    DevInfoList created(create ? SetupDiCreateDeviceInfoList(&class_guid, nullptr) : INVALID_HANDLE_VALUE);
    SP_DEVINFO_DATA created_dev = {sizeof(created_dev)};
    if (create) {
        if (!created.valid()) {
            PrintLastError(L"SetupDiCreateDeviceInfoList");
            return 1;
        }
        if (!SetupDiCreateDeviceInfoW(created.get(), class_name, &class_guid, nullptr, nullptr, DICD_GENERATE_ID,
                                      &created_dev)) {
            PrintLastError(L"SetupDiCreateDeviceInfo");
            return 1;
        }
        // REG_MULTI_SZ: the ID followed by two terminators.
        std::wstring hwid = EPIDD_HARDWARE_ID;
        hwid.push_back(L'\0');
        hwid.push_back(L'\0');
        if (!SetupDiSetDeviceRegistryPropertyW(created.get(), &created_dev, SPDRP_HARDWAREID,
                                               reinterpret_cast<const BYTE*>(hwid.data()),
                                               static_cast<DWORD>(hwid.size() * sizeof(wchar_t)))) {
            PrintLastError(L"SetupDiSetDeviceRegistryProperty");
            return 1;
        }
        if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, created.get(), &created_dev)) {
            PrintLastError(L"DIF_REGISTERDEVICE");
            return 1;
        }
        wprintf(L"Created device node %ls\n", EPIDD_HARDWARE_ID);
    }

    BOOL reboot = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, EPIDD_HARDWARE_ID, inf, INSTALLFLAG_FORCE, &reboot)) {
        PrintLastError(L"UpdateDriverForPlugAndPlayDevices");
        if (create) {
            // Do not leave a driverless device node behind.
            SetupDiCallClassInstaller(DIF_REMOVE, created.get(), &created_dev);
        }
        return 1;
    }
    wprintf(L"Driver installed%ls\n", reboot ? L" (reboot required)" : L"");
    return 0;
}

int Uninstall() {
    bool failed = false;
    const int count = ForEachEpIddDevice([&](HDEVINFO set, SP_DEVINFO_DATA& dev) {
        BOOL reboot = FALSE;
        if (DiUninstallDevice(nullptr, set, &dev, 0, &reboot)) {
            wprintf(L"Removed device%ls\n", reboot ? L" (reboot required)" : L"");
        } else {
            PrintLastError(L"DiUninstallDevice");
            failed = true;
        }
    });
    if (count < 0) return 1;
    if (count == 0) wprintf(L"No EpIdd device found\n");
    wprintf(L"The driver package stays in the driver store; remove it with\n"
            L"  pnputil /enum-drivers   (find the oemNN.inf for EpIdd.inf)\n"
            L"  pnputil /delete-driver oemNN.inf\n");
    return failed ? 1 : 0;
}

Handle OpenControlDevice() {
    for (;;) {
        ULONG chars = 0;
        CONFIGRET cr = CM_Get_Device_Interface_List_SizeW(
            &chars, const_cast<GUID*>(&GUID_DEVINTERFACE_EPIDD), nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (cr != CR_SUCCESS) {
            fwprintf(stderr, L"CM_Get_Device_Interface_List_Size failed: %lu\n", cr);
            return Handle();
        }
        std::vector<wchar_t> list(chars + 1, L'\0');
        cr = CM_Get_Device_Interface_ListW(const_cast<GUID*>(&GUID_DEVINTERFACE_EPIDD), nullptr, list.data(),
                                           static_cast<ULONG>(list.size()), CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (cr == CR_BUFFER_SMALL) continue;  // an interface arrived meanwhile
        if (cr != CR_SUCCESS) {
            fwprintf(stderr, L"CM_Get_Device_Interface_List failed: %lu\n", cr);
            return Handle();
        }
        if (list[0] == L'\0') {
            fwprintf(stderr, L"EpIdd device not found (is the driver installed and started?)\n");
            return Handle();
        }
        Handle h(CreateFileW(list.data(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, 0, nullptr));
        if (!h.valid()) PrintLastError(L"CreateFile");
        return h;
    }
}

bool Ioctl(HANDLE h, DWORD code, void* out, DWORD out_size, const wchar_t* what) {
    DWORD bytes = 0;
    if (!DeviceIoControl(h, code, nullptr, 0, out, out_size, &bytes, nullptr)) {
        PrintLastError(what);
        return false;
    }
    return true;
}

// Finds the active path driven by (adapter, target) and returns its GDI
// device name, e.g. \\.\DISPLAY3. Empty if the path is not active (yet).
std::wstring FindGdiName(LUID adapter, UINT32 target) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG rc;
    do {
        UINT32 path_count = 0, mode_count = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS) {
            return {};
        }
        paths.resize(path_count);
        modes.resize(mode_count);
        rc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(),
                                nullptr);
        paths.resize(path_count);
    } while (rc == ERROR_INSUFFICIENT_BUFFER);
    if (rc != ERROR_SUCCESS) return {};

    for (const auto& path : paths) {
        if (path.targetInfo.adapterId.LowPart != adapter.LowPart ||
            path.targetInfo.adapterId.HighPart != adapter.HighPart || path.targetInfo.id != target) {
            continue;
        }
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = path.sourceInfo.adapterId;
        source.header.id = path.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS) {
            return source.viewGdiDeviceName;
        }
    }
    return {};
}

int Info() {
    Handle h = OpenControlDevice();
    if (!h.valid()) return 1;
    EPIDD_INFO info = {};
    if (!Ioctl(h.get(), IOCTL_EPIDD_GET_INFO, &info, sizeof(info), L"IOCTL_EPIDD_GET_INFO")) return 1;
    wprintf(L"protocol version : %u\n", info.ProtocolVersion);
    wprintf(L"IddCx version    : 0x%04X\n", info.IddCxVersion);
    wprintf(L"adapter ready    : %ls\n", info.AdapterReady ? L"yes" : L"no");
    wprintf(L"monitor plugged  : %ls\n", info.MonitorPlugged ? L"yes" : L"no");
    return 0;
}

int Plug() {
    Handle h = OpenControlDevice();
    if (!h.valid()) return 1;
    EPIDD_PLUG_OUTPUT out = {};
    if (!Ioctl(h.get(), IOCTL_EPIDD_PLUG_MONITOR, &out, sizeof(out), L"IOCTL_EPIDD_PLUG_MONITOR")) return 1;
    wprintf(L"Monitor plugged: adapter LUID %08lX:%08lX, target %u\n", static_cast<unsigned long>(out.AdapterLuid.HighPart),
            out.AdapterLuid.LowPart, out.TargetId);

    // Windows activates the new path asynchronously.
    for (int i = 0; i < 50; ++i) {
        std::wstring name = FindGdiName(out.AdapterLuid, out.TargetId);
        if (!name.empty()) {
            wprintf(L"Active as %ls\n", name.c_str());
            return 0;
        }
        Sleep(100);
    }
    wprintf(L"Path not active after 5 s (check Settings > Display, or extend the desktop)\n");
    return 0;
}

int Unplug() {
    Handle h = OpenControlDevice();
    if (!h.valid()) return 1;
    if (!Ioctl(h.get(), IOCTL_EPIDD_UNPLUG_MONITOR, nullptr, 0, L"IOCTL_EPIDD_UNPLUG_MONITOR")) return 1;
    wprintf(L"Monitor unplugged\n");
    return 0;
}

int Usage() {
    fwprintf(stderr,
             L"usage: epiddctl install <EpIdd.inf>\n"
             L"       epiddctl uninstall\n"
             L"       epiddctl info | plug | unplug\n");
    return 2;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return Usage();
    const wchar_t* cmd = argv[1];
    if (_wcsicmp(cmd, L"install") == 0) return argc == 3 ? Install(argv[2]) : Usage();
    if (_wcsicmp(cmd, L"uninstall") == 0) return Uninstall();
    if (_wcsicmp(cmd, L"info") == 0) return Info();
    if (_wcsicmp(cmd, L"plug") == 0) return Plug();
    if (_wcsicmp(cmd, L"unplug") == 0) return Unplug();
    return Usage();
}
