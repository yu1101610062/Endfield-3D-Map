"""Record the exact frozen map HUD files that its owner may launch."""

import hashlib
import json


def integrity_header(hud, work):
    if not (hud / "EndfieldMapHUD.exe").is_file() or not (hud / "_internal").is_dir():
        raise ValueError(
            "Expected the frozen EndfieldMapHUD.exe and its _internal directory"
        )
    entries = []
    for file in sorted(hud.rglob("*")):
        if file.is_symlink() or file.is_junction():
            raise ValueError(f"Unexpected link in the HUD package: {file}")
        if not file.is_file():
            continue
        with file.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").digest()
        relative = json.dumps(file.relative_to(hud).as_posix(), ensure_ascii=True)
        values = ",".join(str(b) for b in digest)
        entries.append(f"    {{u8{relative}, {file.stat().st_size}, {{{values}}}}},")
    header = (
        """#pragma once
#include <array>
#include <cstdint>
namespace hud_package {
struct File { const char8_t* path; std::int64_t size; std::array<unsigned char,32> sha256; };
inline constexpr File files[] = {
"""
        + "\n".join(entries)
        + "\n};\n}\n"
    )
    path = work / "hud_integrity.hpp"
    temp = path.with_suffix(".tmp")
    temp.write_text(header, encoding="ascii")
    temp.replace(path)
    return len(entries)
