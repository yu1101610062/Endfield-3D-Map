"""Build the independent Windows launcher, runtime, bundled map HUD and release ZIP."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from zipfile import ZIP_DEFLATED, ZipFile


APP = Path(__file__).resolve().parents[1]
BUILD = APP / "build"
VERSION = "1.0.0"
NATIVE = BUILD / f"standalone-native-{VERSION}"
STAGE = BUILD / f"standalone-staging-{VERSION}"
PACKAGE = BUILD / f"standalone-package-{VERSION}"
HUD_BUILD = BUILD / f"hud-{VERSION}"
PACKAGE_NAME = f"Endfield-3D-Map-{VERSION}-win-x64"
DEFAULT_MINHOOK = APP / "third_party/minhook"
from freeze_hud import copy_notices, freeze
from hud_integrity import integrity_header


def clear_build_directory(path: Path) -> None:
    if (BUILD.resolve() != APP / "build" or path.resolve().parent != BUILD.resolve()
            or path.is_symlink() or path.is_junction()):
        raise ValueError(f"Unexpected build directory: {path}")
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True)


def version_info(description: str, filename: str):
    from PyInstaller.utils.win32 import versioninfo

    file_version = (*map(int, VERSION.split(".")), 0)
    return versioninfo.VSVersionInfo(
        ffi=versioninfo.FixedFileInfo(
            filevers=file_version, prodvers=file_version, mask=0x3F,
            flags=0, OS=0x40004, fileType=2 if filename.endswith(".dll") else 1,
            subtype=0, date=(0, 0)),
        kids=[
            versioninfo.StringFileInfo([
                versioninfo.StringTable("080404B0", [
                    versioninfo.StringStruct("FileDescription", description),
                    versioninfo.StringStruct("FileVersion", VERSION),
                    versioninfo.StringStruct("InternalName", Path(filename).stem),
                    versioninfo.StringStruct("OriginalFilename", filename),
                    versioninfo.StringStruct("ProductName", "终末地三视图独立版"),
                    versioninfo.StringStruct("ProductVersion", VERSION),
                ])]),
            versioninfo.VarFileInfo([versioninfo.VarStruct("Translation", [2052, 1200])]),
        ])


def stamp_version(path: Path, description: str) -> None:
    from PyInstaller.utils.win32.versioninfo import write_version_info_to_executable

    write_version_info_to_executable(str(path), version_info(description, path.name))


def require_files(paths) -> None:
    for path in paths:
        if not path.is_file():
            raise FileNotFoundError(path)


def compile_launcher(compiler: Path) -> None:
    source = APP / "native/launcher.cpp"
    require_files([compiler, source])
    subprocess.run([
        compiler, "c++", "-std=c++20", "-O2", "-municode", "-Wl,--subsystem,windows",
        source, "-luser32", "-lgdi32", "-lcomdlg32", "-lshell32", "-ladvapi32",
        "-lwintrust", "-lcrypt32",
        "-o", NATIVE / "EndfieldMap.exe",
    ], cwd=NATIVE, check=True)
    stamp_version(NATIVE / "EndfieldMap.exe", "终末地三视图启动器")
    shutil.copy2(NATIVE / "EndfieldMap.exe", STAGE / "EndfieldMap.exe")


def compile_native(compiler: Path, minhook: Path) -> None:
    sources = [minhook / "src" / name for name in (
        "buffer.c", "hook.c", "trampoline.c", "hde/hde64.c")]
    native = APP / "native"
    runtime_units = [native / name for name in ("runtime.cpp", "il2cpp_reader.cpp", "map_host.cpp")]
    require_files([compiler, minhook / "include/MinHook.h", native / "launcher.cpp", *sources, *runtime_units])
    objects = []
    for source in sources:
        output = NATIVE / f"minhook_{source.stem}.o"
        subprocess.run([compiler, "cc", "-O2", "-c", source,
                        "-I", minhook / "include", "-o", output], cwd=NATIVE, check=True)
        objects.append(output)
    subprocess.run([
        compiler, "c++", "-std=c++20", "-O2", "-shared", "-DMAP_NATIVE_RUNTIME",
        "-I", NATIVE, "-I", APP / "native", "-I", minhook / "include",
        *runtime_units, *objects, "-luser32", "-ladvapi32", "-lbcrypt",
        "-o", NATIVE / "EndfieldMapRuntime.dll",
    ], cwd=NATIVE, check=True)
    stamp_version(NATIVE / "EndfieldMapRuntime.dll", "终末地三视图运行时")
    shutil.copy2(NATIVE / "EndfieldMapRuntime.dll", STAGE / "EndfieldMapRuntime.dll")
    compile_launcher(compiler)


def compile_map_raster() -> list[Path]:
    """Build HUD drawing helpers separately from the game runtime."""
    script = APP / "build_native_map.ps1"
    require_files([script, APP / "native_map_raster.cpp", APP / "native_map_raster.py",
                   APP / "native_map_gpu.cpp", APP / "native_map_gpu.py"])
    subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                    "-File", script], cwd=APP, check=True)
    libraries = [APP / "resources/native-map" / name for name in ("MapRaster.dll", "MapGpu.dll")]
    require_files(libraries)
    return libraries


def runtime_manifest(folder: Path) -> list[tuple[str, int, str]]:
    require_files([folder / "EndfieldMapRuntime.dll", folder / "hud/EndfieldMapHUD.exe"])
    paths = [folder / "EndfieldMapRuntime.dll"]
    paths.extend(sorted(path for path in (folder / "hud").rglob("*") if path.is_file()))
    entries = []
    for path in paths:
        if path.is_symlink() or path.is_junction():
            raise ValueError(f"Unexpected runtime link: {path}")
        with path.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        entries.append((path.relative_to(folder).as_posix(), path.stat().st_size, digest))
    return entries


def validate_package() -> list[Path]:
    require_files([
        STAGE / "EndfieldMap.exe", STAGE / "EndfieldMapRuntime.dll",
        STAGE / "hud/EndfieldMapHUD.exe", STAGE / "hud/_internal/resources/map-reader/Reader.exe",
        STAGE / "hud/_internal/resources/native-map/MapRaster.dll",
        STAGE / "hud/_internal/resources/native-map/MapGpu.dll",
        STAGE / "licenses/MinHook-LICENSE.txt", STAGE / "使用说明.md",
        STAGE / "LICENSE", STAGE / "THIRD_PARTY_NOTICES.md",
        STAGE / "hud/_internal/resources/map-reader/EndfieldStudio-LICENSE.txt",
        STAGE / "hud/_internal/resources/map-reader/dotnet-LICENSE.txt",
        STAGE / "hud/_internal/resources/map-reader/dotnet-THIRD-PARTY-NOTICES.txt",
    ])
    banned_names = {
        "endfield.exe", "gameassembly.dll", "zmlruntime.dll", "zmlmodloader.exe",
        "positionprobe.dll", "mod.ini", "position-probe.lua", "endfield_map.dll",
        "lua.exe", "lua51.dll", "frida-gadget.dll", "cnkeys.json", "catalog.sqlite",
        "fmod.dll", "launcher.exe", "games.exe", "endfieldbridge.exe",
        "xxmi launcher.exe", "efvl_core.exe", "latest.json",
    }
    banned_suffixes = {".blc", ".chk", ".assets", ".bundle", ".pdb", ".iobj", ".ipdb", ".log"}
    files = []
    for path in sorted(STAGE.rglob("*")):
        if path.is_symlink() or path.is_junction():
            raise ValueError(f"Release contains a filesystem link: {path}")
        if not path.is_file():
            continue
        if path.name.lower() in banned_names or path.suffix.lower() in banned_suffixes:
            raise ValueError(f"Unexpected release file: {path.relative_to(STAGE)}")
        if "ffmpeg" in path.name.lower():
            raise ValueError(f"Unexpected media runtime: {path.relative_to(STAGE)}")
        files.append(path)

    # These native binaries should depend only on system DLLs.
    import pefile

    system_dlls = {
        "kernel32.dll", "ntdll.dll", "user32.dll", "gdi32.dll", "advapi32.dll",
        "bcrypt.dll", "shell32.dll", "comdlg32.dll", "msvcrt.dll", "ole32.dll",
        "shlwapi.dll", "comctl32.dll", "ws2_32.dll", "version.dll", "ucrtbase.dll",
        "wintrust.dll", "crypt32.dll",
        "d3d11.dll", "dxgi.dll", "d3dcompiler_47.dll",
    }
    for name in ("EndfieldMap.exe", "EndfieldMapRuntime.dll",
                 "hud/_internal/resources/native-map/MapRaster.dll",
                 "hud/_internal/resources/native-map/MapGpu.dll"):
        with pefile.PE(str(STAGE / name), fast_load=True) as binary:
            if binary.FILE_HEADER.Machine != 0x8664:
                raise ValueError(f"Expected a Windows x64 binary: {name}")
            binary.parse_data_directories(directories=[
                pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"],
                pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT"],
            ])
            imports = [*getattr(binary, "DIRECTORY_ENTRY_IMPORT", []),
                       *getattr(binary, "DIRECTORY_ENTRY_DELAY_IMPORT", [])]
            dependencies = {item.dll.decode("ascii").lower() for item in imports}
            unexpected = {name for name in dependencies - system_dlls
                          if not name.startswith("api-ms-win-crt-")}
            if unexpected:
                raise ValueError(f"Unexpected native dependencies in {name}: {sorted(unexpected)}")
    return files


def package_release(files: list[Path], preserved_runtime=None) -> Path:
    dist = APP / "dist"
    dist.mkdir(exist_ok=True)
    target = dist / f"{PACKAGE_NAME}.zip"
    pending = target.with_suffix(".zip.tmp")
    with ZipFile(pending, "w", compression=ZIP_DEFLATED, compresslevel=6) as archive:
        for file in files:
            archive.write(file, f"{PACKAGE_NAME}/{file.relative_to(STAGE).as_posix()}")
    with ZipFile(pending) as archive:
        if len(archive.namelist()) != len(files) or archive.testzip():
            raise ValueError("Release ZIP failed its contents check")
        for relative, size, digest in preserved_runtime or ():
            data = archive.read(f"{PACKAGE_NAME}/{relative}")
            if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
                raise ValueError(f"ZIP changed a preserved runtime file: {relative}")
    # A failed build keeps the previous usable directory and ZIP until this point.
    clear_build_directory(PACKAGE)
    PACKAGE.rmdir()
    STAGE.rename(PACKAGE)
    pending.replace(target)
    return target


def build_reader() -> Path:
    script = APP / "reader/build.ps1"
    require_files([script])
    subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                    "-File", script], cwd=APP, check=True)
    return BUILD / "map-reader"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zig", type=Path, default=os.environ.get("ZIG_EXE") or shutil.which("zig"),
                        help="Zig executable; defaults to ZIG_EXE or PATH.")
    parser.add_argument("--minhook-dir", type=Path, default=DEFAULT_MINHOOK)
    parser.add_argument("--reader-dir", type=Path,
                        help="Reuse a previously built reader directory; otherwise build from source.")
    parser.add_argument("--reuse-frozen", action="store_true",
                        help="Development only: reuse this version's previously frozen HUD and drawing DLLs.")
    args = parser.parse_args()
    if os.name != "nt" or sys.version_info[:2] != (3, 13) or sys.maxsize <= 2**32:
        raise RuntimeError("Use Windows x64 and 64-bit CPython 3.13.")
    if args.zig is None:
        parser.error("Zig was not found. Supply --zig, set ZIG_EXE, or add it to PATH.")
    compiler = args.zig.resolve()
    minhook = args.minhook_dir.resolve()
    require_files([compiler, minhook / "LICENSE.txt", APP / "LICENSE",
                   APP / "THIRD_PARTY_NOTICES.md", APP / "docs/INSTALL.md"])
    NATIVE.mkdir(parents=True, exist_ok=True)
    reader = args.reader_dir.resolve() if args.reader_dir else build_reader()
    reader_names = ("Reader.exe", "EndfieldStudio-LICENSE.txt", "dotnet-LICENSE.txt",
                    "dotnet-THIRD-PARTY-NOTICES.txt", "NOTICE.txt")
    require_files([reader / name for name in reader_names])
    version_file = NATIVE / "EndfieldMapHUD.version"
    version_file.write_text(str(version_info("终末地三视图", "EndfieldMapHUD.exe")), encoding="utf-8")
    if not args.reuse_frozen:
        raster_libraries = compile_map_raster()
        freeze(HUD_BUILD, version_file=version_file)
    else:
        raster_libraries = [APP / "resources/native-map" / name for name in ("MapRaster.dll", "MapGpu.dll")]
        require_files(raster_libraries)
    frozen = HUD_BUILD / "frozen/EndfieldMapHUD"
    require_files([frozen / "EndfieldMapHUD.exe"])
    clear_build_directory(STAGE)
    shutil.copytree(frozen, STAGE / "hud", ignore=shutil.ignore_patterns("opencv_videoio_ffmpeg*.dll"))
    reader_target = STAGE / "hud/_internal/resources/map-reader"
    reader_target.mkdir(parents=True, exist_ok=True)
    for name in reader_names:
        shutil.copy2(reader / name, reader_target / name)
    raster_target = STAGE / "hud/_internal/resources/native-map"
    raster_target.mkdir(parents=True, exist_ok=True)
    for library in raster_libraries:
        shutil.copy2(library, raster_target / library.name)
    stamp_version(STAGE / "hud/EndfieldMapHUD.exe", "终末地三视图")
    integrity_header(STAGE / "hud", NATIVE)
    compile_native(compiler, minhook)
    copy_notices(STAGE / "licenses", zig=compiler)
    shutil.copy2(minhook / "LICENSE.txt", STAGE / "licenses/MinHook-LICENSE.txt")
    for source, destination in (("docs/INSTALL.md", "使用说明.md"), ("LICENSE", "LICENSE"),
                                ("THIRD_PARTY_NOTICES.md", "THIRD_PARTY_NOTICES.md")):
        shutil.copy2(APP / source, STAGE / destination)
    files = validate_package()
    runtime_files = runtime_manifest(STAGE)
    target = package_release(files)
    if runtime_manifest(PACKAGE) != runtime_files:
        raise ValueError("Runtime files changed during packaging")
    with target.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    result = {"version": VERSION, "package": str(PACKAGE), "zip": str(target),
              "bytes": target.stat().st_size, "sha256": digest, "files": len(files),
              "runtime_files": len(runtime_files), "runtime_tree_sha256": hashlib.sha256(
                  json.dumps(runtime_files, ensure_ascii=False, separators=(",", ":")).encode("utf-8")).hexdigest(),
              "zip_crc_ok": True}
    audit = BUILD / "validation" / f"package-audit-{VERSION}.json"
    audit.parent.mkdir(parents=True, exist_ok=True)
    audit.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    (target.parent / "SHA256SUMS.txt").write_text(f"{digest}  {target.name}\n", encoding="ascii")
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
