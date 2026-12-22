# EpIdd

EpIdd 是一个 Windows 虚拟显示器驱动（IddCx 间接显示驱动，UMDF 2 用户态），为 eprmt 在无显示器的服务器上提供一块 1920×1080@60 的虚拟屏，让桌面复制（Desktop Duplication）有内容可采。

- 支持系统：Windows 10 1809+、Windows Server 2019+（IddCx 1.3，UMDF 2.25），x64。
- 只提供 1920×1080@60 一种模式，不支持 HDR。
- 驱动只消费交换链、不读像素；eprmt 照常用 DXGI 桌面复制采集这块屏。
- 驱动加载后不会自动插屏，由 eprmt（或 `epiddctl`）通过 IOCTL 插拔。

## 目录

| 路径 | 内容 |
|---|---|
| `driver/` | 驱动：`Driver.cpp/.h`、EDID（`Edid.h`）、`EpIdd.inf`、`EpIdd.vcxproj` |
| `include/epidd_ioctl.h` | 控制接口：设备接口 GUID、IOCTL、结构体。eprmt 直接包含这个头文件 |
| `tools/epiddctl/` | 命令行工具：安装/卸载设备，插拔虚拟屏 |

## 构建

需要 Visual Studio 2022/2026，勾选 **Desktop development with C++**，并在 Individual components 里加上 **Windows Driver Kit**（提供 `WindowsUserModeDriver10.0` 平台工具集）。这个组件不含 UMDF/IddCx 头文件和库，它们来自 NuGet 版 WDK（`packages.config`），构建前先还原：

```powershell
# nuget.exe: winget install Microsoft.NuGet，或从 https://dist.nuget.org 下载
nuget restore packages.config -PackagesDirectory packages
msbuild EpIdd.sln /p:Configuration=Release /p:Platform=x64
```

命令行构建要用 64 位 MSBuild（`MSBuild\Current\Bin\amd64\MSBuild.exe`，VS IDE 内置的就是 64 位）。32 位 MSBuild 会去 `bin\x86` 找 `stampinf.exe`/`drvcat.exe`，NuGet 版 WDK 里没有。

输出在 `build\x64\<Configuration>\`，驱动包（`EpIdd.inf`、`EpIdd.dll`、`EpIdd.cat`）在 `build\x64\<Configuration>\EpIdd\`。

构建时 INF 只做 InfVerif 基础检查：WDK 默认的签名模式规则会拒绝显式的 WUDFRd `AddService`（错误 2084），而 Windows 10 必须用这种写法（替代它的 `WudfRd.inf` 只在 Windows 11 上有）。

- Debug：用 WDK 自动生成的测试证书签名（`SignMode=TestSign`），证书在 `build\x64\Debug\EpIdd.cer`。
- Release：不签名（`SignMode=Off`），交给 SignPath 在 CI 里签 `.cat` 和 `.dll`。

## CI 与签名

`.github/workflows/build.yml`：

- 每次 push / PR：在 `windows-2025-vs2026` 上 NuGet 还原 WDK、构建 Release，上传未签名包 `EpIdd-unsigned`。
- 推送 `vMAJOR.MINOR.PATCH` 标签：额外把未签名包提交给 SignPath，等待审批完成后用 `signtool` 校验 `.cat`、`.dll`、`epiddctl.exe` 的签名，以及 DLL 与 catalog 是否匹配，最后创建 GitHub Release。INF 的 `DriverVer` 版本为 `MAJOR.MINOR.PATCH.<run number>`。

仓库设置里需要配置：

| 类型 | 名称 |
|---|---|
| Secret | `SIGNPATH_API_TOKEN` |
| Variable | `SIGNPATH_ORGANIZATION_ID`、`SIGNPATH_PROJECT_SLUG`、`SIGNPATH_SIGNING_POLICY_SLUG`、`SIGNPATH_ARTIFACT_CONFIGURATION_SLUG` |

SignPath 项目的 artifact configuration 见 `.signpath/artifact-configuration.xml`（需要在 SignPath 网页上配置，仓库里的只是副本）。

## 安装与测试

以管理员身份运行：

```powershell
epiddctl install build\x64\Debug\EpIdd\EpIdd.inf
epiddctl info      # 协议版本、IddCx 版本、适配器是否就绪
epiddctl plug      # 插入 1920x1080 虚拟屏，打印 \\.\DISPLAYn
epiddctl unplug
epiddctl uninstall
```

用测试证书签名的包：先把 WDK 生成的测试证书（`build\x64\Debug\EpIdd.cer`）导入本机的 `Root` 和 `TrustedPublisher` 存储，再安装。这是用户态驱动，不需要开启测试签名模式（`bcdedit /set testsigning on`）。

```powershell
Import-Certificate -FilePath EpIdd.cer -CertStoreLocation Cert:\LocalMachine\Root
Import-Certificate -FilePath EpIdd.cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher
```

驱动日志走 `OutputDebugString`，前缀 `EpIdd:`，可以用 DebugView（勾选 Capture Global Win32）查看。

## 控制接口

见 `include/epidd_ioctl.h`。接入 eprmt 的流程：

1. `CM_Get_Device_Interface_List(GUID_DEVINTERFACE_EPIDD)` 找到设备，`CreateFile` 打开（需要 SYSTEM 或管理员）。
2. `IOCTL_EPIDD_GET_INFO` 检查 `ProtocolVersion` 和 `AdapterReady`。
3. `IOCTL_EPIDD_PLUG_MONITOR` 返回 `AdapterLuid` 和 `TargetId`。
4. 用 `QueryDisplayConfig` 找到 `targetInfo.adapterId`/`targetInfo.id` 与之相同的活动路径，取 GDI 设备名，再选中对应的 DXGI 输出。路径是异步激活的，需要轮询（参考 `epiddctl` 的 `FindGdiName`）。
5. 不再需要时 `IOCTL_EPIDD_UNPLUG_MONITOR`。

## 已知限制 / 待办

- 只有一种分辨率；多分辨率、多显示器需要扩展 IOCTL。
- 没有看门狗：控制方崩溃后虚拟屏会一直留着（对无头服务器通常是想要的行为）。
- 没有硬件光标（`IddCxMonitorSetupHardwareCursor`），光标由系统合成进画面。
- Windows 10 1809 上渲染 GPU 由系统决定（`IddCxAdapterSetRenderAdapter` 是 1.4 才有的）。
- INF 用 `%12%\UMDF` 和显式的 WUDFRd 服务，可兼容 1809，但不满足 WHQL 的 `infverif /w` 规则（不打算走 WHQL）。

## 许可

Microsoft Public License (MS-PL)，见 [LICENSE](LICENSE)。

`driver/Driver.cpp` 的交换链处理、模式填充和 DDI 回调结构改编自 Microsoft [Windows-driver-samples](https://github.com/microsoft/Windows-driver-samples) 中的 IddSampleDriver（同为 MS-PL）。
