# Third-party notices

The project's original code is distributed under the MIT License in `LICENSE`.
Third-party components retain their own licenses. A binary release contains the
full texts under `licenses/`.

## Native components

The CMake `NativeRuntime` install component contains one Windows x64 executable
and one DLL. The executable also hosts the isolated resource worker.
Its dependencies are statically linked; game resources are not included.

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
ported from EndfieldStudio. Their MIT attribution is retained in
`licenses/EndfieldStudio.txt`. MSVC's static runtime is linked under the Visual Studio redistribution
terms. `d3d11.dll`, `dxgi.dll`, `d3dcompiler_47.dll` and the installed Vulkan loader
are supplied by Windows / the GPU driver and are not redistributed here.

## Source attribution

| Component | Source / revision | License and use |
| --- | --- | --- |
| MinHook | [TsudaKageyu/minhook](https://github.com/TsudaKageyu/minhook), `v1.3.4`, `c3fcafdc10146beb5919319d0683e44e3c30d537` | BSD 2-Clause; runtime hook dispatch. `third_party/minhook/LICENSE.txt` also retains HDE's license. |
| EndfieldStudio | [EIHRTeam/EndfieldStudio](https://github.com/EIHRTeam/EndfieldStudio), `2bdf7c609bf19e47d371c64997cd90780889f4b1` | MIT; C++ resource-format port in `native/assets/archive.cpp`, `vfs.cpp` and `format_parameters.hpp`. See `third_party/EndfieldStudio/LICENSE` and `third_party/EndfieldStudio/UPSTREAM.md`. |

EndfieldStudio credits [AnimeStudio](https://github.com/Escartem/AnimeStudio)
and [fluffy-dumper](https://github.com/Escartem/fluffy-dumper). These references are
attribution for resource formats, not a dependency on their GUI applications.

## Game and other applications

No game binaries, extracted maps, textures, account data, official launcher,
XXMI, EFMI, or another mod loader are distributed. Endfield and its content belong
to their respective rights holders. Map data is read from the user's own local
installation and is cached locally. The application can coordinate with an
existing XXMI installation; XXMI remains a separately installed application.
