# 从源码构建

目标平台为 Windows 10/11 x64。下面的完整构建只使用本仓库的源码和公开工具链；
不需要游戏安装、拍摄工程、EndfieldStudio 完整工程或其他加载器。运行并显示地图
时才需要用户本机已安装的游戏资源。

## 工具链

已验证的版本：

- CPython **3.13.7 x64**（同系列 3.13 x64 可用）。
- Visual Studio 2022 / Build Tools 的“使用 C++ 的桌面开发”，含 MSVC x64 和
  Windows SDK。`build_native_map.ps1` 通过 `vswhere` 自动发现工具链。
- .NET SDK **8.0.428**。`reader/global.json` 固定 8.0.4xx 的补丁系列，
  `Reader.csproj` 固定 NativeAOT runtime **8.0.34**。
- Zig **0.17.0** Windows x64 完整发行目录。必须保留其 `lib/` 和许可证文件。
  构建器接受 `--zig`、`ZIG_EXE` 或 PATH 中的 `zig.exe`，不会下载或升级系统工具。

## 构建发布包

在仓库根目录打开 PowerShell：

```powershell
py -3.13 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements-build.txt
.\.venv\Scripts\python.exe scripts/build_release.py --zig C:\Tools\zig\zig.exe
```

`requirements-build.txt` 固定地图运行和打包所需 Python 包的版本。UnityPy 的上游
依赖可能会额外安装音频相关包；构建器在私有副本中关闭音频转换器的自动导入，
明确排除 FMOD 及音频包，不修改虚拟环境里的上游文件。构建无需接入游戏进程。

构建流程依次执行 .NET NativeAOT 读取器、MSVC GPU/栅格绘图 DLL、PyInstaller
HUD、Zig 启动器与运行时；随后收集许可证、生成完整性清单，并检查 PE 依赖、
禁止打包的游戏资源和 ZIP CRC。输出：

```text
build/map-reader/Reader.exe
build/standalone-package-1.0.0/
dist/Endfield-3D-Map-1.0.0-win-x64.zip
dist/SHA256SUMS.txt
build/validation/package-audit-1.0.0.json
```

完整性头文件由当前冻结的 HUD 自动生成，不需要提交。构建目录、NuGet 缓存、
虚拟环境和编译产物均不属于源码。相同工具链和固定依赖可以从源码重新生成包；
PE 时间戳、编译器和打包元数据可能导致 ZIP 逐字节哈希不同。

开发时可用 `--reader-dir build/map-reader` 复用已构建读取器；
`--reuse-frozen` 复用本版本已冻结的 HUD/绘图 DLL，仅适合本地调试。
正式发布应使用默认完整构建。

## 分项验证

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File reader/build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File build_native_map.ps1
.\.venv\Scripts\python.exe -m unittest discover -s tests -v
```

读取器遵循 stdio 协议：每行输入为一个 VFS 包的 Base64，每行输出为 JSON，值是
包内文件的 Base64。进程只处理 stdin 内容，不扫描游戏、不联网，也不写入游戏。
地图运行时由 HUD 提供读取器输入；无需用户手动导出地图。

## 源码布局

- 根目录 Python 文件：HUD、地图缓存、资源读取、窗口输入和视图控制。
- `native/`：独立启动器、IL2CPP 读取运行时及 HUD 生命周期管理。
- `native_map_gpu.cpp` / `native_map_raster.cpp`：绘制后端。
- `reader/`、`third_party/EndfieldStudio/`：最小地图资源读取器。
- `third_party/minhook/`：版本固定的钩子库及原始许可证。
- `scripts/`：冻结、完整性和打包逻辑。
- `tests/`：不启动游戏的自动化检查。

上游源的版本和范围见 `third_party/*/UPSTREAM.md`，许可证摘要见
[THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)。
