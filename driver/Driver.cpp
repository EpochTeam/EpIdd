// SPDX-License-Identifier: MS-PL
/*
 * EpIdd: IddCx indirect display driver that provides one virtual 1920x1080@60
 * monitor for eprmt on headless machines.
 *
 * Adapted from the Microsoft IddSampleDriver, Copyright (c) Microsoft
 * Corporation, licensed under the Microsoft Public License (MS-PL):
 * https://github.com/microsoft/Windows-driver-samples/tree/main/video/IndirectDisplay
 *
 * Targets IddCx 1.3 (Windows 10 1809 / Windows Server 2019) and later. Only
 * IddCx 1.3 DDIs are used, so no runtime availability checks are needed.
 */

#include "Driver.h"

#include <cstdarg>
#include <cwchar>
#include <new>

#include "Edid.h"

using namespace epidd;
using Microsoft::WRL::ComPtr;

void EpIddLog(const wchar_t* format, ...) {
    wchar_t buffer[512];
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(buffer, _TRUNCATE, format, args);
    va_end(args);
    OutputDebugStringW(buffer);
}

#pragma region WDF contexts

// Kept at namespace scope with external linkage: WDF_DECLARE_CONTEXT_TYPE
// emits a selectany type-info object for each of them.

// Owns the DeviceContext; attached to the WDFDEVICE.
struct DeviceContextWrapper {
    DeviceContext* pContext;
};

// Non-owning back pointer; attached to the IDDCX_ADAPTER.
struct AdapterContextWrapper {
    DeviceContext* pContext;
};

// Owns the MonitorContext; attached to the IDDCX_MONITOR.
struct MonitorContextWrapper {
    MonitorContext* pContext;
};

WDF_DECLARE_CONTEXT_TYPE(DeviceContextWrapper);
WDF_DECLARE_CONTEXT_TYPE(AdapterContextWrapper);
WDF_DECLARE_CONTEXT_TYPE(MonitorContextWrapper);

#pragma endregion

#pragma region Mode helpers

namespace {

void FillSignalInfo(DISPLAYCONFIG_VIDEO_SIGNAL_INFO& mode, DWORD width, DWORD height, DWORD vsync,
                    bool monitor_mode) {
    mode.totalSize.cx = mode.activeSize.cx = width;
    mode.totalSize.cy = mode.activeSize.cy = height;
    // See DISPLAYCONFIG_VIDEO_SIGNAL_INFO: monitor modes use divider 0,
    // target modes 1.
    mode.AdditionalSignalInfo.vSyncFreqDivider = monitor_mode ? 0 : 1;
    mode.AdditionalSignalInfo.videoStandard = 255;
    mode.vSyncFreq.Numerator = vsync;
    mode.vSyncFreq.Denominator = 1;
    mode.hSyncFreq.Numerator = vsync * height;
    mode.hSyncFreq.Denominator = 1;
    mode.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    mode.pixelRate = static_cast<UINT64>(vsync) * width * height;
}

IDDCX_MONITOR_MODE MakeMonitorMode(IDDCX_MONITOR_MODE_ORIGIN origin) {
    IDDCX_MONITOR_MODE mode = {};
    mode.Size = sizeof(mode);
    mode.Origin = origin;
    FillSignalInfo(mode.MonitorVideoSignalInfo, kModeWidth, kModeHeight, kModeRefreshHz, true);
    return mode;
}

IDDCX_TARGET_MODE MakeTargetMode() {
    IDDCX_TARGET_MODE mode = {};
    mode.Size = sizeof(mode);
    FillSignalInfo(mode.TargetVideoSignalInfo.targetVideoSignalInfo, kModeWidth, kModeHeight,
                   kModeRefreshHz, false);
    return mode;
}

}  // namespace

#pragma endregion

#pragma region DDI declarations

extern "C" DRIVER_INITIALIZE DriverEntry;

