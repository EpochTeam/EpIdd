// SPDX-License-Identifier: MS-PL
#pragma once

#define NOMINMAX
// Take the NTSTATUS codes from ntstatus.h rather than the subset in winnt.h,
// otherwise every shared code is defined twice.
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>

// System headers are compiled at /W3: the WDF headers trip /W4 warnings
// (e.g. C4324 structure padding) that are not ours to fix.
#pragma warning(push, 3)
#include <bugcodes.h>
#include <wudfwdm.h>
#include <wdf.h>
#include <iddcx.h>

#include <avrt.h>
#include <d3d11_2.h>
#include <dxgi1_5.h>
#include <wrl.h>
#pragma warning(pop)

#include <memory>

#include "epidd_ioctl.h"

// Debug output, visible with DebugView or a debugger attached to WUDFHost.
void EpIddLog(_Printf_format_string_ const wchar_t* format, ...);
#define EPIDD_LOG(fmt, ...) EpIddLog(L"EpIdd: " fmt L"\n", __VA_ARGS__)

namespace epidd {

// The only mode this driver offers.
inline constexpr DWORD kModeWidth = 1920;
inline constexpr DWORD kModeHeight = 1080;
inline constexpr DWORD kModeRefreshHz = 60;

// Fixed so Windows keeps the monitor's settings (layout, scaling) across
// plug/unplug cycles. {c06b2caa-6370-4adb-b114-a9bdabca723a}
inline constexpr GUID kMonitorContainerId = {
    0xc06b2caa, 0x6370, 0x4adb, {0xb1, 0x14, 0xa9, 0xbd, 0xab, 0xca, 0x72, 0x3a}};

// D3D11 device on the render adapter IddCx picked for a swap chain.
struct Direct3DDevice {
    explicit Direct3DDevice(LUID adapter_luid) : AdapterLuid(adapter_luid) {}
    HRESULT Init();

    LUID AdapterLuid;
    Microsoft::WRL::ComPtr<IDXGIFactory5> DxgiFactory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> Adapter;
    Microsoft::WRL::ComPtr<ID3D11Device> Device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> DeviceContext;
};

// Drains frames from an IddCx swap chain on a dedicated thread.
//
// Frames are released as soon as they are acquired: eprmt captures the
// virtual monitor through Desktop Duplication like any other output, so the
// driver itself does not need the pixels. The swap chain still has to be
// consumed, otherwise the desktop on this monitor stops updating.
class SwapChainProcessor {
public:
    SwapChainProcessor(IDDCX_SWAPCHAIN swap_chain, std::shared_ptr<Direct3DDevice> device,
                       HANDLE new_frame_event);
    ~SwapChainProcessor();

    SwapChainProcessor(const SwapChainProcessor&) = delete;
    SwapChainProcessor& operator=(const SwapChainProcessor&) = delete;

    bool Started() const { return thread_ != nullptr; }

private:
    static DWORD CALLBACK ThreadProc(LPVOID argument);
    void Run();
    void RunCore();

    IDDCX_SWAPCHAIN swap_chain_;
    std::shared_ptr<Direct3DDevice> device_;
    HANDLE new_frame_event_;  // owned by IddCx
    HANDLE terminate_event_ = nullptr;
    HANDLE thread_ = nullptr;
};

class MonitorContext {
public:
    explicit MonitorContext(IDDCX_MONITOR monitor) : monitor_(monitor) {}

    void AssignSwapChain(IDDCX_SWAPCHAIN swap_chain, LUID render_adapter, HANDLE new_frame_event);
    void UnassignSwapChain();

private:
    IDDCX_MONITOR monitor_;
    std::unique_ptr<SwapChainProcessor> processor_;
};

// Per-device state: the IddCx adapter and the (at most one) virtual monitor.
//
// lock_ serializes the IOCTL path against adapter initialization. It must not
// be taken from the swap-chain or mode callbacks, because IddCx may call those
// synchronously while PlugMonitor/UnplugMonitor hold it.
class DeviceContext {
public:
    explicit DeviceContext(WDFDEVICE device) : device_(device) {}

    DeviceContext(const DeviceContext&) = delete;
    DeviceContext& operator=(const DeviceContext&) = delete;

    void InitAdapter();
    void OnAdapterInitFinished(IDDCX_ADAPTER adapter, NTSTATUS status);

    void GetInfo(EPIDD_INFO& info);
    NTSTATUS PlugMonitor(EPIDD_PLUG_OUTPUT& out);
    NTSTATUS UnplugMonitor();

private:
    class Lock {
    public:
        explicit Lock(SRWLOCK& lock) : lock_(lock) { AcquireSRWLockExclusive(&lock_); }
        ~Lock() { ReleaseSRWLockExclusive(&lock_); }
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;

    private:
        SRWLOCK& lock_;
    };

    WDFDEVICE device_;
    SRWLOCK lock_ = SRWLOCK_INIT;
    IDDCX_ADAPTER adapter_ = nullptr;
    bool adapter_init_started_ = false;
    bool adapter_ready_ = false;
    IDDCX_MONITOR monitor_ = nullptr;
    UINT target_id_ = 0;
    LUID os_adapter_luid_ = {};
};

}  // namespace epidd
