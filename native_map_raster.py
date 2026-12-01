"""Optional accelerated CPU polygon drawing; all map access stays in map_source."""
import ctypes
from functools import lru_cache
from pathlib import Path
import sys

import numpy as np
from PIL import Image


@lru_cache(maxsize=1)
def _library():
    roots = [Path(__file__).resolve().parent, Path(sys.executable).resolve().parent]
    if getattr(sys, "_MEIPASS", None):
        roots.insert(0, Path(sys._MEIPASS))
    for root in roots:
        path = root / "resources/native-map/MapRaster.dll"
        if path.is_file():
            dll = ctypes.CDLL(str(path))
            dll.map_raster_version.restype = ctypes.c_int
            if dll.map_raster_version() != 1:
                return None
            p = ctypes.c_void_p
            i, n, f = ctypes.c_int, ctypes.c_int64, ctypes.c_double
            dll.map_raster_draw.argtypes = [p,i,i,p,p,n,p,n,p,n,p,p,n,p,p,p,f,f,f,f,f,i,p,i]
            dll.map_raster_draw.restype = ctypes.c_int
            return dll
    return None


def available():
    return _library() is not None


def rasterize(data, kind, selected, starts, pixels, low, density, thickness, grid):
    dll = _library()
    if dll is None:
        return None
    from native_map_gpu import _array,validate_geometry
    if not data.get("_native_validated",False):
        validate_geometry(data,starts)
        for name in ("iso","section","shadow"):
            values=_array(data[name],np.float64,(len(data["world"]),2),name)
            if not np.isfinite(values).all():raise ValueError("Non-finite projected vertices")
        data["_native_validated"]=True
    _array(selected,np.int64,(None,),"selected")
    if len(selected) and (selected.min()<0 or selected.max()>=len(starts)-1):raise ValueError("Invalid selected faces")
    if np.any(np.diff(starts)>16):return None
    width, height = map(int, pixels)
    if not(1<=width<=16384 and 1<=height<=16384) or not np.isfinite([*low,*density,thickness]).all() or np.any(np.asarray(density)<=0):
        raise ValueError("Invalid raster viewport")
    output = np.zeros((height,width,4), dtype=np.uint8)
    pointer = lambda array: int(array.ctypes.data) if array is not None else None
    colors = data["profile_rgba"] if kind == "section" else data["top_rgba"]
    selected = np.ascontiguousarray(selected, dtype=np.int64)
    starts = np.ascontiguousarray(starts, dtype=np.int64)
    grid = np.ascontiguousarray(grid, dtype=np.float64).reshape(-1,4)
    code = dll.map_raster_draw(pointer(output), width,height,pointer(data[kind]),
        pointer(data["shadow"]) if kind == "iso" else None, len(data[kind]),pointer(starts),len(starts)-1,
        pointer(selected),len(selected),pointer(data["edge_starts"]),pointer(data["edges"]),len(data["edges"]),
        pointer(colors),pointer(data["side_rgba"]),pointer(data["edge_rgba"]),
        float(density[0]),float(density[1]),float(low[0]),float(low[1]),float(thickness),int(kind == "section"),pointer(grid),len(grid))
    if code:
        raise ValueError(f"Native map raster rejected geometry ({code})")
    return Image.fromarray(output, "RGBA")
