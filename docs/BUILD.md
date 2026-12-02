# 从源码构建

1.1.0 使用 C++20。构建和打包不需要 Python、.NET 或本机游戏资源。

## 工具链

- Windows x64。
- Visual Studio 2022 / Build Tools 或更新版本，安装“使用 C++ 的桌面开发”和 Windows SDK。
- CMake 3.22.1 或更新版本、Ninja、Git。

## 构建发布包

在仓库根目录打开 PowerShell：

```powershell
.\scripts\build_native.ps1 -PackageDirectory dist/Endfield-3D-Map-1.1.0-win-x64
```

脚本通过 vswhere 找到 MSVC，配置 CMake、编译、运行六项基础测试，再打包。首次构建会下载 CMakeLists.txt 中固定提交的依赖源码。输出包括 ZIP 和包内 SHA-256 清单。已有发布目录不会被覆盖。

可指定工具链和构建目录：

```powershell
.\scripts\build_native.ps1 -CMake C:\Tools\cmake\bin\cmake.exe `
  -BuildDirectory build/native-cpp -Parallel 4 `
  -PackageDirectory dist/Endfield-3D-Map-1.1.0-win-x64
```

`-DependenciesDirectory build/deps` 使用已经准备好的依赖源码，目录名为 json、brotli、texture2ddecoder、opencv、glslang、imgui、vulkan-headers，版本应与 CMakeLists.txt 一致。

`-BuildOnly` 复用已经完成配置的构建目录，仍执行编译、测试和所请求的打包。`-ConfigureOnly` 只配置。

## 检查

```powershell
ctest --test-dir build/native-cpp --output-on-failure
```

基础测试不需要游戏。以下开发程序不进入发布包：

- `map_assets_tool`：核对资源目录、几何、底图和纹理。
- `map_worker_tests`：用真实资源检查切图、机关、停用和进程退出。测试程序同目录需有指向游戏 `Endfield_Data` 的开发用目录连接。
- `map_vision_tests <game root>`：识层特征匹配检查。
- `map_gpu_host dx11|vulkan <game root> <output.rgba> <frames> [scale] [repetitions] [scene id]`：独立图形宿主检查。

安装组件只收集指定程序、用户说明和许可证，不会把测试程序、资源目录连接或游戏资源打进包里。

## 源码布局

- `native/launcher.cpp`：独立启动与地图启停。
- `native/runtime.cpp`、`native/il2cpp_reader.*`：游戏内只读采样。
- `native/presentation/`、`native/shaders/`：界面、输入和 Vulkan / DX11 绘制。
- `native/assets/`：本机资源解析与自动识层。
- `native/tests/`：原生测试和独立图形宿主。
- `scripts/build_native.ps1`：构建与打包。

依赖版本及许可证见 [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)。原生迁移记录见 [NATIVE_MIGRATION.md](NATIVE_MIGRATION.md)。

仓库仍保留 1.0 版的 Python / .NET 源码；它们不参与 1.1.0 的构建。旧版构建方法见 [1.0.0 标签下的文档](https://github.com/yu1101610062/Endfield-3D-Map/blob/1.0.0/docs/BUILD.md)。
