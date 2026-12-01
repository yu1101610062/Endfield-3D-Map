"""BLC catalog reader used by the portable quarry map tool.

The catalog layout and fixed format parameters follow the project's
EndfieldStudio/AnimeStudio.Endfield reader. See the bundled EndfieldStudio license.
"""
import base64
from dataclasses import dataclass
from pathlib import Path
import struct
from typing import Any
import zlib

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms

CHACHA_KEY = base64.b64decode("6VsxesT4KFadI6hr8nHctT6Eb6dckk1nHbqOOPTKUuE=")


def chacha20_apply(data: bytes, nonce12: bytes, counter: int = 1) -> bytes:
    full_nonce = struct.pack("<I", counter) + nonce12
    cipher = Cipher(algorithms.ChaCha20(CHACHA_KEY, full_nonce), mode=None)
    dec = cipher.decryptor()
    return dec.update(data) + dec.finalize()


def parse_blc_index(blc_path: Path) -> list[tuple[str, list[dict]]]:
    raw = blc_path.read_bytes()
    nonce = raw[:12]
    dec = chacha20_apply(raw[12:], nonce, counter=1)
    expected_crc = struct.unpack_from("<I", dec, len(dec) - 4)[0]
    actual_crc = zlib.crc32(dec[:-4]) & 0xFFFFFFFF
    if expected_crc != actual_crc:
        raise ValueError(f"BLC CRC mismatch in {blc_path}: {expected_crc:#x} != {actual_crc:#x}")

    pos = 0
    raw_ver = struct.unpack_from("<i", dec, pos)[0]
    pos += 4
    if raw_ver < 11:
        code_ver = raw_ver
        _ver = struct.unpack_from("<i", dec, pos)[0]
        pos += 4
    else:
        code_ver = 3

    def_tag_skip = 0 if code_ver <= 3 else (8 if code_ver >= 5 else 4)
    gname_len = struct.unpack_from("<H", dec, pos)[0]
    pos += 2 + gname_len + 8 + 4 + 8 + 1
    chunk_cnt = struct.unpack_from("<i", dec, pos)[0]
    pos += 4

    chunks = []
    for _ in range(chunk_cnt):
        chk_name = dec[pos:pos + 16].hex().upper() + ".chk"
        pos += 16 + 16 + 8 + 1 + def_tag_skip
        f_cnt = struct.unpack_from("<i", dec, pos)[0]
        pos += 4
        files = []
        for _ in range(f_cnt):
            fn_len = struct.unpack_from("<H", dec, pos)[0]
            pos += 2
            fname = dec[pos:pos + fn_len].decode("utf-8", errors="replace")
            pos += fn_len
            pos += 8 + 16 + 16  # hash + chunkMd5 + dataMd5
            off, length = struct.unpack_from("<2q", dec, pos)
            pos += 16
            pos += 1  # fileBlockType
            use_enc = dec[pos] != 0
            pos += 1
            iv_seed = 0
            if use_enc:
                iv_seed = struct.unpack_from("<q", dec, pos)[0]
                pos += 8
            pos += def_tag_skip
            files.append({
                "name": fname.replace("\\", "/"),
                "offset": off,
                "length": length,
                "encrypt": use_enc,
                "iv_seed": iv_seed,
            })
        chunks.append((chk_name, files))
    return chunks


def decode_surf_tile_id(tile_id: int) -> tuple[int, int]:
    x_cell = (tile_id & 0x7FFF) - 5000
    z_cell = (tile_id >> 15) - 5000
    return x_cell * 64, z_cell * 64


# Original project SparkBuffer table reader. The map loader uses it for the
# game's own level titles and localized tier labels.
BOOL = 0
BYTE = 1
INT = 2
LONG = 3
FLOAT = 4
DOUBLE = 5
ENUM = 6
STRING = 7
BEAN = 8
ARRAY = 9
MAP = 10


@dataclass
class BeanField:
    name: str
    ftype: int
    t2: int | None = None
    t3: int | None = None
    th: int | None = None
    th2: int | None = None