EVT_WDF_DRIVER_DEVICE_ADD EpIddDeviceAdd;
EVT_WDF_DEVICE_D0_ENTRY EpIddDeviceD0Entry;
EVT_IDD_CX_DEVICE_IO_CONTROL EpIddDeviceIoControl;
EVT_IDD_CX_ADAPTER_INIT_FINISHED EpIddAdapterInitFinished;
EVT_IDD_CX_ADAPTER_COMMIT_MODES EpIddAdapterCommitModes;
EVT_IDD_CX_PARSE_MONITOR_DESCRIPTION EpIddParseMonitorDescription;
EVT_IDD_CX_MONITOR_GET_DEFAULT_DESCRIPTION_MODES EpIddMonitorGetDefaultModes;
EVT_IDD_CX_MONITOR_QUERY_TARGET_MODES EpIddMonitorQueryModes;
EVT_IDD_CX_MONITOR_ASSIGN_SWAPCHAIN EpIddMonitorAssignSwapChain;
EVT_IDD_CX_MONITOR_UNASSIGN_SWAPCHAIN EpIddMonitorUnassignSwapChain;

#pragma endregion

#pragma region Driver and device

extern "C" BOOL WINAPI DllMain(_In_ HINSTANCE hInstance, _In_ UINT dwReason, _In_opt_ LPVOID lpReserved) {
    UNREFERENCED_PARAMETER(hInstance);
    UNREFERENCED_PARAMETER(dwReason);
    UNREFERENCED_PARAMETER(lpReserved);
    return TRUE;
}

_Use_decl_annotations_
extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT pDriverObject, PUNICODE_STRING pRegistryPath) {
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, EpIddDeviceAdd);

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);

    NTSTATUS status = WdfDriverCreate(pDriverObject, pRegistryPath, &attributes, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        EPIDD_LOG("WdfDriverCreate failed 0x%08X", status);
    }
    return status;
}

_Use_decl_annotations_
NTSTATUS EpIddDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT pDeviceInit) {
    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS pnp_power;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp_power);
    pnp_power.EvtDeviceD0Entry = EpIddDeviceD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(pDeviceInit, &pnp_power);

    IDD_CX_CLIENT_CONFIG idd_config;
    IDD_CX_CLIENT_CONFIG_INIT(&idd_config);
    // IddCx redirects IoDeviceControl to its own queue; custom IOCTLs arrive
    // through this callback.
    idd_config.EvtIddCxDeviceIoControl = EpIddDeviceIoControl;
    idd_config.EvtIddCxAdapterInitFinished = EpIddAdapterInitFinished;
    idd_config.EvtIddCxParseMonitorDescription = EpIddParseMonitorDescription;
    idd_config.EvtIddCxMonitorGetDefaultDescriptionModes = EpIddMonitorGetDefaultModes;
    idd_config.EvtIddCxMonitorQueryTargetModes = EpIddMonitorQueryModes;
    idd_config.EvtIddCxAdapterCommitModes = EpIddAdapterCommitModes;
    idd_config.EvtIddCxMonitorAssignSwapChain = EpIddMonitorAssignSwapChain;
    idd_config.EvtIddCxMonitorUnassignSwapChain = EpIddMonitorUnassignSwapChain;

    NTSTATUS status = IddCxDeviceInitConfig(pDeviceInit, &idd_config);
    if (!NT_SUCCESS(status)) {
        EPIDD_LOG("IddCxDeviceInitConfig failed 0x%08X", status);
        return status;
    }

    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, DeviceContextWrapper);
    attr.EvtCleanupCallback = [](WDFOBJECT object) {
        auto* wrapper = WdfObjectGet_DeviceContextWrapper(object);
        if (wrapper) {
            delete wrapper->pContext;
            wrapper->pContext = nullptr;
        }
    };

    WDFDEVICE device = nullptr;
    status = WdfDeviceCreate(&pDeviceInit, &attr, &device);
    if (!NT_SUCCESS(status)) {
        EPIDD_LOG("WdfDeviceCreate failed 0x%08X", status);
        return status;
    }

    status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_EPIDD, nullptr);
    if (!NT_SUCCESS(status)) {
        EPIDD_LOG("WdfDeviceCreateDeviceInterface failed 0x%08X", status);
        return status;
    }

    status = IddCxDeviceInitialize(device);
    if (!NT_SUCCESS(status)) {
        EPIDD_LOG("IddCxDeviceInitialize failed 0x%08X", status);
        return status;
    }

    auto* context = new (std::nothrow) DeviceContext(device);
    if (!context) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    WdfObjectGet_DeviceContextWrapper(device)->pContext = context;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EpIddDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState) {
    UNREFERENCED_PARAMETER(PreviousState);
    // Also called on resume from sleep; InitAdapter only acts the first time.
    WdfObjectGet_DeviceContextWrapper(Device)->pContext->InitAdapter();
    return STATUS_SUCCESS;
}

