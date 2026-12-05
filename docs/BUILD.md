# 从源码构建

当前开发版使用 C++20。构建和打包不需要 Python、.NET 或本机游戏资源。

## 工具链

- Windows x64。
- Visual Studio 2022 / Build Tools 或更新版本，安装“使用 C++ 的桌面开发”和 Windows SDK。
- CMake 3.22.1 或更新版本、Ninja、Git。

## 构建发布包

在仓库根目录打开 PowerShell：

```powershell
.\scripts\build_native.ps1 -PackageDirectory dist/Endfield-3D-Map-CPU-win-x64
```

脚本通过 vswhere 找到 MSVC，配置 CMake、编译、运行基础测试，再打包。首次构建会下载 CMakeLists.txt 中固定提交的依赖源码。输出包括 ZIP 和包内 SHA-256 清单。已有发布目录不会被覆盖。

可指定工具链和构建目录：

```powershell
.\scripts\build_native.ps1 -CMake C:\Tools\cmake\bin\cmake.exe `
  -BuildDirectory build/native-cpp -Parallel 4 `
  -PackageDirectory dist/Endfield-3D-Map-CPU-win-x64
```

`-DependenciesDirectory build/deps` 使用已经准备好的依赖源码，目录名为 json、brotli、texture2ddecoder、opencv、glslang、imgui、vulkan-headers，版本应与 CMakeLists.txt 一致。

`-BuildOnly` 复用已经完成配置的构建目录，仍执行编译、测试和所请求的打包。`-ConfigureOnly` 只配置。

## 检查

```powershell
ctest --test-dir build/native-cpp --output-on-failure
```

基础测试不需要游戏。以下开发程序不进入发布包：

- `map_assets_tool`：核对资源目录、几何、底图和纹理。
- `map_auto_camera_tests --replay "<游戏目录>" map02_lv011` 在本机旧水坝网格模拟走近、手调停留、跳落和镜头转向。检查主图的落点与俯角、小图与操纵镜头的左右误差，并用相同的 4 米/秒行走速度比较简单和复杂路段的两幅图的实际倍率。换用其他含有落差的场景编号也能回放。
- `map_worker_tests`：用真实资源检查切图、机关、停用和进程退出。测试程序同目录需有指向游戏 `Endfield_Data` 的开发用目录连接。
- `map_display_tests --resources` 使用相同的目录连接，检查独立窗口进程与资源进程、机关请求和回收。
- `map_vision_tests <game root>`：识层特征匹配检查。
- `map_cpu_host cpu <game root> <output.rgba> <frames> [scale] [repetitions] [scene id]` 输出独立窗口的预乘 RGBA 帧和 JSON 耗时统计。
  在场景编号后加 `--facing 90` 可固定角色位置、让角色面朝世界 +X。再加 `--camera-yaw 180` 可让操纵镜头反向，单独检查小图。用 `--motion` 可同时模拟角色移动、转身和镜头转向。

安装组件只收集指定程序、用户说明和许可证，不会把测试程序、资源目录连接或游戏资源打进包里。

## 源码布局

- `native/launcher.cpp`：独立启动与地图启停。
- `native/runtime.cpp`、`native/il2cpp_reader.*`：游戏内只读采样。
- `native/presentation/`、`native/shaders/` 分别包含独立窗口的 CPU 绘制及导航碰撞计算着色器。
- `native/auto_camera/` 包含地面连通查询、落点预测、视角与倍率评分、后台计算和离线回放。
- `native/assets/`：本机资源解析与自动识层。
- `native/tests/`：原生测试和独立图形宿主。
- `scripts/build_native.ps1`：构建与打包。

依赖版本及许可证见 [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)。验证记录见 [VALIDATION.md](VALIDATION.md)。

当前分支只维护原生 C++ 实现。历史版本的源码和构建方法保存在对应的 Git 标签中。
