# 原生版验证记录

## 2026-12-05 · 独立 CPU 窗口开发版

`map_display_tests` 检查采样快照、机关数据往返、CPU 深度和预乘颜色、隐藏窗口的分层位图提交、静态帧复用、解锁和滚轮缩放、菜单隐藏、切图及外部进程启停。使用 `--resources` 在本机加载矿场，外部进程收到 69 个机关和 16 个检查项的请求，完成模拟观测回传。`map_worker_tests` 用本机资源切换三个场景，检查资源进程退出、重新启用和导航。

以下为 Release 版 `map_cpu_host` 在 900×610 窗口大小下的离线回放。统计 UI 生成及 CPU 绘制耗时，包含复用帧，不含游戏采样、Windows 桌面合成和进程间延迟。路线回放中包含 60 帧角色无效或菜单隐藏，350 帧中有 290 帧可见，158 帧实际重绘，路线只规划一次。

| 场景 | 输入帧数 | 中位数 | P95 |
| --- | ---: | ---: | ---: |
| 阿伯莉采石场 `map01_lv003`，模拟移动及转向 | 180 | 7.89 ms | 8.74 ms |
| 旧水坝 `map02_lv011`，模拟移动及转向 | 180 | 5.42 ms | 6.04 ms |
| 旧水坝，导航跟随及菜单恢复 | 350 | 1.28 ms | 12.51 ms |

本次未启动正式客户端。游戏帧率、实机点击穿透、跨屏拖动、外部小地图图像识层、HDR、独占全屏和录制效果仍待实测。

---

# 历史记录 · 1.1 / 1.2 游戏内绘制

以下为历史版本的验收和当时的命令。当前版本的构建与测试用法见 [构建说明](BUILD.md)。

2026-12-02，用户完成最终验收并要求正式发布 1.1.0。此前的游戏微卡反馈已复验，
状态为**已解决**；没有在未确定原因的情况下修改渲染代码。录制、HDR 和 Vulkan
4 倍帧生成按用户实测结果记为通过。这是功能和游玩体验验收，不是 FPS / 1% low 基准测试。

本文供开发和排查使用，不放入玩家下载包。安装与操作见 [用户说明](INSTALL.md)。

## 1.2.0 双视图自动取景

2026-12-03 发布验收。旧水坝实际网格上的 12 次模拟跳落均跟到目标楼层。另以 4 米/秒模拟行走 42 段路，复杂度最低和最高的各 10 段，小图相对基础比例的平均倍率分别为 3.19× 和 6.02×。Vulkan 独立宿主固定角色位置和朝向、将模拟游戏镜头转过 180° 后，主图保持选定的角度，小图随镜头转向。七项基础测试均通过。

## 包与安装

两个文件必须放在同一目录：

```text
EndfieldMap.exe          独立启动、会话启停及隐藏的资源后台模式
EndfieldMapRuntime.dll   只读采样、输入协调、游戏内 GPU 绘制
```

包内只有一个 EXE。资源解析与识层通过 `EndfieldMap.exe --worker` 自动运行在独立的
隐藏子进程中，继续隔离解压、识别开销和异常；无需手动运行或配置后台模式。

独立使用：正常退出游戏，运行 `EndfieldMap.exe`，核对自动发现的官方游戏路径，
选择 **Vulkan / DX11** 后点击启动。首次默认 **Vulkan**，以后记住上次选择；
切换在下次启动游戏时生效，不会更改当前会话。选项保存在本工具的
`%LOCALAPPDATA%\Endfield3DMap\launcher.ini`，不修改游戏设置。
管理员 PowerShell 中仍可显式指定两条路径（命令行参数不受界面偏好覆盖）：

```powershell
.\EndfieldMap.exe --game "F:\Hypergryph Launcher\games\Endfield Game\Endfield.exe" -- -force-vulkan
.\EndfieldMap.exe --game "F:\Hypergryph Launcher\games\Endfield Game\Endfield.exe" -- -force-d3d11
```

