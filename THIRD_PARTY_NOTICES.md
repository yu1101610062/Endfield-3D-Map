# Third-party notices

The project's original code is distributed under the MIT License in `LICENSE`.
Third-party components retain their own licenses. A binary release contains the
full texts under `licenses/`. The legacy 1.0.0 package additionally uses
`hud/_internal/resources/map-reader/` and `licenses/已打包组件.txt`.

## Native C++ 1.1.0

The CMake `NativeRuntime` install component contains one Windows x64 executable
and one DLL. The executable also hosts the isolated resource worker. It does not
bundle CPython, PyInstaller, UnityPy's Python package, or
.NET. Its dependencies are statically linked; game resources are not included.

| Component | Pinned revision | License / use |
| --- | --- | --- |
| nlohmann/json 3.11.3 | `9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03` | MIT; bounded JSON / CBOR parsing. |
| Brotli 1.1.0 | `ed738e842d2fbdf2d6459e39267a633c4a9b2f5d` | MIT; resource decompression. |
| texture2ddecoder | `3ebc3b758bd6b1a3108b50148f7998ee34f058c6` | MIT; BCn / ETC / ASTC decoding; FP16 MIT notice retained separately. |
| Dear ImGui 1.92.5 | `6d910d5487d11ca567b61c7824b0c78c569d62f0` | MIT; native UI and DX11 / Vulkan backends. |
| Vulkan-Headers 1.4.321 | `4c8aa84a61c12cab9780fa44298617666b491d71` | Apache-2.0 / MIT and incorporated notices in `licenses/Vulkan-Headers/`. |
| OpenCV 4.12.0 | `cbee6841638edb6fbc8110df7cd52bb8e3d66211` | Apache-2.0 plus incorporated BSD notices; core, imgproc, features2d, calib3d and FLANN for local minimap floor recognition. No FFmpeg / IPP / Python runtime. |
| UnityPy 1.25.0 common strings | `native/assets/unity_strings.hpp` | MIT; serialized TypeTree common-string offsets. Full attribution is in `third_party/UnityPy/LICENSE`. No Python code is loaded at runtime. |
| glslang 15.3.0 | `fc9889c889561c5882e83819dcaffef5ed45529b` | Build-only compiler under upstream BSD-style and incorporated licenses; it compiles the project's own GLSL into SPIR-V. The compiler is not shipped in the runtime package. |

The native VFS / catalog / LZ4 format implementation and constant tables are
ported from the EndfieldStudio-based readers below. Their MIT attribution is
retained in `licenses/EndfieldStudio.txt`. MinHook is shared with the legacy
runtime. MSVC's static runtime is linked under the Visual Studio redistribution
terms. `d3d11.dll`, `dxgi.dll`, `d3dcompiler_47.dll` and the installed Vulkan loader
are supplied by Windows / the GPU driver and are not redistributed here.

## Vendored source

| Component | Source / revision | License and use |
| --- | --- | --- |
| MinHook | [TsudaKageyu/minhook](https://github.com/TsudaKageyu/minhook), `v1.3.4`, `c3fcafdc10146beb5919319d0683e44e3c30d537` | BSD 2-Clause; runtime hook dispatch. `third_party/minhook/LICENSE.txt` also retains HDE's license. |
| EndfieldStudio | [EIHRTeam/EndfieldStudio](https://github.com/EIHRTeam/EndfieldStudio), `2bdf7c609bf19e47d371c64997cd90780889f4b1` | MIT; eight VFS/LZ4/stream source files, plus three public VFS format arrays in `reader/MapFormatParameters.cs`. See `third_party/EndfieldStudio/LICENSE` and `reader/NOTICE.txt`. |

The portable Python catalog reader follows EndfieldStudio's Endfield format
implementation. EndfieldStudio credits [AnimeStudio](https://github.com/Escartem/AnimeStudio)
and [fluffy-dumper](https://github.com/Escartem/fluffy-dumper). These references are
attribution for resource formats, not a dependency on their GUI applications.

## Legacy 1.0.0 packaged runtime components

- CPython 3.13: Python Software Foundation License and incorporated notices.
- PyInstaller: GPL version 2 or later with its bootloader exception; freezing an
  application does not impose the GPL on that application. Its complete license
  and exception are copied from the installed distribution.
- NumPy, Pillow, OpenCV, UnityPy, pywin32, windows-capture, cryptography, cffi,
  pycparser, lz4, Brotli, texture2ddecoder, astc-encoder-py, etcpak, fsspec,
  attrs, archspec and packaging: the corresponding wheel licenses and bundled
  third-party notices are preserved in component subdirectories of `licenses/`.
- The UnityPy build copy has a minimal `export/__init__.py` so the map reader
  imports texture converters without starting unrelated audio converters.
  The installed wheel is not modified. FMOD, fmod-toolkit and pyfmodex are not
  included in the release. OpenCV's unused FFmpeg plugin is also excluded.
- Microsoft .NET 8 NativeAOT: MIT and the runtime's full third-party notices,
  beside `Reader.exe`. The reader is built from the source included here.
- Zig compiler runtime, LLVM libc++ / libc++abi, and MinGW runtime: their full
  license texts are copied from the selected Zig installation into `licenses/`.
  The Zig compiler itself is not distributed in the release.
- Microsoft Visual C++ desktop redistributable DLLs are copied from the installed
  Visual Studio redistributable directory as permitted by its redistribution
  terms. They remain Microsoft components. See [Visual Studio license terms](https://visualstudio.microsoft.com/license-terms/)
  and [redistributable files](https://learn.microsoft.com/visualstudio/releases/2022/redistribution).

## Game and other applications

No game binaries, extracted maps, textures, account data, official launcher,
XXMI, EFMI, or another mod loader are distributed. Endfield and its content belong
to their respective rights holders. Map data is read from the user's own local
installation and is cached locally. The application can coordinate with an
existing XXMI installation; XXMI remains a separately installed application.
