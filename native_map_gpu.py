"""HUD-owned hardware D3D11 offscreen renderer with bounded, explicit lifetime."""
import ctypes
from functools import lru_cache
from pathlib import Path
import sys

import numpy as np
from PIL import Image


def camera_depth_axis(axes, handedness=None):
    """View-facing normal, preserving the initial atlas handedness through turns.

    None retains the original above-surface API for older callers. Free-rotation
    scenes supply their fixed initial sign, which must not flip at the horizon.
    """
    depth=np.cross(axes[0],axes[1])
    if handedness is None:
        handedness=-1. if depth[1]<0 else 1.
    return depth*handedness


def _array(value, dtype, shape, name):
    if not isinstance(value,np.ndarray) or value.dtype != np.dtype(dtype) or not value.flags.c_contiguous:
        raise ValueError(f"{name}: expected contiguous {np.dtype(dtype)} array")
    if value.ndim != len(shape) or any(expected is not None and actual != expected for actual,expected in zip(value.shape,shape)):
        raise ValueError(f"{name}: unexpected shape")
    return value


def validate_geometry(data, starts):
    world=_array(data["world"],np.float64,(None,3),"world")
    starts=_array(starts,np.int64,(None,),"starts")
    if len(starts)<2 or starts[0]!=0 or starts[-1]!=len(world) or np.any(np.diff(starts)<3) or not np.isfinite(world).all():
        raise ValueError("Invalid or non-finite geometry coordinates/ranges")
    count=len(starts)-1
    edge_starts=_array(data["edge_starts"],np.int64,(count+1,),"edge_starts")
    edges=_array(data["edges"],np.int64,(None,3),"edges")
    if edge_starts[0]!=0 or edge_starts[-1]!=len(edges) or np.any(np.diff(edge_starts)<0):
        raise ValueError("Invalid edge ranges")
    if len(edges):
        owner=np.repeat(np.arange(count),np.diff(edge_starts))
        if np.any(edges[:,:2]<starts[owner,None]) or np.any(edges[:,:2]>=starts[owner+1,None]) or np.any((edges[:,2]<0)|(edges[:,2]>1)):
            raise ValueError("Boundary vertex index outside its face")
    for kind in ("top","side","edge","profile"):
        _array(data[kind+"_rgba"],np.uint8,(count,4),kind+"_rgba")
    return count


class _Info(ctypes.Structure):
    _fields_=[("feature",ctypes.c_uint32),("samples",ctypes.c_uint32),("hardware",ctypes.c_uint32),("reserved",ctypes.c_uint32),
              ("geometry_bytes",ctypes.c_uint64),("target_bytes",ctypes.c_uint64),("process_video_bytes",ctypes.c_uint64),("adapter",ctypes.c_wchar*128)]


class _Timing(ctypes.Structure):
    _fields_=[("submit_ms",ctypes.c_double),("wait_readback_ms",ctypes.c_double),("total_ms",ctypes.c_double)]


@lru_cache(maxsize=1)
def _library():
    roots=[Path(__file__).resolve().parent,Path(sys.executable).resolve().parent]
    if getattr(sys,"_MEIPASS",None):roots.insert(0,Path(sys._MEIPASS))
    for root in roots:
        path=root/"resources/native-map/MapGpu.dll"
        if not path.is_file():continue
        dll=ctypes.CDLL(str(path));dll.map_gpu_version.restype=ctypes.c_int
        if dll.map_gpu_version()!=1:raise RuntimeError("Unsupported MapGpu ABI")
        p,n,i=ctypes.c_void_p,ctypes.c_int64,ctypes.c_int32
        dll.map_gpu_create.argtypes=[p,n,p,n,p,p,p,p,n,p,ctypes.POINTER(i)];dll.map_gpu_create.restype=p
        dll.map_gpu_render.argtypes=[p,i,i,p,p,i,ctypes.POINTER(_Timing)];dll.map_gpu_render.restype=i
        dll.map_gpu_info.argtypes=[p,ctypes.POINTER(_Info)];dll.map_gpu_info.restype=i
        dll.map_gpu_destroy.argtypes=[p];dll.map_gpu_destroy.restype=None
        return dll
    return None


