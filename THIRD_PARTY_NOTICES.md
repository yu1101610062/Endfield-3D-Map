# Third-party notices

The project's original code is distributed under the MIT License in `LICENSE`.
Third-party components retain their own licenses. A binary release contains the
full texts under `licenses/` and `hud/_internal/resources/map-reader/`; the
component version list is `licenses/已打包组件.txt`.

## Vendored source

| Component | Source / revision | License and use |
| --- | --- | --- |
| MinHook | [TsudaKageyu/minhook](https://github.com/TsudaKageyu/minhook), `v1.3.4`, `c3fcafdc10146beb5919319d0683e44e3c30d537` | BSD 2-Clause; runtime hook dispatch. `third_party/minhook/LICENSE.txt` also retains HDE's license. |
| EndfieldStudio | [EIHRTeam/EndfieldStudio](https://github.com/EIHRTeam/EndfieldStudio), `2bdf7c609bf19e47d371c64997cd90780889f4b1` | MIT; eight VFS/LZ4/stream source files, plus three public VFS format arrays in `reader/MapFormatParameters.cs`. See `third_party/EndfieldStudio/LICENSE` and `reader/NOTICE.txt`. |

The portable Python catalog reader follows EndfieldStudio's Endfield format
implementation. EndfieldStudio credits [AnimeStudio](https://github.com/Escartem/AnimeStudio)
and [fluffy-dumper](https://github.com/Escartem/fluffy-dumper). These references are
attribution for resource formats, not a dependency on their GUI applications.

## Packaged runtime components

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
