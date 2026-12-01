"""Freeze the desktop HUD and retain the licenses of packaged components."""
from __future__ import annotations
from importlib import metadata
import os
from pathlib import Path
import shutil
import subprocess
import sys

APP = Path(__file__).resolve().parents[1]
RUNTIME_PACKAGES = (
    "archspec", "astc-encoder-py", "attrs", "brotli", "cffi", "cryptography",
    "etcpak", "fsspec", "lz4", "numpy", "opencv-python-headless", "packaging", "Pillow", "pycparser",
    "PyInstaller", "pywin32", "texture2ddecoder", "UnityPy", "windows-capture",
)

def fresh_build_dir(path, build):
    if (build.resolve().parent != APP / "build" or path.resolve().parent != build.resolve()
            or path.is_symlink() or path.is_junction()):
        raise ValueError(f"Temporary directory must be directly under {build}")
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True)


def freeze(build, *, version_file):
    if sys.version_info[:2] != (3, 13) or sys.maxsize <= 2**32:
        raise RuntimeError("Use the 64-bit CPython 3.13 build environment.")
    # UnityPy's default export initializer also eagerly imports its unrelated FMOD
    # audio runtime. Keep the MIT-licensed texture conversion module as a lazy
    # package import in a private build copy. Never patch installed wheel files.
    overlay = build / "map-imports"
    fresh_build_dir(overlay, build)
    unity = Path(metadata.distribution("UnityPy").locate_file("UnityPy"))
    packaged_unity = overlay / "UnityPy"
    shutil.copytree(unity, packaged_unity, ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "*.pdb"))
    (packaged_unity / "export/__init__.py").write_text(
        '"""Map build: load the requested UnityPy converter on demand."""\n', encoding="utf-8")
    env = dict(os.environ, PYTHONPATH=str(overlay), PYTHONNOUSERSITE="1", PYTHONDONTWRITEBYTECODE="1")
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    runtimes = subprocess.check_output([
        str(vswhere), "-latest", "-products", "*", "-utf8", "-find",
        r"VC\Redist\MSVC\**\x64\Microsoft.VC*.CRT\msvcp140.dll",
    ], encoding="utf-8-sig").splitlines()
    redist = next((Path(p).parent for p in runtimes if "onecore" not in p.lower()), None)
    if redist is None:
        raise RuntimeError("The Visual Studio x64 desktop VC redist is required to build this package.")
    windows = Path(os.environ["SystemRoot"])
    env["PATH"] = os.pathsep.join(map(str, (Path(sys.executable).parent, Path(sys.base_prefix),
        Path(sys.base_prefix) / "DLLs", redist, windows / "System32", windows)))
    cmd = [
        sys.executable, "-B", "-m", "PyInstaller", "--noconfirm", "--clean", "--log-level", "WARN",
        "--onedir", "--windowed", "--name", "EndfieldMapHUD", "--noupx",
        "--version-file", str(version_file),
        "--distpath", str(build / "frozen"), "--workpath", str(build / "pyinstaller"),
        "--specpath", str(build), "--paths", str(overlay), "--paths", str(APP),
        "--hidden-import", "quarry_renderer", "--hidden-import", "win32timezone",
        "--hidden-import", "win32pipe", "--hidden-import", "win32file",
        "--hidden-import", "cv2", "--hidden-import", "PIL.ImageGrab", "--hidden-import", "visual_tier",
        "--hidden-import", "windows_capture.windows_capture",
        "--collect-data", "archspec", "--collect-submodules", "astc_encoder",
        "--collect-submodules", "etcpak", "--add-data", f"{packaged_unity / 'resources/lzma.tpk'};UnityPy/resources",
    ]
    for unused in ("fmod_toolkit", "pyfmodex", "UnityPy.export.AudioClipConverter",
                   "tkinter", "_tkinter", "pytest", "test", "scipy", "matplotlib",
                   "position_source", "vision_source", "quarry_hud", "ground_check",
                   "PIL.AvifImagePlugin", "PIL._avif", "PIL.WebPImagePlugin", "PIL._webp",
                   "PIL.ImageTk", "PIL._imagingtk"):
        cmd.extend(("--exclude-module", unused))
    for name in ("msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"):
        cmd.extend(("--add-binary", f"{redist / name};."))
    cmd.append(str(APP / "quarry_app.py"))
    subprocess.run(cmd, cwd=overlay, env=env, check=True)


def copy_notices(folder, *, zig):
    folder.mkdir(parents=True)
    shutil.copy2(Path(sys.base_prefix) / "LICENSE.txt", folder / "CPython-3.13-LICENSE.txt")
    versions = [f"CPython {sys.version.split()[0]}"]
    for name in RUNTIME_PACKAGES:
        package = metadata.distribution(name)
        versions.append(f"{package.metadata['Name']} {package.version}")
        notices = [
            f for f in package.files or ()
            if not str(f).startswith("..") and any(
                word in f.name.lower() for word in ("license", "licence", "copying", "copyright", "notice"))
        ]
        if not notices:
            raise ValueError(f"Missing upstream license for {name}")
        for f in notices:
            dest = folder / name / str(f)
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(package.locate_file(f), dest)
    zig = Path(zig).resolve().parent
    for label, src in (("Zig", "LICENSE"), ("libcxx", "lib/libcxx/LICENSE.TXT"),
                       ("libcxxabi", "lib/libcxxabi/LICENSE.TXT"), ("mingw", "lib/libc/mingw/COPYING")):
        shutil.copy2(zig / src, folder / f"Runtime-{label}-LICENSE.txt")
    (folder / "已打包组件.txt").write_text("\n".join(versions) + "\n", encoding="utf-8-sig")
    shutil.copy2(APP / "THIRD_PARTY_NOTICES.md", folder / "THIRD_PARTY_NOTICES.md")