def available():
    try:return _library() is not None
    except (OSError,RuntimeError):return False


class GpuScene:
    def __init__(self,data,starts,lo,hi,*,depth_handedness=None):
        self.handle=None;self.dll=_library();self.last_timing={}
        if depth_handedness not in (None,-1.,1.):raise ValueError("Invalid camera handedness")
        self.depth_handedness=depth_handedness
        if self.dll is None:raise RuntimeError("MapGpu.dll unavailable")
        count=validate_geometry(data,starts)
        vertices=np.ascontiguousarray(data["world"],dtype=np.float32)
        bounds=np.ascontiguousarray([*lo,*hi],dtype=np.float32)
        if not np.isfinite(vertices).all() or not np.isfinite(bounds).all():raise ValueError("GPU coordinates overflow float32")
        pointer=lambda value:value.ctypes.data
        error=ctypes.c_int32()
        self.handle=self.dll.map_gpu_create(pointer(vertices),len(vertices),pointer(starts),count,pointer(data["top_rgba"]),pointer(data["side_rgba"]),
            pointer(data["edge_starts"]),pointer(data["edges"]),len(data["edges"]),pointer(bounds),ctypes.byref(error))
        if not self.handle:raise RuntimeError(f"D3D11 map device/upload failed: 0x{error.value&0xffffffff:08x}")

    def render(self,size,axes,scale,offset,lo,hi):
        if not self.handle:raise RuntimeError("GPU map device is closed")
        width,height=map(int,size)
        if not(1<=width<=4096 and 1<=height<=4096):raise ValueError("GPU viewport size is out of bounds")
        axes=np.asarray(axes,dtype=np.float64);offset=np.asarray(offset,dtype=np.float64)
        if axes.shape!=(2,3) or offset.shape!=(2,) or not np.isfinite(axes).all() or not np.isfinite(offset).all() or not np.isfinite(scale) or scale<=0:
            raise ValueError("Invalid GPU projection")
        depth=camera_depth_axis(axes,self.depth_handedness);corners=np.array([[x,y,z] for x in (lo[0],hi[0]) for y in (lo[1]-2,hi[1]) for z in (lo[2],hi[2])])
        extent=corners@depth;low,high=extent.min()-1,extent.max()+1
        matrix=np.empty((3,4),dtype=np.float32)
        matrix[0,:3]=axes[0]*(2*scale/width);matrix[0,3]=2*offset[0]/width-1
        matrix[1,:3]=axes[1]*(-2*scale/height);matrix[1,3]=1-2*offset[1]/height
        matrix[2,:3]=-depth/(high-low);matrix[2,3]=high/(high-low)
        if not np.isfinite(matrix).all():raise ValueError("GPU matrix overflow")
        output=np.empty((height,width,4),dtype=np.uint8);timing=_Timing()
        code=self.dll.map_gpu_render(self.handle,width,height,matrix.ctypes.data,output.ctypes.data,width*4,ctypes.byref(timing))
        if code:
            self.close()
            raise RuntimeError(f"D3D11 map draw/readback failed: 0x{code&0xffffffff:08x}")
        self.last_timing={key:getattr(timing,key) for key,_ in timing._fields_}
        return Image.fromarray(output)

    def info(self):
        if not self.handle:return {"hardware":False,"closed":True}
        info=_Info();code=self.dll.map_gpu_info(self.handle,ctypes.byref(info))
        if code:raise RuntimeError(f"D3D11 map info failed: 0x{code&0xffffffff:08x}")
        return {key:(bool(getattr(info,key)) if key=="hardware" else getattr(info,key)) for key,_ in info._fields_ if key!="reserved"}

    def close(self):
        if self.handle:
            handle,self.handle=self.handle,None
            self.dll.map_gpu_destroy(handle)

    def __del__(self):
        try:self.close()
        except Exception:pass