@dataclass
class BeanType:
    th: int
    name: str
    fields: list[BeanField]


class _Reader:
    __slots__ = ("buf", "pos", "beans", "enums")

    def __init__(self, buf: bytes):
        self.buf = buf
        self.pos = 0
        self.beans: dict[int, BeanType] = {}
        self.enums: dict[int, dict[int, str]] = {}

    def u8(self) -> int:
        v = self.buf[self.pos]
        self.pos += 1
        return v

    def i32(self) -> int:
        v = struct.unpack_from("<i", self.buf, self.pos)[0]
        self.pos += 4
        return v

    def i64_aligned(self) -> int:
        self.pos = (self.pos + 7) & ~7
        v = struct.unpack_from("<q", self.buf, self.pos)[0]
        self.pos += 8
        return v

    def f32(self) -> float:
        v = struct.unpack_from("<f", self.buf, self.pos)[0]
        self.pos += 4
        return v

    def f64_aligned(self) -> float:
        self.pos = (self.pos + 7) & ~7
        v = struct.unpack_from("<d", self.buf, self.pos)[0]
        self.pos += 8
        return v

    def align4(self) -> None:
        self.pos = (self.pos + 3) & ~3

    def cstr(self) -> str:
        end = self.buf.index(0, self.pos)
        s = self.buf[self.pos:end].decode("utf-8", errors="replace")
        self.pos = end + 1
        return s

    def str_at_offset(self) -> str:
        off = self.i32()
        if off == -1:
            return ""
        end = self.buf.index(0, off)
        return self.buf[off:end].decode("utf-8", errors="replace")