#pragma endregion

#pragma region Direct3DDevice

HRESULT Direct3DDevice::Init() {
    // A new factory each time: a cached one would miss render adapters that
    // appeared after it was created.
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&DxgiFactory));
    if (FAILED(hr)) {
        return hr;
    }
    hr = DxgiFactory->EnumAdapterByLuid(AdapterLuid, IID_PPV_ARGS(&Adapter));
    if (FAILED(hr)) {
        return hr;
    }
    // BGRA support is what the desktop compositor renders with.
    return D3D11CreateDevice(Adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                             D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &Device,
                             nullptr, &DeviceContext);
}

#pragma endregion

#pragma region SwapChainProcessor

SwapChainProcessor::SwapChainProcessor(IDDCX_SWAPCHAIN swap_chain, std::shared_ptr<Direct3DDevice> device,
                                       HANDLE new_frame_event)
    : swap_chain_(swap_chain), device_(std::move(device)), new_frame_event_(new_frame_event) {
    terminate_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (terminate_event_) {
        thread_ = CreateThread(nullptr, 0, ThreadProc, this, 0, nullptr);
    }
}

SwapChainProcessor::~SwapChainProcessor() {
    if (thread_) {
        SetEvent(terminate_event_);
        WaitForSingleObject(thread_, INFINITE);
        CloseHandle(thread_);
    }
    if (terminate_event_) {
        CloseHandle(terminate_event_);
    }
}

DWORD CALLBACK SwapChainProcessor::ThreadProc(LPVOID argument) {
    static_cast<SwapChainProcessor*>(argument)->Run();
    return 0;
}

void SwapChainProcessor::Run() {
    // MMCSS keeps this thread scheduled under CPU load.
    DWORD av_task = 0;
    HANDLE av_handle = AvSetMmThreadCharacteristicsW(L"Distribution", &av_task);

    RunCore();

    // Deleting the swap chain when the loop ends prompts the OS to hand out a
    // new one if the monitor is still active.
    WdfObjectDelete(reinterpret_cast<WDFOBJECT>(swap_chain_));
    swap_chain_ = nullptr;

    if (av_handle) {
        AvRevertMmThreadCharacteristics(av_handle);
    }
}

void SwapChainProcessor::RunCore() {
    ComPtr<IDXGIDevice> dxgi_device;
    HRESULT hr = device_->Device.As(&dxgi_device);
    if (FAILED(hr)) {
        return;
    }

    IDARG_IN_SWAPCHAINSETDEVICE set_device = {};
    set_device.pDevice = dxgi_device.Get();
    hr = IddCxSwapChainSetDevice(swap_chain_, &set_device);
    if (FAILED(hr)) {
        EPIDD_LOG("IddCxSwapChainSetDevice failed 0x%08X", hr);
        return;
    }

    for (;;) {
        IDARG_OUT_RELEASEANDACQUIREBUFFER buffer = {};
        hr = IddCxSwapChainReleaseAndAcquireBuffer(swap_chain_, &buffer);

        if (hr == E_PENDING) {
            HANDLE waits[] = {new_frame_event_, terminate_event_};
            // The 16 ms timeout matches the sample: it re-polls even if a
            // new-frame signal is missed.
            DWORD result = WaitForMultipleObjects(ARRAYSIZE(waits), waits, FALSE, 16);
            if (result == WAIT_OBJECT_0 || result == WAIT_TIMEOUT) {
                continue;
            }
            break;  // terminate requested, or the wait failed
        }

        if (FAILED(hr)) {
            // Typically the swap chain was abandoned (e.g. mode change).
            break;
        }

        // The driver holds a reference on the surface; drop it right away.
        // Desktop Duplication, not this driver, is how eprmt reads frames.
        if (buffer.MetaData.pSurface) {
            buffer.MetaData.pSurface->Release();
        }

        hr = IddCxSwapChainFinishedProcessingFrame(swap_chain_);
        if (FAILED(hr)) {
            break;
        }
    }
}