需要 **Windows 自动 HDR** 时选择 **DX11**。微软公开说明的自动 HDR 支持范围为
DirectX 游戏，未包含 Vulkan；这与 Vulkan 本身能否输出 HDR 是两回事。
三视图运行时适配游戏当前的 SDR / scRGB / HDR10 色彩空间，不会把 Vulkan 输出
转换为 DirectX，也不会替游戏触发 Windows 自动 HDR。
参考：[微软自动 HDR 说明](https://support.microsoft.com/en-us/windows/hardware/display-graphics/use-auto-hdr-for-better-gaming-in-windows)、
[DirectX 团队的支持范围](https://devblogs.microsoft.com/directx/navigating-the-redesigned-graphics-settings-page/)、
[Vulkan HDR 色彩空间](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_swapchain_colorspace.html)。

XXMI 使用：在 EFMI 的 `Settings → Advanced → Custom Libraries → Inject Libraries`
中把旧三视图 DLL 那一行替换成新包的 `EndfieldMapRuntime.dll` 完整路径，保留其他
条目，通过 XXMI 界面保存，再由 XXMI 启动游戏。该路线使用 DX11，不需要打开
`EndfieldMap.exe` 界面，但仍需保留 DLL 同目录的 EXE，供模组自动启动后台资源模式。
关闭 Hunting，避免占用小键盘快捷键。

独立启动器在本工具参与的正常退出后保留 45 秒再启动间隔；XXMI 不受此启动器
控制，连续重开时也应等待至少 45 秒。此保护不修改游戏文件或官方启动器。

启用 / 停用会同时控制采样和资源进程，DLL / 渲染 Hook 保留到游戏退出。无桌面
浮窗、登录启动项或常驻监听服务。用户偏好写在 `%LOCALAPPDATA%\Endfield3DMap`，
仅本工具的偏好、退出时间戳和构建产物会写盘，不修改游戏资源、任务或存档。

## 操作与地图行为

- 小键盘 `/` 显示隐藏；`+/-` 调整透明度。
- 解锁后左键拖窗口；设置中可调透明度和大小，三视图至少保留一个。
- 立体图内左键自由旋转、右键平移、滚轮围绕鼠标缩放，双击复位。
- 静止保留相机，角色开始移动后居中跟随，保留倍率和旋转角度。
- Alt 光标、键鼠 / 手柄切换沿用游戏输入，不调用 `ShowCursor` / `SetCursorPos`，
  不截断 `WM_INPUT`、鼠标移动或切换设备所需的键盘消息。
- 主菜单、后台、最小化或坐标过期时隐藏；切图按场景代次丢弃旧地图回复。
- 原生楼层优先；无可靠原生楼层时，异步读取左上角小地图 ROI 做本机特征匹配。
  需要连续新帧一致、排除歧义及坐标偏差；过期结果不保留。
- 机关来自本机世界实体、地图标注与跨区通道表。分类图标、附近名称、高差、
  密集点聚合共用 GPU UI；其他楼层使用较淡图标保留路线线索。没有逐地图坐标表。
  标记表示资源中设计的位置，**不表示当前已开启 / 已解锁**。

## 架构与性能约束

`native/runtime.cpp` 在 Unity 主线程以最高约 30 Hz 读取 IL2CPP 快照，
`native/presentation/` 在 Present 前绘制地图。DX11 保存并恢复设备上下文状态；
Vulkan 使用独立命令缓冲和信号量，每个交换链图像保留三组在途资源。
普通绘图不等待 GPU fence，不做整帧 CPU 回读；几何、UI 和色彩合成均在 GPU。
小地图识层只以低频异步回读 480 × 430 ROI。整帧回读仅存在于独立测试宿主。

`native/assets/` 处理 VFS、Unity 序列化文件、导航网格、纹理、机关与识层。
资源进程通过继承的匿名句柄收发有长度、CRC、会话、请求和场景代次校验的 CBOR，
绑定父进程与 Job 生命周期。前台启动器与后台资源进程复用同一个 EXE，内部模式在
GUI 和提权逻辑前分流，不会再次启动游戏或弹出控制窗口。场景切换可取消旧任务，
底图缓存有容量上限。

游戏内绘制会写本工具的渲染目标及最终画面，使用 DLL 加载和图形 API Hook；
“只读”指游戏玩法状态、存档和资源，不能描述成无注入或没有任何内存写入。

## 2026-12-02 验证记录

| 项目 | 结果与边界 |
| --- | --- |
| 独立 Vulkan 正式客户端 | 用户确认不再闪烁，旋转方向正常；修复后的机关显示正常。运行状态显示当前图 `map02_lv011` 共 337 个机关、各视图有实际绘制数量。 |
| XXMI 2.5.0 / EFMI 1.5.1 / DX11 | 用户确认三视图、机关与已有模型 MOD 共存，旋转与键鼠 / 手柄切换正常。 |
| 独立 DX11 正式客户端 | 独立启动器创建正式客户端并进入地图，状态记录 DX11、持续绘制和当前图 337 个机关；同后端的交互与模型 MOD 共存在 XXMI 路径由用户确认。 |
| 资源正确性 | 客户端资源版本 29286495；43,207 条 catalog、导航 TypeTree、BC7 样本与旧读取器一致。采石场 13,448 面、48,583 三角形、181 个机关和 3000 × 3000 底图与旧实现逐项 / 字节一致。 |
| 资源进程 | 合并为单 EXE 后，实测 IPC 收到全部 181 个采石场机关、48,583 个三角形及底图；切到几何关卡、停用、重新启用、载入中取消均无残留资源进程。六项基础 CTest 通过，后台模式不会打开控制窗口或进入提权流程。 |
| 视觉识层 | 使用真实底图生成的旋转 / 缩放小地图测试通过，歧义与坐标错位样本被拒绝；用户最终确认自动楼层功能正常，未逐层记录识别轨迹。 |
| 控制回归 | 鼠标中心缩放、无角度限位、旋转方向、移动跟随、跨楼层机关、聚合、缩放细节和退出间隔测试通过。 |
| 图形生命周期 | DX11 ResizeBuffers、设备释放 / 重建，Vulkan 设备与交换链释放 / 重建在测试宿主中各完成 240 帧，无漏绘或状态恢复错误。 |
| NVIDIA 游戏录制 | 用户提供 2026-12-02 21:48 实录，3840 × 2160、HEVC 10-bit、BT.2020 / PQ，画面包含地图；最终验收通过。 |
| HDR / 原生帧生成 | 用户确认 Vulkan、4 倍 DLSS 帧生成下整套功能正常，HDR 和录制已完成最终验收。DX11 的 Windows 自动 HDR 也已由用户确认可启用。 |
| 游戏微卡反馈 | 用户完成复验并确认无问题，已解决。录像分析没有建立 MOD 导致卡顿的因果关系，因此未据此盲改渲染。 |
| 实际游戏 FPS / 1% low | 用户确认游玩体验正常；未取得同场景启停基准数据，不宣称具体帧率损失数值。 |

RTX 5080 测试宿主的最后一次移动压力检查：`map02_lv008`，110,768 导航面、318 个
机关、1620 px 地图窗，连续 1200 帧改变角色位置。Vulkan CPU / GPU p95 为
0.468 / 0.261 ms，DX11 为 0.247 / 1.405 ms；两者均完成 1200 帧绘制。
Vulkan 无 busy / contention 跳过。静止时复用机关布局与文字，运动时及时重算；
线条使用整数像素抗锯齿路径，减少 UI 顶点生成。

这些数据仅检查本工具在测试宿主中的开销。当时正式游戏也在后台运行，两个宿主的
提交节奏不同，不能据此比较游戏后端帧率，也不是正式客户端 FPS / 1% low 对照，
HDR / 帧生成的功能结论来自上面的用户实测，不能由这些宿主数据推导。

## 构建与开发检查

Windows x64、MSVC C++20、Windows SDK、Git、CMake ≥ 3.22.1、Ninja。
首次配置从公开仓库获取 CMakeLists 中锁定的依赖提交；无需游戏即可构建和运行
基础 CTest。本机已用 MSVC 19.50 / Windows SDK 10.0.26100 编译通过。

```powershell
.\scripts\build_native.ps1
# 可指定 CMake、构建目录、预先准备的源码依赖，以及全新的打包目录：
.\scripts\build_native.ps1 -CMake C:\Tools\cmake\bin\cmake.exe `
  -BuildDirectory build/native-cpp -PackageDirectory dist/Endfield-3D-Map-1.1.0-win-x64
```

`-DependenciesDirectory build/deps` 可复用依赖源码（子目录为 json、brotli、
texture2ddecoder、opencv、glslang、imgui、vulkan-headers），不改变锁定版本的要求。
打包只安装 `NativeRuntime` 的一个 EXE、一个 DLL、文档和许可证，再生成 SHA-256 清单与 ZIP；
不从测试输出目录批量复制，因此不会把测试用游戏资源连接带进包里。
`-BuildOnly` 可复用已经配置好的构建目录，仍执行编译、CTest 和所请求的打包。

基础测试：`ctest --test-dir build/native-cpp --output-on-failure`，包含同一 EXE 的后台分流、
继承 IPC、停用退出，以及无效参数 / 失配会话不会打开启动器的检查。
开发诊断程序 `map_assets_tool.exe` 只用于资源核对，不随包分发，也不参与游戏运行。
需要本机资源的手工检查：`map_vision_tests <game root>`、`map_gpu_host dx11|vulkan
<game root> <output.rgba> <frames> [scale] [repetitions] [scene id]`。
GPU 宿主不注入游戏，只创建自己的测试设备和窗口；截图与数据留在忽略的 build 目录。

本机部分 CMake 版本在全新编译器探测时发生 0xC0000409，已有配置的构建和测试
正常。1.1.0 发布提交已通过 Windows 2022 runner 的干净构建与六项基础测试。
`native.yml` 持续执行干净构建与基础测试，结果见
[GitHub Actions](https://github.com/yu1101610062/Endfield-3D-Map/actions/workflows/native.yml)。