def parse_spark_buffer(buf: bytes) -> tuple[str, Any]:
    if len(buf) < 12:
        raise ValueError("SparkBuffer data < 12 bytes")
    type_def_off, root_def_off, data_off = struct.unpack_from("<3i", buf, 0)
    r = _Reader(buf)

    # 1. Type definitions
    r.pos = type_def_off
    td_count = r.i32()
    for _ in range(td_count):
        st = r.u8()
        r.align4()
        if st == ENUM:
            th = r.i32()
            _ename = r.cstr()
            r.align4()
            icount = r.i32()
            items: dict[int, str] = {}
            for _ in range(icount):
                iname = r.cstr()
                r.align4()
                ival = r.i32()
                items[ival] = iname
            r.enums[th] = items
        elif st == BEAN:
            bth = r.i32()
            bname = r.cstr()
            r.align4()
            fcount = r.i32()
            fields: list[BeanField] = []
            for _ in range(fcount):
                fname = r.cstr()
                ft = r.u8()
                t2 = t3 = th = th2 = None
                if ft in (ENUM, BEAN):
                    r.align4()
                    th = r.i32()
                elif ft == ARRAY:
                    t2 = r.u8()
                    if t2 in (ENUM, BEAN):
                        r.align4()
                        th = r.i32()
                elif ft == MAP:
                    t2 = r.u8()
                    t3 = r.u8()
                    if t2 in (ENUM, BEAN):
                        r.align4()
                        th = r.i32()
                    if t3 in (ENUM, BEAN):
                        r.align4()
                        th2 = r.i32()
                fields.append(BeanField(fname, ft, t2, t3, th, th2))
            r.beans[bth] = BeanType(bth, bname, fields)
        else:
            raise ValueError(f"Unexpected SparkType in typedefs: {st}")

    # 2. Root definition
    r.pos = root_def_off
    root_ft = r.u8()
    root_name = r.cstr()
    root_th = root_t2 = root_t3 = root_th2 = None
    if root_ft in (ENUM, BEAN):
        r.align4()
        root_th = r.i32()
    if root_ft == MAP:
        root_t2 = r.u8()
        root_t3 = r.u8()
        if root_t2 in (ENUM, BEAN):
            r.align4()
            root_th = r.i32()
        if root_t3 in (ENUM, BEAN):
            r.align4()
            root_th2 = r.i32()

    # 3. Value readers
    def read_bean(bean: BeanType, is_ptr: bool) -> dict[str, Any] | None:
        ptr_origin = -1
        if is_ptr:
            boff = r.i32()
            if boff == -1:
                return None
            ptr_origin = r.pos
            r.pos = boff
        obj: dict[str, Any] = {}
        n_fields = len(bean.fields)
        for idx, f in enumerate(bean.fields):
            origin = -1
            ft = f.ftype
            if ft == ARRAY:
                foff = r.i32()
                if foff == -1:
                    obj[f.name] = None
                    continue
                origin = r.pos
                r.pos = foff
                val = read_array(f)
            elif ft in (INT, ENUM):
                val = r.i32()
            elif ft == LONG:
                val = r.i64_aligned()
            elif ft == FLOAT:
                val = r.f32()
            elif ft == DOUBLE:
                val = r.f64_aligned()
            elif ft == STRING:
                val = r.str_at_offset()
            elif ft == BEAN:
                val = read_bean(r.beans[f.th], True)  # type: ignore[index]
            elif ft == BOOL:
                val = r.u8() != 0
                if idx + 1 < n_fields and bean.fields[idx + 1].ftype != BOOL:
                    r.align4()
            elif ft == MAP:
                moff = r.i32()
                morigin = r.pos
                r.pos = moff
                val = read_map_entries(f.t2, f.t3, f.th2)
                r.pos = morigin
            else:
                raise ValueError(f"Unsupported Bean field type: {ft}")
            obj[f.name] = val
            if origin >= 0:
                r.pos = origin
        if ptr_origin >= 0:
            r.pos = ptr_origin
        return obj

    def read_array(f: BeanField) -> list[Any]:
        cnt = r.i32()
        it = f.t2
        out: list[Any] = []
        for _ in range(cnt):
            if it == STRING:
                out.append(r.str_at_offset())
            elif it == BEAN:
                out.append(read_bean(r.beans[f.th], True))  # type: ignore[index]
            elif it == FLOAT:
                out.append(r.f32())
            elif it == LONG:
                out.append(r.i64_aligned())
            elif it in (INT, ENUM):
                out.append(r.i32())
            elif it == BOOL:
                out.append(r.u8() != 0)
            elif it == DOUBLE:
                out.append(r.f64_aligned())
            else:
                raise ValueError(f"Unsupported Array element type: {it}")
        return out

    def read_map_entries(kt: int | None, vt: int | None, th2: int | None) -> dict[str, Any]:
        kv_cnt = r.i32()
        r.pos += kv_cnt * 8
        res: dict[str, Any] = {}
        for _ in range(kv_cnt):
            if kt == STRING:
                k = r.str_at_offset()
            elif kt == INT:
                k = str(r.i32())
            elif kt == LONG:
                k = str(r.i64_aligned())
            else:
                raise ValueError(f"Unsupported Map key type: {kt}")

            if vt == BEAN:
                v: Any = read_bean(r.beans[th2], True)  # type: ignore[index]
            elif vt == STRING:
                v = r.str_at_offset()
            elif vt == INT:
                v = r.i32()
            elif vt == LONG:
                v = r.i64_aligned()
            elif vt == DOUBLE:
                v = r.f64_aligned()
            elif vt == FLOAT:
                v = r.f32()
            elif vt == ENUM:
                ev = r.i32()
                v = r.enums[th2].get(ev, str(ev))  # type: ignore[index]
            elif vt == BOOL:
                v = r.u8() != 0
                r.align4()
            else:
                raise ValueError(f"Unsupported Map value type: {vt}")
            res[k] = v
        return res

    r.pos = data_off
    if root_ft == BEAN:
        data = read_bean(r.beans[root_th], False)  # type: ignore[index]
    elif root_ft == MAP:
        data = read_map_entries(root_t2, root_t3, root_th2)
    else:
        raise ValueError(f"Unsupported root SparkType: {root_ft}")

    return root_name, data