#pragma endregion

#pragma region MonitorContext

void MonitorContext::AssignSwapChain(IDDCX_SWAPCHAIN swap_chain, LUID render_adapter,
                                     HANDLE new_frame_event) {
    processor_.reset();

    auto device = std::make_shared<Direct3DDevice>(render_adapter);
    HRESULT hr = device->Init();
    if (FAILED(hr)) {
        // Deleting the swap chain makes the OS retry with a new one.
        EPIDD_LOG("D3D device init failed 0x%08X", hr);
        WdfObjectDelete(swap_chain);
        return;
    }

    processor_ = std::make_unique<SwapChainProcessor>(swap_chain, std::move(device), new_frame_event);
    if (!processor_->Started()) {
        EPIDD_LOG("swap-chain thread creation failed %lu", GetLastError());
        processor_.reset();
        WdfObjectDelete(swap_chain);
    }
}

void MonitorContext::UnassignSwapChain() {
    processor_.reset();
}

#pragma endregion

#pragma region DeviceContext

void DeviceContext::InitAdapter() {
    {
        Lock lock(lock_);
        if (adapter_init_started_) {
            return;
        }
        adapter_init_started_ = true;
    }

    IDDCX_ADAPTER_CAPS caps = {};
    caps.Size = sizeof(caps);
    caps.MaxMonitorsSupported = 1;
    caps.EndPointDiagnostics.Size = sizeof(caps.EndPointDiagnostics);
    caps.EndPointDiagnostics.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
    caps.EndPointDiagnostics.TransmissionType = IDDCX_TRANSMISSION_TYPE_WIRED_OTHER;
    caps.EndPointDiagnostics.pEndPointFriendlyName = L"EpIdd Virtual Display";
    caps.EndPointDiagnostics.pEndPointManufacturerName = L"EpochTeam";
    caps.EndPointDiagnostics.pEndPointModelName = L"EpIdd";

    IDDCX_ENDPOINT_VERSION version = {};
    version.Size = sizeof(version);
    version.MajorVer = 1;
    caps.EndPointDiagnostics.pFirmwareVersion = &version;
    caps.EndPointDiagnostics.pHardwareVersion = &version;

    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AdapterContextWrapper);

    IDARG_IN_ADAPTER_INIT init = {};
    init.WdfDevice = device_;
    init.pCaps = &caps;
    init.ObjectAttributes = &attr;

    IDARG_OUT_ADAPTER_INIT init_out = {};
    // Not called under lock_: EvtIddCxAdapterInitFinished takes it.
    NTSTATUS status = IddCxAdapterInitAsync(&init, &init_out);

    Lock lock(lock_);
    if (!NT_SUCCESS(status)) {
        EPIDD_LOG("IddCxAdapterInitAsync failed 0x%08X", status);
        adapter_init_started_ = false;
        return;
    }
    adapter_ = init_out.AdapterObject;
    WdfObjectGet_AdapterContextWrapper(init_out.AdapterObject)->pContext = this;
}

void DeviceContext::OnAdapterInitFinished(IDDCX_ADAPTER adapter, NTSTATUS status) {
    Lock lock(lock_);
    adapter_ = adapter;
    adapter_ready_ = NT_SUCCESS(status);
    if (!adapter_ready_) {
        EPIDD_LOG("adapter init finished with 0x%08X", status);
    }
}

void DeviceContext::GetInfo(EPIDD_INFO& info) {
    IDARG_OUT_GETVERSION version = {};
    if (!NT_SUCCESS(IddCxGetVersion(&version))) {
        version.IddCxVersion = 0;
    }

    Lock lock(lock_);
    info = {};
    info.Size = sizeof(info);
    info.ProtocolVersion = EPIDD_PROTOCOL_VERSION;
    info.IddCxVersion = version.IddCxVersion;
    info.AdapterReady = adapter_ready_ ? 1 : 0;
    info.MonitorPlugged = monitor_ ? 1 : 0;
}

