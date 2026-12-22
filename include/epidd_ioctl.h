// SPDX-License-Identifier: MS-PL
/*
 * EpIdd control interface, shared by the driver and its user-mode clients
 * (epiddctl, eprmt).
 *
 * Clients find the device through GUID_DEVINTERFACE_EPIDD (for example with
 * CM_Get_Device_Interface_List), open it with CreateFile and send the IOCTLs
 * below. The device only grants access to SYSTEM and Administrators (see the
 * Security value in EpIdd.inf).
 *
 * Structures are fixed for a given EPIDD_PROTOCOL_VERSION. Output buffers
 * must be at least sizeof() the structure; the driver fills in Size with the
 * number of bytes it wrote. Check ProtocolVersion (IOCTL_EPIDD_GET_INFO)
 * before relying on anything added in a later version.
 */
#pragma once

#include <windows.h>
#include <winioctl.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bumped whenever an IOCTL or structure below changes incompatibly. */
#define EPIDD_PROTOCOL_VERSION 1u

/* Hardware ID of the root-enumerated EpIdd device (must match EpIdd.inf). */
#define EPIDD_HARDWARE_ID L"Root\\EpIdd"

/* {5ac28eed-f37d-4cd3-b982-abc6e15f396f} */
static const GUID GUID_DEVINTERFACE_EPIDD = {
    0x5ac28eed, 0xf37d, 0x4cd3, {0xb9, 0x82, 0xab, 0xc6, 0xe1, 0x5f, 0x39, 0x6f}};

/*
 * IOCTL_EPIDD_GET_INFO
 *   in : none
 *   out: EPIDD_INFO
 */
#define IOCTL_EPIDD_GET_INFO \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_READ_ACCESS)

/*
 * IOCTL_EPIDD_PLUG_MONITOR
 *   Plugs the virtual 1920x1080@60 monitor. Idempotent: if it is already
 *   plugged, returns the existing target.
 *   in : none
 *   out: EPIDD_PLUG_OUTPUT
 */
#define IOCTL_EPIDD_PLUG_MONITOR \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_WRITE_ACCESS)

/*
 * IOCTL_EPIDD_UNPLUG_MONITOR
 *   Unplugs the virtual monitor. Succeeds if it is not plugged.
 *   in : none
 *   out: none
 */
#define IOCTL_EPIDD_UNPLUG_MONITOR \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x902, METHOD_BUFFERED, FILE_WRITE_ACCESS)

typedef struct EPIDD_INFO {
    UINT32 Size;
    UINT32 ProtocolVersion;  /* EPIDD_PROTOCOL_VERSION of the driver */
    UINT32 IddCxVersion;     /* IddCxGetVersion() of the OS, e.g. 0x1380 */
    UINT32 AdapterReady;     /* nonzero once the IddCx adapter is initialized */
    UINT32 MonitorPlugged;   /* nonzero while the virtual monitor is plugged */
} EPIDD_INFO;

typedef struct EPIDD_PLUG_OUTPUT {
    UINT32 Size;
    /*
     * Identify the new display path. Match them against
     * DISPLAYCONFIG_PATH_TARGET_INFO::adapterId / id from QueryDisplayConfig
     * to find the GDI device name (\\.\DISPLAYn) and DXGI output.
     */
    UINT32 TargetId;
    LUID AdapterLuid;
} EPIDD_PLUG_OUTPUT;

#ifdef __cplusplus
}  /* extern "C" */
#endif