NTSTATUS DeviceContext::PlugMonitor(EPIDD_PLUG_OUTPUT& out) {
    Lock lock(lock_);
    if (!adapter_ready_) {
        return STATUS_DEVICE_NOT_READY;
    }

    if (!monitor_) {
        IDDCX_MONITOR_INFO info = {};
        info.Size = sizeof(info);
        info.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL;
        info.ConnectorIndex = 0;
        info.MonitorDescription.Size = sizeof(info.MonitorDescription);
        info.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
        info.MonitorDescription.DataSize = static_cast<UINT>(kEdid.size());
        info.MonitorDescription.pData = const_cast<BYTE*>(kEdid.data());
        info.MonitorContainerId = kMonitorContainerId;

        WDF_OBJECT_ATTRIBUTES attr;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, MonitorContextWrapper);
        attr.EvtCleanupCallback = [](WDFOBJECT object) {
            auto* wrapper = WdfObjectGet_MonitorContextWrapper(object);
            if (wrapper) {
                delete wrapper->pContext;
                wrapper->pContext = nullptr;
            }
        };

        IDARG_IN_MONITORCREATE create = {};
        create.ObjectAttributes = &attr;
        create.pMonitorInfo = &info;

        IDARG_OUT_MONITORCREATE create_out = {};
        NTSTATUS status = IddCxMonitorCreate(adapter_, &create, &create_out);
        if (!NT_SUCCESS(status)) {
            EPIDD_LOG("IddCxMonitorCreate failed 0x%08X", status);
            return status;
        }

        auto* monitor_context = new (std::nothrow) MonitorContext(create_out.MonitorObject);
        if (!monitor_context) {
            WdfObjectDelete(create_out.MonitorObject);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        WdfObjectGet_MonitorContextWrapper(create_out.MonitorObject)->pContext = monitor_context;

        IDARG_OUT_MONITORARRIVAL arrival = {};
        status = IddCxMonitorArrival(create_out.MonitorObject, &arrival);
        if (!NT_SUCCESS(status)) {
            EPIDD_LOG("IddCxMonitorArrival failed 0x%08X", status);
            WdfObjectDelete(create_out.MonitorObject);
            return status;
        }

        monitor_ = create_out.MonitorObject;
        target_id_ = arrival.OsTargetId;
        os_adapter_luid_ = arrival.OsAdapterLuid;
        EPIDD_LOG("monitor plugged, target %u", target_id_);
    }

    out = {};
    out.Size = sizeof(out);
    out.TargetId = target_id_;
    out.AdapterLuid = os_adapter_luid_;
    return STATUS_SUCCESS;
}

NTSTATUS DeviceContext::UnplugMonitor() {
    Lock lock(lock_);
    if (!monitor_) {
        return STATUS_SUCCESS;
    }
    // IddCx unassigns the swap chain and deletes the monitor object (running
    // our cleanup callback) after departure; do not touch monitor_ again.
    NTSTATUS status = IddCxMonitorDeparture(monitor_);
    if (!NT_SUCCESS(status)) {
        EPIDD_LOG("IddCxMonitorDeparture failed 0x%08X", status);
        return status;
    }
    monitor_ = nullptr;
    target_id_ = 0;
    os_adapter_luid_ = {};
    EPIDD_LOG("monitor unplugged");
    return STATUS_SUCCESS;
}

#pragma endregion

#pragma region DDI callbacks

_Use_decl_annotations_
VOID EpIddDeviceIoControl(WDFDEVICE Device, WDFREQUEST Request, size_t OutputBufferLength,
                          size_t InputBufferLength, ULONG IoControlCode) {
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    DeviceContext* context = WdfObjectGet_DeviceContextWrapper(Device)->pContext;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t bytes = 0;

    switch (IoControlCode) {
    case IOCTL_EPIDD_GET_INFO: {
        EPIDD_INFO* out = nullptr;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), reinterpret_cast<PVOID*>(&out), nullptr);
        if (NT_SUCCESS(status)) {
            context->GetInfo(*out);
            bytes = sizeof(*out);
        }
        break;
    }
    case IOCTL_EPIDD_PLUG_MONITOR: {
        EPIDD_PLUG_OUTPUT* out = nullptr;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), reinterpret_cast<PVOID*>(&out), nullptr);
        if (NT_SUCCESS(status)) {
            // METHOD_BUFFERED: build the result locally so a failure never
            // returns a half-written buffer.
            EPIDD_PLUG_OUTPUT result = {};
            status = context->PlugMonitor(result);
            if (NT_SUCCESS(status)) {
                *out = result;
                bytes = sizeof(*out);
            }
        }
        break;
    }
    case IOCTL_EPIDD_UNPLUG_MONITOR:
        status = context->UnplugMonitor();
        break;
    default:
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, bytes);
}

_Use_decl_annotations_
NTSTATUS EpIddAdapterInitFinished(IDDCX_ADAPTER AdapterObject, const IDARG_IN_ADAPTER_INIT_FINISHED* pInArgs) {
    // The monitor is not plugged here: eprmt plugs it on demand through
    // IOCTL_EPIDD_PLUG_MONITOR.
    DeviceContext* context = WdfObjectGet_AdapterContextWrapper(AdapterObject)->pContext;
    if (context) {
        context->OnAdapterInitFinished(AdapterObject, pInArgs->AdapterInitStatus);
    } else {
        EPIDD_LOG("adapter init finished before its context was attached");
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EpIddAdapterCommitModes(IDDCX_ADAPTER AdapterObject, const IDARG_IN_COMMITMODES* pInArgs) {
    UNREFERENCED_PARAMETER(AdapterObject);
    UNREFERENCED_PARAMETER(pInArgs);
    // Nothing to reconfigure: there is no hardware behind the monitor.
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EpIddParseMonitorDescription(const IDARG_IN_PARSEMONITORDESCRIPTION* pInArgs,
                                      IDARG_OUT_PARSEMONITORDESCRIPTION* pOutArgs) {
    // The only description we ever report is kEdid, so its modes are known.
    pOutArgs->MonitorModeBufferOutputCount = 1;
    if (pInArgs->MonitorModeBufferInputCount == 0) {
        return STATUS_SUCCESS;  // the caller only asked for the count
    }
    pInArgs->pMonitorModes[0] = MakeMonitorMode(IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR);
    pOutArgs->PreferredMonitorModeIdx = 0;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EpIddMonitorGetDefaultModes(IDDCX_MONITOR MonitorObject, const IDARG_IN_GETDEFAULTDESCRIPTIONMODES* pInArgs,
                                     IDARG_OUT_GETDEFAULTDESCRIPTIONMODES* pOutArgs) {
    // Only used for monitors without a description; ours always has an EDID,
    // but answer consistently anyway.
    UNREFERENCED_PARAMETER(MonitorObject);
    pOutArgs->DefaultMonitorModeBufferOutputCount = 1;
    if (pInArgs->DefaultMonitorModeBufferInputCount == 0) {
        return STATUS_SUCCESS;
    }
    pInArgs->pDefaultMonitorModes[0] = MakeMonitorMode(IDDCX_MONITOR_MODE_ORIGIN_DRIVER);
    pOutArgs->PreferredMonitorModeIdx = 0;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EpIddMonitorQueryModes(IDDCX_MONITOR MonitorObject, const IDARG_IN_QUERYTARGETMODES* pInArgs,
                                IDARG_OUT_QUERYTARGETMODES* pOutArgs) {
    // The OS offers the intersection of monitor modes and target modes.
    UNREFERENCED_PARAMETER(MonitorObject);
    pOutArgs->TargetModeBufferOutputCount = 1;
    if (pInArgs->TargetModeBufferInputCount >= 1) {
        pInArgs->pTargetModes[0] = MakeTargetMode();
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EpIddMonitorAssignSwapChain(IDDCX_MONITOR MonitorObject, const IDARG_IN_SETSWAPCHAIN* pInArgs) {
    MonitorContext* context = WdfObjectGet_MonitorContextWrapper(MonitorObject)->pContext;
    if (!context) {
        WdfObjectDelete(pInArgs->hSwapChain);
        return STATUS_SUCCESS;
    }
    context->AssignSwapChain(pInArgs->hSwapChain, pInArgs->RenderAdapterLuid, pInArgs->hNextSurfaceAvailable);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EpIddMonitorUnassignSwapChain(IDDCX_MONITOR MonitorObject) {
    MonitorContext* context = WdfObjectGet_MonitorContextWrapper(MonitorObject)->pContext;
    if (context) {
        context->UnassignSwapChain();
    }
    return STATUS_SUCCESS;
}

#pragma endregion
