"""Draw a scene's native atlas and available navigation geometry in world coordinates."""

from collections import OrderedDict
from dataclasses import is_dataclass, replace
from functools import lru_cache
import math
import os
from pathlib import Path
from threading import Lock
import time

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from mesh_regions import partition_surface, region_rgb
from native_map_gpu import camera_depth_axis
from map_orbit import IDENTITY, orientation_key, orientation_matrix, view_mask as viewport_mask, effective_view_mask


BG = (13, 19, 22, 24)
PANEL = (19, 28, 32, 62)
EDGE = (152, 173, 178, 145)
INK = "#edf3ee"
MUTED = "#a8bebc"
TEAL = "#87c6bd"
GOLD = "#ffdc42"
W, H = 960, 600
ATLAS = (14, 50, 418, 556)
ISO = (430, 50, 946, 340)
SECTION = (430, 352, 946, 556)
# Interactive toolbar windows are drawn by the desktop host over these spaces.
HEADER_TOOLS = (746, 8, 950, 42)
COMPACT_HEADER_TOOLS = (320, 6, 476, 36)

# Hollow silhouettes identify authored locations, never imply activation.
MECHANISM_COLORS = {
    "rope": (111, 204, 219), "jump": (128, 213, 164), "lift": (115, 176, 238),
    "bridge": (207, 178, 135), "platform": (132, 185, 219), "portal": (196, 157, 235),
    "teleport": (196, 157, 235), "door": (197, 185, 151), "switch": (238, 177, 111),
    "obstacle": (220, 140, 134), "hazard": (220, 140, 134), "puzzle": (190, 172, 225),
    "device": (167, 190, 193), "exit": (139, 216, 188),
}


def mechanism_icon(draw, xy, kind, color, count=1):
    """Small fixed-pixel glyphs remain sharp independently of map zoom."""
    x, y = map(round, xy)
    draw.ellipse((x-6,y-6,x+6,y+6),fill=(8,14,18,175))
    if kind in ("portal","teleport"):
        draw.ellipse((x-3,y-5,x+3,y+5),outline=color,width=1)
        draw.ellipse((x-1,y-2,x+1,y+2),outline=color,width=1)
    elif kind in ("lift","jump"):
        draw.line((x-4,y,x,y-4,x+4,y),fill=color,width=1)
        draw.line((x,y-4,x,y+4),fill=color,width=1)
        if kind=="lift":draw.line((x-4,y+1,x,y+5,x+4,y+1),fill=color,width=1)
        else:draw.line((x-4,y+5,x+4,y+5),fill=color,width=1)
    elif kind=="rope":
        draw.line((x-5,y-3,x+5,y-3,x,y+3,x-5,y-3),fill=color,width=1)
        draw.line((x,y+3,x,y+5),fill=color,width=1)
    elif kind in ("bridge","platform"):
        draw.line((x-5,y+2,x+5,y+2),fill=color,width=2)
        if kind=="bridge":draw.line((x-4,y+5,x-4,y-3,x+4,y-3,x+4,y+5),fill=color,width=1)
        else:draw.line((x-4,y-2,x-2,y-4,x-4,y-6),fill=color,width=1);draw.line((x-4,y-4,x+4,y-4),fill=color,width=1)
    elif kind in ("door","exit"):
        draw.rectangle((x-3,y-5,x+3,y+5),outline=color,width=1)
        draw.line((x,y,x+5,y),fill=color,width=1)
        if kind=="exit":draw.line((x+3,y-2,x+5,y,x+3,y+2),fill=color,width=1)
    elif kind=="switch":
        draw.rectangle((x-4,y+2,x+4,y+5),outline=color,width=1)
        draw.line((x,y+2,x+3,y-4),fill=color,width=2)
        draw.ellipse((x+1,y-6,x+5,y-2),outline=color,width=1)
    elif kind in ("hazard","obstacle"):
        draw.polygon(((x,y-5),(x+5,y+4),(x-5,y+4)),outline=color,width=1)
        draw.point((x,y+1),fill=color);draw.line((x,y-2,x,y-1),fill=color,width=1)
    else:
        draw.polygon(((x,y-5),(x+5,y),(x,y+5),(x-5,y)),outline=color,width=1)
        if kind=="puzzle":draw.line((x-2,y,x+2,y),fill=color,width=1);draw.line((x,y-2,x,y+2),fill=color,width=1)
    if count>1:
        label(draw,(x+5,y-9),str(count) if count<100 else "99+",7,color,"mono")


@lru_cache(maxsize=64)
def mechanism_sprite(kind,color):
    sprite=Image.new("RGBA",(18,18))
    mechanism_icon(ImageDraw.Draw(sprite),(8,8),kind,color)
    return sprite


@lru_cache(maxsize=202)
def mechanism_count_sprite(count,same):
    sprite=Image.new("RGBA",(24,12))
    label(ImageDraw.Draw(sprite),(1,0),str(count) if count<100 else "99+",7,
          (207,223,225,225 if same else 140),"mono")
    return sprite


def render_size(width=960, compact=False):
    """Pixel dimensions, also usable before starting a background render."""
    width = max(1, int(width))
    return width, max(1, round(width * (218 / 480 if compact else H / W)))


def _layout_mask(show_plan=True, view_mask=None, available=7):
    requested = (7 if show_plan else 6) if view_mask is None else view_mask
    return effective_view_mask((None,)*8+(requested,), available)


def _panel_layout(width, mask):
    """Destination-pixel frames shared by rendering and resource-free hit tests."""
    width, height = render_size(width)
    u = min(1., width/W)
    m, gap = max(4, round(14*u)), max(4, round(12*u))
    top, bottom = round(50*u), height-round(44*u)
    full = (m, top, width-m, bottom)
    frames = {"atlas": None, "iso_frame": None, "section_frame": None}
    selected = [(1,"atlas"),(2,"iso_frame"),(4,"section_frame")]
    selected = [(bit,name) for bit,name in selected if mask & bit]
    if len(selected) == 1:
        frames[selected[0][1]] = full
    elif mask & 1:
        split = m+round((width-2*m-gap)*404/920)
        frames["atlas"] = (m, top, split, bottom)
        if mask == 7:
            middle = top+round((bottom-top)*290/506)
            frames["iso_frame"] = (split+gap,top,width-m,middle)
            frames["section_frame"] = (split+gap,middle+gap,width-m,bottom)
        else:
            frames["iso_frame" if mask & 2 else "section_frame"] = (split+gap,top,width-m,bottom)
    else:
        middle = top+round((bottom-top)*290/506)
        frames["iso_frame"] = (m,top,width-m,middle)
        frames["section_frame"] = (m,middle+gap,width-m,bottom)
    atlas, iso, section = (frames[key] for key in ("atlas","iso_frame","section_frame"))
    plan = None if atlas is None else (atlas[0]+1,atlas[1]+round(30*u),atlas[2],atlas[3]-1)
    ib = None if iso is None else (iso[0]+round(10*u),iso[1]+round(32*u),iso[2]-round(10*u),iso[3]-round(7*u))
    sb = None if section is None else (section[0]+round(45*u),section[1]+round(32*u),section[2]-round(10*u),section[3]-round(18*u))
    return {"width":width,"height":height,"u":u,"view_mask":mask,
            "show_plan":bool(mask&1),"show_iso":bool(mask&2),"show_section":bool(mask&4),
            **frames,"plan":plan,"iso":ib,"section":sb}


def iso_content_rect(width=960, compact=False, show_plan=True, *, view_mask=None):
    """Geometry-panel hit rectangle without constructing or reading any assets."""
    if compact or width < 280:
        return None
    rect = _panel_layout(width, _layout_mask(show_plan, view_mask))["iso"]
    if rect is None:
        return None
    x,y,right,bottom = rect
    return x,y,right-x,bottom-y


@lru_cache(maxsize=48)
def font(size, style="normal"):
    root = Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts"
    candidates = {
        "bold": ["msyhbd.ttc", "Dengb.ttf", "simhei.ttf"],
        "mono": ["consolab.ttf", "segoeuib.ttf", "arialbd.ttf"],
        "normal": ["msyh.ttc", "Deng.ttf", "simsun.ttc"],
    }[style]
    for name in candidates + ["segoeui.ttf", "arial.ttf"]:
        try:
            return ImageFont.truetype(str(root / name), size)
        except OSError:
            continue
    return ImageFont.load_default(size=size)


def label(d, xy, value, size, fill=INK, style="normal", anchor="la"):
    d.text(xy, value, fill=fill, font=font(size, style), anchor=anchor,
           stroke_width=1, stroke_fill=(7, 11, 14, 225))


def fit(bounds, box):
    """Uniform projection in screen-oriented coordinates."""
    left, top, right, bottom = box
    lo, hi = bounds
    scale = min(
        (right - left) / max(1, hi[0] - lo[0]), (bottom - top) / max(1, hi[1] - lo[1])
    )
    center = (np.array([left + right, top + bottom]) - scale * (lo + hi)) * 0.5
    return scale, center


def affine_rgba(source, size, matrix, padding):
    # Pillow's RGBA affine path resamples RGBa internally but does not premultiply
    # fillcolor. Make that conversion explicit, including the low-alpha padding.
    alpha = padding[3]
    fill = tuple((channel * alpha + 127) // 255 for channel in padding[:3]) + (alpha,)
    return source.convert("RGBa").transform(
        size, Image.Transform.AFFINE, matrix,
        resample=Image.Resampling.BILINEAR, fillcolor=fill,
    ).convert("RGBA")


def iso_edge_indicator_for_point(projected, rect):
    """Fixed-pixel direction badge inside an actual displayed ISO rectangle."""
    point=np.asarray(projected,dtype=float)
    left,top,width,height=map(float,rect)
    if point.shape!=(2,) or not np.isfinite([*point,left,top,width,height]).all() or min(width,height)<28:
        return None
    if left+7 <= point[0] <= left+width-7 and top+7 <= point[1] <= top+height-7:
        return None
    middle=np.array([left+width*.5,top+height*.5])
    delta=point-middle
    length=math.hypot(float(delta[0]),float(delta[1]))
    if not length:
        return None
    direction=delta/length
    half=np.maximum(1,np.array([width,height])*.5-13)
    limits=np.divide(half,np.abs(direction),out=np.full(2,np.inf),where=np.abs(direction)>1e-12)
    center=middle+direction*float(limits.min())
    perpendicular=np.array([-direction[1],direction[0]])
    tip=center+direction*6
    base=center-direction*5
    triangle=tuple(tuple(map(float,p)) for p in (tip,base+perpendicular*4,base-perpendicular*4))
    with_label=width>=160
    badge_width=80 if with_label else 24
    text_on_right=center[0]<=middle[0]
    x=center[0]-(10 if text_on_right else 70) if with_label else center[0]-12
    x=round(max(left+1,min(left+width-badge_width-1,x)))
    y=round(max(top+1,min(top+height-25,center[1]-12)))
    text_x=center[0]+13 if text_on_right else center[0]-62
    return {"hit_rect":(x,y,badge_width,24),"triangle":triangle,
            "center":tuple(map(float,center)),"direction":tuple(map(float,direction)),
            "projected":tuple(map(float,point)),"label":"回到角色" if with_label else "",
            "label_xy":(round(text_x),y+6),"clip_rect":tuple(map(float,rect))}


def marker(d, xy, kind="point"):
    x, y = map(round, xy)
    d.ellipse((x - 6, y - 6, x + 6, y + 6), fill=(7, 12, 15, 245), outline=GOLD, width=1)
    if kind == "slice":
        d.line((x - 9, y, x - 6, y), fill=GOLD, width=1)
        d.line((x + 6, y, x + 9, y), fill=GOLD, width=1)
    d.ellipse((x - 2, y - 2, x + 2, y + 2), fill=GOLD)


def visible(xy, box):
    return box[0] + 2 <= xy[0] <= box[2] - 2 and box[1] + 2 <= xy[1] <= box[3] - 2


def dashed(d, start, end, fill, width=1, step=7):
    start, end = np.asarray(start, dtype=float), np.asarray(end, dtype=float)
    delta = end - start
    distance = float(np.linalg.norm(delta))
    if distance < 1:
        return
    for at in range(0, math.ceil(distance), step):
        a = start + delta * (at / distance)
        b = start + delta * (min(distance, at + step * .55) / distance)
        d.line((tuple(a), tuple(b)), fill=fill, width=width)


class SceneRenderer:
    def __init__(self, scene_map, plan_image=None, *, tier_loader=None, tier_images=(),
                 geometry_pending=False, cancelled=None, plan_prepared=False, shared_layers=None):
        self._cancelled = cancelled
        self.geometry_status = "loading" if geometry_pending else ""
        self.revision = 0
        self._check_cancel()
        self.scene_id = scene_map.scene_id
        self.display_name = scene_map.display_name or self.scene_id
        self.geometry_label = (
            "分区静态几何"
            if getattr(scene_map, "geometry_kind", "") == "static_partitions"
            else "可通行面"
        )
        # The bound coordinate method otherwise retains the original detailed
        # triangle tuples alongside our compact float32 triangle array.
        metadata = replace(scene_map, faces=[], face_areas=[], triangles=[]) if is_dataclass(scene_map) else scene_map
        self.map_uv = metadata.map_uv
        selected = [i for i, f in enumerate(scene_map.faces) if len(f) >= 3]
        self.faces = [scene_map.faces[i] for i in selected]
        all_areas = getattr(scene_map, "face_areas", ())
        areas = [all_areas[i] for i in selected] if len(all_areas) == len(scene_map.faces) else ()
        self.has_geometry = bool(self.faces)
        if not self.has_geometry and plan_image is None:
            raise ValueError(f"{self.display_name} 缺少可显示的底图和导航几何")
        self.plan_axes = np.array([[1.0, 0.0], [0.0, -1.0]])
        if plan_image is not None:
            origin = np.asarray(self.map_uv(0, 0))
            jacobian = np.column_stack(
                (self.map_uv(1, 0) - origin, self.map_uv(0, 1) - origin)
            )
            self.plan_axes = jacobian / np.linalg.norm(jacobian, axis=1)[:, None]
        up = -self.plan_axes[1]
        mechanisms=[]
        for item in getattr(scene_map,"mechanisms",()):
            try:
                point=np.asarray(item.position,float)
                if point.shape==(3,) and np.isfinite(point).all():mechanisms.append(item)
            except (AttributeError,TypeError,ValueError):
                continue
        self.mechanisms=tuple(mechanisms)
        self._mechanism_xyz=np.asarray([item.position for item in mechanisms],float).reshape(-1,3)
        self._mechanism_plan=self._mechanism_xyz[:,[0,2]]@self.plan_axes.T
        self._mechanism_section=self._mechanism_xyz[:,[2,1]]*[1,-1]
        self._mechanism_tiers=np.asarray([getattr(item,"tier_index",None) if getattr(item,"tier_index",None) is not None else -2147483648 for item in mechanisms],np.int64)
        self._mechanism_cache=OrderedDict()
        self.mechanism_stats={"builds":0,"hits":0,"projected":0,"drawn":0,"labels":0,"last_build_ms":0.}
        self.up_label = (
            ("+X" if up[0] > 0 else "−X")
            if abs(up[0]) > 0.5
            else ("+Z" if up[1] > 0 else "−Z")
        )
        self.vertices = (
            np.concatenate(self.faces, axis=0) if self.faces else np.empty((0, 3))
        )
        self.starts = np.r_[0, np.cumsum([len(f) for f in self.faces])].astype(np.intp)
        if self.has_geometry:
            self.lo, self.hi = self.vertices.min(0), self.vertices.max(0)
        else:
            bbox = plan_image.getbbox() or (0, 0, *plan_image.size)
            uv_corners = (
                np.array(
                    [[s, t] for s in (bbox[0], bbox[2]) for t in (bbox[1], bbox[3])]
                )
                / plan_image.size
            )
            corners = np.linalg.solve(jacobian, (uv_corners - origin).T)
            self.lo = np.array([corners[0].min(), 0, corners[1].min()])
            self.hi = np.array([corners[0].max(), 0, corners[1].max()])
        self.tri = np.asarray(scene_map.triangles, dtype=np.float32).reshape(-1, 3, 3)
        self.min_x = self.tri[:, :, 0].min(1)
        self.max_x = self.tri[:, :, 0].max(1)
        self.region_ids, self.region_colors, self.region_graph, self.boundaries, self.face_centers = partition_surface(
            self.faces, self.vertices, self.starts, areas, cancelled=cancelled)
        self.face_colors = region_rgb(self.region_colors[self.region_ids])
        horizontal = max(1, self.hi[0] - self.lo[0], self.hi[2] - self.lo[2])
        self.height_gain = round(float(np.clip(horizontal / max(1, self.hi[1] - self.lo[1]) * .24, 1.6, 3.5)), 1)
        # Oblique orthographic projection. The same matrix places both geometry
        # and the live player; the declared vertical exaggeration reveals floors.
        right, down = self.plan_axes
        self.iso_axes = np.array([[.866 * right[0] + .5 * down[0], 0, .866 * right[1] + .5 * down[1]],
                                  [-.30 * right[0] + .52 * down[0], -self.height_gain,
                                   -.30 * right[1] + .52 * down[1]]])
        # Atlas maps may be mirrored. Preserve this initial orientation through
        # the entire orbit, including views below the floor and upside down.
        self.camera_handedness = -1. if np.cross(*self.iso_axes)[1] < 0 else 1.
        self.compact_scale = 2.65
        self.follow_zoom = 1.65
        self.atlas_box = ATLAS if self.has_geometry else (14, 50, 946, 556)
        self.layer_choices = {
            None: "地表"
            if plan_image is not None
            else (
                "分区静态几何"
                if self.geometry_label == "分区静态几何"
                else "通行面投影"
            )
        }
        self.layer_choices.update(scene_map.tier_names)
        self._tier_loader = tier_loader
        self._layer_lock = Lock()
        self._shared_layers = shared_layers if shared_layers is not None else (Lock(), OrderedDict())
        self.tier = None
        self.nav_plan = self._geometry_plan() if self.has_geometry else None
        self.plan = plan_image if plan_prepared else self._prepare_plan(plan_image)
        self.full = self._full_base(raster_geometry=False)
        self._surface = (self.plan, self.full.crop(self.plan_box))
        self._neutral_panel = self._atlas_raster(
            self.plan_box, self.plan_center, self.plan_scale, None
        )
        self._layers = OrderedDict()
        shared_lock, shared_images = self._shared_layers
        with shared_lock:
            for tier, prepared in shared_images.items():
                panel = self._atlas_raster(self.plan_box, self.plan_center, self.plan_scale, prepared)
                self._layers[tier] = (prepared, panel)
        for tier, raw in tier_images:
            self.layer_choices.setdefault(tier, f"分层 {tier}")
            self._layers[tier] = self._make_layer(raw)
        self.set_layer(None)
        self._last_slice = (None, None)
        self._native_bases = OrderedDict()
        self._detail_cache = OrderedDict()
        self._detail_data = None
        self._cpu_angle_data = None
        self._gpu = None
        self._gpu_error = None
        self._gpu_frame = None
        self._static_frame = None
        self.detail_stats = {"builds": 0, "hits": 0, "faces": 0, "last_build_ms": 0}
        if self.has_geometry:
            self._ensure_gpu()
        self._check_cancel()
        self._cancelled = None

    def _check_cancel(self):
        if self._cancelled is not None and self._cancelled():
            raise InterruptedError("Scene changed during renderer preparation")

    def _header_status(self, draw):
        status = {"loading": "· 结构图准备中", "unavailable": "· 底图已就绪",
                  "plan_unavailable": "· 底图不可用"}.get(self.geometry_status, "· 自动识层")
        label(draw, (119, 30), status, 9, MUTED)

    def set_geometry_status(self, status):
        if status == self.geometry_status:
            return
        self.geometry_status = status
        self.full.paste(BG, (116, 29, 350, 44))
        self._header_status(ImageDraw.Draw(self.full))
        self.revision += 1

    def _geometry_plan(self):
        # Rasterize once so moving the compact view never walks all polygons per frame.
        extent = np.maximum(1, self.hi[[0, 2]] - self.lo[[0, 2]])
        density = min(self.compact_scale, 1534 / max(extent))
        width, height = np.ceil(extent * density).astype(int) + 2
        self.nav_density = density
        im = Image.new("RGBA", (int(width), int(height)), PANEL)
        coords = (self.vertices[:, [0, 2]] - [self.lo[0], self.hi[2]]) * [
            density,
            -density,
        ] + 1
        levels = np.add.reduceat(self.vertices[:, 1], self.starts[:-1]) / np.diff(
            self.starts
        )
        shade = np.clip((levels - self.lo[1]) / max(1, self.hi[1] - self.lo[1]), 0, 1)
        d = ImageDraw.Draw(im)
        colors = [tuple(c) + (225,) for c in np.clip(self.face_colors * (.72 + .28 * shade[:, None]), 0, 255).astype(int).tolist()]
        points = list(map(tuple, coords.tolist()))
        for number, i in enumerate(np.argsort(levels, kind="stable")):
            if number % 2048 == 0:
                self._check_cancel()
            a, b = self.starts[i : i + 2]
            d.polygon(
                points[a:b],
                fill=colors[i],
            )
            for p, q, _ in self.boundaries[i]:
                d.line((points[p], points[q]), fill=(221, 234, 234, 165))
        return im

    def _make_layer(self, raw):
        base = self._surface[0]
        backdrop = Image.blend(base, Image.new("RGBA", base.size, (18, 27, 30, 60)), 0.76) if base is not None else None
        image = self._prepare_plan(raw, backdrop)
        return image, self._atlas_raster(
            self.plan_box, self.plan_center, self.plan_scale, image
        )

    def layer_ready(self, tier):
        with self._layer_lock:
            return tier is None or tier in self._layers

    def prepare_layer(self, tier):
        """Called on the resource worker. Never change the visible layer here."""
        if self.layer_ready(tier):
            return
        if tier not in self.layer_choices or self._tier_loader is None:
            raise ValueError(f"{self.display_name} 没有图层 {tier}")
        shared_lock, shared_images = self._shared_layers
        with shared_lock:
            if tier in shared_images:
                image = shared_images[tier]
                shared_images.move_to_end(tier)
                entry = image, self._atlas_raster(self.plan_box, self.plan_center, self.plan_scale, image)
            else:
                entry = self._make_layer(self._tier_loader(tier))
                shared_images[tier] = entry[0]
                if len(shared_images) > 3:
                    shared_images.popitem(last=False)
        with self._layer_lock:
            self._layers[tier] = entry
            if len(self._layers) > 3:
                victim = next(k for k in self._layers if k not in (tier, self.tier))
                del self._layers[victim]

    def _prepare_plan(self, raw, backdrop=None):
        if raw is None:
            return None
        uv = np.array(self.map_uv(0, 0))
        step = np.hypot(self.map_uv(1, 0) - uv, self.map_uv(0, 1) - uv)
        size = tuple(
            max(1, min(limit, 2304, round(self.compact_scale / delta)))
            for limit, delta in zip(raw.size, step)
        )
        if backdrop is not None:
            size = backdrop.size
        art = raw.convert("RGBA").resize(size, Image.Resampling.LANCZOS)
        alpha = np.asarray(art.getchannel("A"), dtype=np.uint16)
        art.putalpha(Image.fromarray((alpha * 226 // 255).astype(np.uint8)))
        result = (
            backdrop.copy()
            if backdrop is not None
            else Image.new("RGBA", size, (16, 24, 28, 36))
        )
        return Image.alpha_composite(result, art)

    def set_layer(self, tier):
        with self._layer_lock:
            self.plan, panel = self._surface if tier is None else self._layers[tier]
            if tier is not None:
                self._layers.move_to_end(tier)
            self.tier = tier
        self.full.paste(panel, self.plan_box[:2])
        self._plan_title(self.full, self.layer_choices[tier])

    def _plan_title(self, image, caption):
        box = self.atlas_box
        d = ImageDraw.Draw(image)
        d.rectangle(
            (box[0] + 1, box[1] + 1, box[2] - 1, self.plan_box[1] - 1), fill=PANEL
        )
        self._title(d, box, "俯视地图", caption + "   " + self.up_label + " ↑")
        self._scale_bar(d, self.plan_box, self.plan_scale)

    def _atlas_raster(self, box, center, scale, atlas):
        left, top, right, bottom = box
        size = right - left, bottom - top
        # Inverse screen transform. The UI config is authoritative for the texture origin.
        x0, z0 = self.plan_axes.T @ ((np.array([left, top]) - center) / scale)
        right_world, down_world = self.plan_axes / scale
        if atlas is None and self.nav_plan is not None:
            n = self.nav_density
            return affine_rgba(
                self.nav_plan, size,
                (
                    right_world[0] * n,
                    down_world[0] * n,
                    (x0 - self.lo[0]) * n + 1,
                    -right_world[1] * n,
                    -down_world[1] * n,
                    (self.hi[2] - z0) * n + 1,
                ),
                PANEL,
            )
        source = atlas if atlas is not None else self._surface[0]
        uv = np.array(self.map_uv(x0, z0))
        right_uv = self.map_uv(x0 + right_world[0], z0 + right_world[1]) - uv
        down_uv = self.map_uv(x0 + down_world[0], z0 + down_world[1]) - uv
        native_size = tuple(
            max(1, min(limit, round(1 / delta)))
            for limit, delta in zip(source.size, np.hypot(right_uv, down_uv))
        )
        if source.width > native_size[0] * 1.5 or source.height > native_size[1] * 1.5:
            source = source.resize(native_size, Image.Resampling.LANCZOS)
        iw, ih = source.size
        return affine_rgba(
            source, size,
            (
                right_uv[0] * iw,
                down_uv[0] * iw,
                uv[0] * iw,
                right_uv[1] * ih,
                down_uv[1] * ih,
                uv[1] * ih,
            ),
            (16, 24, 28, 36),
        )

    @staticmethod
    def _title(d, box, title, hint):
        x, y, r, _ = box
        label(d, (x + 11, y + 6), title, 16, style="bold")
        label(d, (r - 10, y + 9), hint, 11, MUTED, anchor="ra")

    @staticmethod
    def _frame(d, box, number):
        x, y, right, bottom = box
        d.rectangle(box, fill=PANEL, outline=EDGE)
        d.line((x, y + 15, x, y, x + 26, y), fill=GOLD, width=2)
        d.line((right - 18, bottom, right, bottom, right, bottom - 15), fill=INK, width=1)
        if number != "03":  # The section's bottom edge is reserved for world-axis labels.
            label(d, (right - 5, bottom - 3), number, 10, (182, 199, 202, 190), "mono", "rb")

    def _full_base(self, *, raster_geometry=True):
        canvas = Image.new("RGBA", (W, H), BG)
        d = ImageDraw.Draw(canvas)
        d.rectangle((14, 10, 17, 35), fill=GOLD)
        title_size = next((s for s in (23, 21, 19, 17) if font(s, "bold").getlength(self.display_name) < 630), 16)
        label(d, (27, 5), self.display_name, title_size, style="bold")
        label(d, (28, 32), "FIELD / POSITION", 8, MUTED, "mono")
        self._header_status(d)
        for number, box in enumerate(
            (self.atlas_box, ISO, SECTION) if self.has_geometry else (self.atlas_box,)
        , 1):
            self._frame(d, box, f"0{number}")
        box = self.atlas_box
        self.plan_box = (box[0] + 1, box[1] + 30, box[2], box[3] - 1)
        corners = (
            np.array(
                [
                    [x, z]
                    for x in (self.lo[0], self.hi[0])
                    for z in (self.lo[2], self.hi[2])
                ]
            )
            @ self.plan_axes.T
        )
        plan_bounds = (corners.min(0) - 8, corners.max(0) + 8)
        self.plan_scale, self.plan_center = fit(plan_bounds, self.plan_box)
        canvas.paste(
            self._atlas_raster(
                self.plan_box, self.plan_center, self.plan_scale, self.plan
            ),
            self.plan_box[:2],
        )
        if not self.has_geometry:
            return canvas
        self._title(d, ISO, "立体结构", f"通行面分区 · 高差 ×{self.height_gain:g}" if self.geometry_label == "可通行面" else f"静态几何 · 高差 ×{self.height_gain:g}")
        self._title(d, SECTION, "纵向剖面", "沿 +Z · 真实高度 / m")
        self.iso_box = (ISO[0] + 10, ISO[1] + 32, ISO[2] - 10, ISO[3] - 7)
        projected = self.vertices @ self.iso_axes.T
        ground = np.array([[x, self.lo[1] - 2, z] for x in (self.lo[0], self.hi[0]) for z in (self.lo[2], self.hi[2])]) @ self.iso_axes.T
        bounds = np.concatenate((projected, ground), axis=0)
        self.iso_scale, self.iso_center = fit(
            (bounds.min(0) - 12, bounds.max(0) + 12), self.iso_box
        )
        if raster_geometry:
            self._paint_mesh(canvas, projected, self.iso_scale, self.iso_center, self.iso_box)
        else:
            self._iso_mesh = Image.new("RGBA", ((self.iso_box[2]-self.iso_box[0])*2,(self.iso_box[3]-self.iso_box[1])*2))

        self.section_box = (
            SECTION[0] + 45,
            SECTION[1] + 32,
            SECTION[2] - 10,
            SECTION[3] - 18,
        )
        x1, y1, x2, y2 = self.section_box
        self.z_scale = (x2 - x1) / (self.hi[2] - self.lo[2] + 12)
        self.y_scale = (y2 - y1) / (self.hi[1] - self.lo[1] + 18)
        self.z0, self.y0 = self.lo[2] - 6, self.hi[1] + 9
        self._section_axes(d, 1, np.zeros(2))
        # The full profile is rasterized once at 2x. Live views use a cheap
        # affine crop rather than traversing all navigation faces every frame.
        self._profile_mesh = Image.new("RGBA", ((x2 - x1) * 2, (y2 - y1) * 2), (0, 0, 0, 0))
        if not raster_geometry:
            return canvas
        profile_draw = ImageDraw.Draw(self._profile_mesh)
        profile = (self._section_xy(self.vertices[:, 2], self.vertices[:, 1]).T - [x1, y1]) * 2
        profile_points = list(map(tuple, profile.tolist()))
        profile_colors = [tuple(c) + (155,) for c in np.clip(self.face_colors * .74, 0, 255).astype(int).tolist()]
        for i, (a, b) in enumerate(zip(self.starts[:-1], self.starts[1:])):
            if i % 2048 == 0:
                self._check_cancel()
            outline = profile_points[a:b]
            profile_draw.line(outline + outline[:1], fill=profile_colors[i], width=2)
        canvas.alpha_composite(self._profile_mesh.resize((x2 - x1, y2 - y1), Image.Resampling.LANCZOS), (x1, y1))
        return canvas

    def _paint_mesh(self, canvas, projected, scale, center, box):
        left, top, right, bottom = box
        mul = 2
        mesh = Image.new("RGBA", ((right - left) * mul, (bottom - top) * mul), (0, 0, 0, 0))
        d = ImageDraw.Draw(mesh)
        points = (projected * scale + center - [left, top]) * mul
        depth = self.vertices @ camera_depth_axis(self.iso_axes,self.camera_handedness)
        lengths = np.diff(self.starts)
        def average(values):
            return np.add.reduceat(values, self.starts[:-1]) / lengths
        height = np.clip(
            (average(self.vertices[:, 1]) - self.lo[1])
            / max(1, self.hi[1] - self.lo[1]),
            0,
            1,
        )
        colors = self.face_colors * (.82 + .18 * height[:, None])
        normal = np.cross(
            self.vertices[self.starts[:-1] + 1] - self.vertices[self.starts[:-1]],
            self.vertices[self.starts[:-1] + 2] - self.vertices[self.starts[:-1]],
        )
        norm = np.linalg.norm(normal, axis=1)
        light = np.clip(
            normal[:, 0] * np.sign(normal[:, 1]) / np.maximum(norm, 1e-8), -0.7, 0.7
        )
        colors = np.clip(colors * (1 + 0.25 * light[:, None]), 0, 255).astype(int)
        # A sparse world-space ground grid and low shadow establish depth without
        # claiming that the navigation resource contains real walls/buildings.
        def ground_point(x, z):
            return tuple(((self.iso_axes @ [x, self.lo[1] - 2, z]) * scale + center - [left, top]) * mul)
        for x in np.linspace(self.lo[0], self.hi[0], 7):
            d.line((ground_point(x, self.lo[2]), ground_point(x, self.hi[2])), fill=(124, 148, 157, 68), width=1)
        for z in np.linspace(self.lo[2], self.hi[2], 7):
            d.line((ground_point(self.lo[0], z), ground_point(self.hi[0], z)), fill=(124, 148, 157, 68), width=1)
        shadow_vertices = self.vertices.copy()
        shadow_vertices[:, 1] = self.lo[1] - 2
        shadow = (shadow_vertices @ self.iso_axes.T * scale + center - [left, top]) * mul
        shadow_points = list(map(tuple, shadow.tolist()))
        for number, (a, b) in enumerate(zip(self.starts[:-1], self.starts[1:])):
            if number % 2048 == 0:
                self._check_cancel()
            d.polygon(shadow_points[a:b], fill=(8, 13, 17, 65))
        thickness = np.array([0, max(2, min(5, scale * self.height_gain * 1.5)) * mul])
        bottom_points = list(map(tuple, (points + thickness).tolist()))
        points = list(map(tuple, points.tolist()))
        top_colors = [tuple(c) + (235,) for c in colors.tolist()]
        side_colors = [tuple(c) + (205,) for c in (colors * .42).astype(int).tolist()]
        edge_colors = [tuple(c) + (235,) for c in np.clip(colors * 1.18 + 12, 0, 255).astype(int).tolist()]
        for number, i in enumerate(np.argsort(average(depth), kind="stable")):
            if number % 2048 == 0:
                self._check_cancel()
            a, b = self.starts[i : i + 2]
            for p, q, exterior in self.boundaries[i]:
                if exterior:
                    side = [points[p], points[q], bottom_points[q], bottom_points[p]]
                    d.polygon(side, fill=side_colors[i])
            d.polygon(points[a:b], fill=top_colors[i])
            for p, q, _ in self.boundaries[i]:
                d.line((points[p], points[q]), fill=edge_colors[i], width=1)
        self._iso_mesh = mesh
        canvas.alpha_composite(mesh.resize((right - left, bottom - top), Image.Resampling.LANCZOS), (left, top))
        self._draw_orientation(canvas)

    def _draw_orientation(self, canvas):
        left, _, _, bottom = self.iso_box
        axis = ImageDraw.Draw(canvas)
        origin = np.array([left + 26, bottom - 19])
        for index, title, color in ((0, "X", (213, 158, 136, 235)), (1, "Y", GOLD), (2, "Z", (135, 192, 215, 235))):
            direction = self.iso_axes[:, index]
            direction = direction / max(1e-8, np.linalg.norm(direction)) * 15
            tip = origin + direction
            axis.line((tuple(origin), tuple(tip)), fill=color, width=2)
            label(axis, tuple(tip + direction * .35), title, 9, color, "mono", "mm")

    @staticmethod
    def _scale_bar(d, box, scale):
        x, bottom = box[0] + 10, box[3] - 9
        distance = next((n for n in (100, 50, 25, 10, 5) if n * scale <= 83), 5)
        length = round(distance * scale)
        d.rectangle(
            (x - 4, bottom - 17, x + max(length, 38) + 4, bottom + 3), fill=(14, 22, 26, 180)
        )
        label(d, (x, bottom - 19), f"{distance} m", 11, INK, "mono")
        d.line(
            (x, bottom - 4, x, bottom, x + length, bottom, x + length, bottom - 4),
            fill=INK,
            width=2,
        )

    def _section_xy(self, z, y):
        return np.array(
            [
                self.section_box[0] + (z - self.z0) * self.z_scale,
                self.section_box[1] + (self.y0 - y) * self.y_scale,
            ]
        )

    def _follow_transform(self, point, box):
        """Screen affine transform shared by cached geometry and fresh XYZ markers."""
        anchor = np.array([(box[0] + box[2]) * .5, box[1] + (box[3] - box[1]) * .54])
        return self.follow_zoom, anchor - self.follow_zoom * np.asarray(point)

    @staticmethod
    def _view_raster(mesh, box, zoom, offset):
        left, top, right, bottom = box
        # Cached raster has two pixels per original screen coordinate.
        origin = ((np.array([left, top]) - offset) / zoom - [left, top]) * 2
        return mesh.transform((right - left, bottom - top), Image.Transform.AFFINE,
                              (2 / zoom, 0, origin[0], 0, 2 / zoom, origin[1]),
                              resample=Image.Resampling.BILINEAR, fillcolor=(0, 0, 0, 0))

    def _section_axes(self, d, zoom, offset):
        x1, y1, x2, y2 = self.section_box
        low_y = self.y0 - (((y2 - offset[1]) / zoom - y1) / self.y_scale)
        high_y = self.y0 - (((y1 - offset[1]) / zoom - y1) / self.y_scale)
        left_z = self.z0 + (((x1 - offset[0]) / zoom - x1) / self.z_scale)
        right_z = self.z0 + (((x2 - offset[0]) / zoom - x1) / self.z_scale)
        magnitude = 10 ** math.floor(math.log10(max(1, high_y - low_y) / 3))
        step = next(n * magnitude for n in (1, 2, 5, 10) if n * magnitude >= (high_y - low_y) / 3)
        for level in np.arange(math.ceil(low_y / step) * step, high_y + step * .01, step):
            at = self._section_xy(self.z0, level)[1] * zoom + offset[1]
            if y1 + 3 <= at <= y2 - 3:
                d.line((x1, at, x2, at), fill=(132, 154, 161, 85))
                label(d, (x1 - 6, at), f"{level:g}", 10, MUTED, "mono", "rm")
        label(d, (x1, SECTION[3] - 13), f"Z {left_z:.0f}", 9, MUTED, "mono")
        label(d, (x2, SECTION[3] - 13), f"{right_z:.0f} →", 9, MUTED, "mono", "ra")

    def _focused_views(self, image, xyz):
        """Recenter the two right views, preserving exact world-to-screen transforms."""
        iso_world = self.iso_scale * (self.iso_axes @ xyz) + self.iso_center
        iso_zoom, iso_offset = self._follow_transform(iso_world, self.iso_box)
        image.paste(PANEL, self.iso_box)
        image.alpha_composite(self._view_raster(self._iso_mesh, self.iso_box, iso_zoom, iso_offset), self.iso_box[:2])
        self._draw_orientation(image)
        section_world = self._section_xy(xyz[2], xyz[1])
        section_zoom, section_offset = self._follow_transform(section_world, self.section_box)
        image.paste(PANEL, (SECTION[0] + 1, SECTION[1] + 30, SECTION[2], SECTION[3] - 1))
        self._section_axes(ImageDraw.Draw(image), section_zoom, section_offset)
        image.alpha_composite(self._view_raster(self._profile_mesh, self.section_box, section_zoom, section_offset), self.section_box[:2])
        return (iso_zoom, iso_offset), (section_zoom, section_offset)

    def _cut(self, x):
        # Intersect detailed terrain triangles with a vertical plane through the player.
        # Reuse sub-pixel slices while stationary; marker coordinates stay unrounded.
        at = round(x, 1)
        if self._last_slice[0] == at:
            return self._last_slice[1]
        triangles = self.tri[(self.min_x <= at) & (self.max_x > at)]
        a, b = triangles, np.roll(triangles, -1, axis=1)
        hit = (a[:, :, 0] <= at) != (b[:, :, 0] <= at)
        a, b = a[hit], b[hit]
        ratio = (at - a[:, 0]) / (b[:, 0] - a[:, 0])
        edge = a + ratio[:, None] * (b - a)
        segments = self._section_xy(edge[:, 2], edge[:, 1]).T.reshape(-1, 4)
        self._last_slice = at, segments
        return segments

    def _footer(self, d, xyz):
        d.rectangle((14, 568, 946, 596), fill=(16, 24, 28, 105), outline=(137, 158, 166, 110))
        if xyz is None:
            label(d, (26, 575), "静态预览", 12, MUTED)
            return
        label(d, (26, 576), "POSITION", 10, MUTED, "mono")
        for x, axis, value in zip((157, 399, 641), "XYZ", xyz):
            label(d, (x, 575), axis, 12, MUTED, "mono")
            label(d, (x + 21, 572), f"{value:9.1f}", 17, INK, "mono")
            label(d, (x + 129, 577), "m", 10, MUTED, "mono")
        label(d, (935, 577), "NUM + / −", 9, MUTED, "mono", "ra")

    def _compact(self, xyz, neutral_caption):
        image = Image.new("RGBA", (480, 218), BG)
        d = ImageDraw.Draw(image)
        box = (0, 0, 256, 218)
        center = (self.lo + self.hi) * 0.5 if xyz is None else xyz
        scale = (
            self.compact_scale
            if xyz is not None
            else min(
                244 / max(1, self.hi[0] - self.lo[0]),
                206 / max(1, self.hi[2] - self.lo[2]),
            )
        )
        offset = np.array([128, 109]) - scale * (self.plan_axes @ center[[0, 2]])
        image.paste(
            self._atlas_raster(
                box, offset, scale, None if neutral_caption else self.plan
            ),
            (0, 0),
        )
        self._scale_bar(d, box, scale)
        d.rectangle((208, 4, 252, 28), fill=BG)
        label(d, (247, 4), self.up_label + " ↑", 12, INK, "mono", "ra")
        title_size = next(
            (
                s
                for s in (20, 18, 16, 14)
                if font(s, "bold").getlength(self.display_name) < 95
            ),
            13,
        )
        title = self.display_name
        if font(title_size, "bold").getlength(title) > 95:
            while title and font(title_size, "bold").getlength(title + "…") > 95:
                title = title[:-1]
            title += "…"
        label(d, (269, 10), title, title_size, INK, "bold")
        label(d, (270, 40), neutral_caption or self.layer_choices[self.tier], 12, MUTED)
        if xyz is None:
            label(d, (270, 74), "静态预览", 14, MUTED)
        else:
            marker(d, (128, 109))
            for n, (axis, value) in enumerate(zip("XYZ", xyz)):
                y = 73 + 43 * n
                label(d, (272, y), axis, 14, MUTED, "mono")
                label(d, (306, y - 3), f"{value:.1f}", 19, INK, "mono")
        return image

    render_size = staticmethod(render_size)

    def native_layout(self, width=960, show_plan=True, *, view_mask=None):
        """Only selected panels allocate destination pixels; legacy bool stays valid."""
        mask = _layout_mask(show_plan, view_mask, 7 if self.has_geometry and width >= 280 else 1)
        layout = _panel_layout(width, mask)
        ps, pc = None, None
        if layout["show_plan"]:
            corners = np.array([[x,z] for x in (self.lo[0],self.hi[0]) for z in (self.lo[2],self.hi[2])]) @ self.plan_axes.T
            ps, pc = fit((corners.min(0)-8,corners.max(0)+8),layout["plan"])
        return {**layout,"plan_scale":ps,"plan_center":pc}

    def iso_content_rect(self, width=960, compact=False, show_plan=True, *, view_mask=None):
        if compact or not self.has_geometry or width < 280:
            return None
        rect = self.native_layout(width,show_plan,view_mask=view_mask)["iso"]
        if rect is None:
            return None
        x,y,right,bottom = rect
        return x,y,right-x,bottom-y

    @staticmethod
    def _native_text(draw, xy, text, size, u=1., fill=INK, style="normal", anchor="la"):
        label(draw, xy, text, max(7, round(size * u)), fill, style, anchor)

    def _native_base(self, layout, plan, tier, neutral):
        cache_key = (layout["width"], layout["view_mask"], id(plan), tier, neutral, self.geometry_status)
        if cache_key in self._native_bases:
            self._native_bases.move_to_end(cache_key)
            return self._native_bases[cache_key].copy()
        w, h, u = layout["width"], layout["height"], layout["u"]
        image = Image.new("RGBA", (w, h), BG)
        d = ImageDraw.Draw(image)
        sx = lambda value: round(value * u)
        d.rectangle((sx(14), sx(10), sx(17), sx(35)), fill=GOLD)
        max_title = max(40, w - (5*max(26,round(34*min(1.,w/960)))+42) - sx(35))
        title_size = next((s for s in (23, 21, 19, 17) if font(max(7, round(s*u)), "bold").getlength(self.display_name) < max_title), 14)
        title, title_font = self.display_name, font(max(7,round(title_size*u)),"bold")
        if title_font.getlength(title)>max_title:
            while title and title_font.getlength(title+"…")>max_title:
                title=title[:-1]
            title+="…"
        self._native_text(d, (sx(27), sx(5)), title, title_size, u, style="bold")
        self._native_text(d, (sx(28), sx(32)), "FIELD / POSITION", 8, u, MUTED, "mono")
        status = {"loading": "结构图准备中", "unavailable": "底图已就绪", "plan_unavailable": "底图不可用"}.get(self.geometry_status, "自动识层")
        self._native_text(d, (sx(119), sx(30)), "· " + status, 9, u, MUTED)
        panels = [(1,layout["atlas"])] if layout["show_plan"] else []
        if layout["show_iso"]:panels.append((2,layout["iso_frame"]))
        if layout["show_section"]:panels.append((3,layout["section_frame"]))
        for n, box in panels:
            x, y, right, bottom = box
            d.rectangle(box, fill=PANEL, outline=EDGE)
            d.line((x, y+sx(15), x, y, x+sx(26), y), fill=GOLD, width=2)
            if n != 3:
                self._native_text(d, (right-4, bottom-3), f"0{n}", 10, u, MUTED, "mono", "rb")
        box = layout["plan"]
        if layout["show_plan"]:
            image.paste(self._atlas_raster(box, layout["plan_center"], layout["plan_scale"], None if neutral else plan), box[:2])
        titles = [(layout["atlas"], "俯视地图", neutral or self.layer_choices[tier])] if layout["show_plan"] else []
        if layout["show_iso"]:titles.append((layout["iso_frame"], "立体结构", f"高差 ×{self.height_gain:g}"))
        if layout["show_section"]:titles.append((layout["section_frame"], "纵向剖面", "真实高度 / m"))
        for (x, y, right, bottom), title, hint in titles:
            self._native_text(d, (x+sx(11), y+sx(6)), title, 16, u, style="bold")
            if right - x > 190:
                self._native_text(d, (right-sx(10), y+sx(9)), hint, 11, u, MUTED, anchor="ra")
        if layout["show_plan"]:self._scale_bar(d, box, layout["plan_scale"])
        self._native_bases[cache_key] = image
        while len(self._native_bases) > 3:
            self._native_bases.popitem(last=False)
        return image.copy()

    def _prepare_detail_data(self):
        if self._detail_data is not None:
            return self._detail_data
        lengths = np.diff(self.starts)
        iso = np.ascontiguousarray(self.vertices @ self.iso_axes.T, dtype=np.float64)
        section = np.ascontiguousarray(self.vertices[:, [2, 1]] * [1, -1], dtype=np.float64)
        shadow_vertices = self.vertices.copy()
        shadow_vertices[:, 1] = self.lo[1]-2
        shadow = np.ascontiguousarray(shadow_vertices @ self.iso_axes.T, dtype=np.float64)
        normal = np.cross(self.vertices[self.starts[:-1]+1] - self.vertices[self.starts[:-1]],
                          self.vertices[self.starts[:-1]+2] - self.vertices[self.starts[:-1]])
        light = np.clip(normal[:, 0] * np.sign(normal[:, 1]) / np.maximum(np.linalg.norm(normal, axis=1), 1e-8), -.7, .7)
        height = np.clip((self.face_centers[:, 1]-self.lo[1]) / max(1, self.hi[1]-self.lo[1]), 0, 1)
        colors = np.clip(self.face_colors * (.82+.18*height[:, None]) * (1+.25*light[:, None]), 0, 255).astype(int)
        rgba = lambda c, a: [tuple(row)+(a,) for row in c.tolist()]
        depth = self.face_centers @ camera_depth_axis(self.iso_axes,self.camera_handedness)
        self._detail_data = {
            "world": np.ascontiguousarray(self.vertices,dtype=np.float64),
            "iso": iso, "section": section, "lengths": lengths,
            "iso_low": np.minimum.reduceat(iso, self.starts[:-1]), "iso_high": np.maximum.reduceat(iso, self.starts[:-1]),
            "section_low": np.minimum.reduceat(section, self.starts[:-1]), "section_high": np.maximum.reduceat(section, self.starts[:-1]),
            "order": np.argsort(depth, kind="stable"),
            "top": rgba(colors, 235), "side": rgba((colors*.42).astype(int), 205),
            "edge": rgba(np.clip(colors*1.18+12, 0, 255).astype(int), 235),
            "profile": rgba(np.clip(self.face_colors*.74, 0, 255).astype(int), 155),
            "shadow": shadow,
            "edge_starts": np.r_[0,np.cumsum(list(map(len,self.boundaries)))].astype(np.int64),
            "edges": np.ascontiguousarray([edge for row in self.boundaries for edge in row],dtype=np.int64).reshape(-1,3),
        }
        for kind in ("top", "side", "edge", "profile"):
            self._detail_data[kind+"_rgba"] = np.ascontiguousarray(self._detail_data[kind],dtype=np.uint8)
        return self._detail_data

    def _ensure_gpu(self):
        if self._gpu is not None or self._gpu_error is not None:
            return
        try:
            from native_map_gpu import GpuScene
            self._gpu=GpuScene(self._prepare_detail_data(),self.starts,self.lo,self.hi,
                               depth_handedness=self.camera_handedness)
            self.detail_stats["backend"]="d3d11"
        except Exception as exc:
            self._gpu_error=str(exc) or type(exc).__name__
            self.detail_stats.update(backend="cpu",gpu_error=self._gpu_error)

    @staticmethod
    def _orbit_angles(viewport):
        if viewport is None:
            return 0.,0.
        yaw,pitch=map(float,viewport[:2])
        if not math.isfinite(yaw) or not math.isfinite(pitch):
            return 0.,0.
        return round((yaw+180)%360-180,5), round((pitch+180)%360-180,5)

    def orbit_axes(self,viewport=None):
        yaw,pitch=self._orbit_angles(viewport)
        if yaw==0 and pitch==0:
            axes=self.iso_axes
        else:
            yaw=math.radians(30+yaw);pitch=math.radians(36.86989765+pitch)
            right,down=self.plan_axes
            horizontal=math.cos(yaw)*right+math.sin(yaw)*down
            vertical=(-math.sin(yaw)*right+math.cos(yaw)*down)*math.sin(pitch)
            axes=np.array([[horizontal[0],0,horizontal[1]],[vertical[0],-self.height_gain*math.cos(pitch)/.8,vertical[1]]])
        orientation=orientation_key(viewport)
        if orientation==IDENTITY:
            return axes
        # Complete the original projection in the exaggerated world metric,
        # then rotate all three screen-space rows together. Rotating a 2D
        # projection or adding Euler angles would flip gestures at its poles.
        stretch=np.array([1.,self.height_gain/.8,1.])
        unscaled=axes/stretch
        front=camera_depth_axis(unscaled,self.camera_handedness)
        front/=max(float(np.linalg.norm(front)),1e-12)
        camera=np.vstack((axes,front*stretch))
        return np.asarray(orientation_matrix(orientation))[:2]@camera

    def _native_iso(self,size,scale,offset,axes):
        if self._gpu is not None:
            key=(size,float(scale),tuple(offset),axes.tobytes())
            if self._gpu_frame is not None and self._gpu_frame[0]==key:
                self.detail_stats["gpu_cached"]=True
                return self._gpu_frame[1]
            try:
                image=self._gpu.render(size,axes,scale,offset,self.lo,self.hi)
                self._gpu_frame=key,image
                self.detail_stats.update(gpu_cached=False,gpu_draw_readback_ms=self._gpu.last_timing["total_ms"],
                                         gpu_wait_readback_ms=self._gpu.last_timing["wait_readback_ms"])
                return image
            except Exception as exc:
                self._gpu.close();self._gpu=None;self._gpu_frame=None
                self._gpu_error=str(exc) or type(exc).__name__
                self.detail_stats.update(backend="cpu",gpu_error=self._gpu_error)
        return self._detail_raster("iso",size,scale,offset,axes=axes)

    def _detail_raster(self, kind, size, scale, offset, *, axes=None):
        """Rasterize only visible original polygons, with a reusable padded viewport.

        Density is always at least one cached pixel per destination pixel. Zooming
        therefore requests new vector detail, never magnifies the old 960px map.
        """
        scale, offset = np.broadcast_to(scale, (2,)).astype(float), np.asarray(offset, float)
        lower, upper = -offset / scale, (np.asarray(size)-offset) / scale
        levels = tuple(np.ceil(np.log2(np.maximum(scale, 1e-8))*4).astype(int))
        density = np.power(2., np.asarray(levels)/4)
        key = kind, levels, axes.tobytes() if axes is not None else None
        cached = self._detail_cache.get(key)
        if cached is not None and np.all(lower >= cached[1]) and np.all(upper <= cached[2]):
            self.detail_stats["hits"] += 1
            self._detail_cache.move_to_end(key)
        else:
            started = time.perf_counter()
            data = self._prepare_detail_data()
            if kind=="iso" and axes is not None and not np.array_equal(axes,self.iso_axes):
                angle_key=axes.tobytes()
                if self._cpu_angle_data is None or self._cpu_angle_data[0]!=angle_key:
                    data=dict(data)
                    data["iso"]=np.ascontiguousarray(self.vertices@axes.T)
                    shadow=self.vertices.copy();shadow[:,1]=self.lo[1]-2
                    data["shadow"]=np.ascontiguousarray(shadow@axes.T)
                    data["iso_low"]=np.minimum.reduceat(data["iso"],self.starts[:-1])
                    data["iso_high"]=np.maximum.reduceat(data["iso"],self.starts[:-1])
                    data["order"]=np.argsort(self.face_centers@camera_depth_axis(axes,self.camera_handedness),kind="stable")
                    self._cpu_angle_data=angle_key,data
                data=self._cpu_angle_data[1]
            padding = np.maximum(24., np.asarray(size)*.16) / scale
            low = np.floor((lower-padding)*density) / density
            pixels = np.maximum(1, np.ceil((upper+padding-low)*density).astype(int))
            high = low + pixels/density
            mask = np.all(data[kind+"_high"] >= low, axis=1) & np.all(data[kind+"_low"] <= high, axis=1)
            selected = data["order"][mask[data["order"]]] if kind == "iso" else np.flatnonzero(mask)
            thickness = max(2., min(5., float(density[1]*abs((self.iso_axes if axes is None else axes)[1,1])*1.5)))
            grid = []
            if kind == "iso":
                matrix=self.iso_axes if axes is None else axes
                point = lambda x,z: matrix @ [x,self.lo[1]-2,z]
                for x in np.linspace(self.lo[0],self.hi[0],7):
                    grid.append([*point(x,self.lo[2]),*point(x,self.hi[2])])
                for z in np.linspace(self.lo[2],self.hi[2],7):
                    grid.append([*point(self.lo[0],z),*point(self.hi[0],z)])
            from native_map_raster import rasterize
            mesh = rasterize(data,kind,selected,self.starts,pixels,low,density,thickness,grid)
            if mesh is None:
                mesh = self._python_detail_raster(kind,data,selected,pixels,low,density,thickness,axes)
            cached = mesh, low, high
            self._detail_cache[key] = cached
            self._detail_cache.move_to_end(key)
            while len(self._detail_cache) > 4:
                self._detail_cache.popitem(last=False)
            self.detail_stats.update(builds=self.detail_stats["builds"]+1, faces=len(selected),
                                     last_build_ms=(time.perf_counter()-started)*1000)
        source, origin, _ = cached
        factor = density/scale
        shift = (lower-origin)*density
        return source.transform(size, Image.Transform.AFFINE,
                                (factor[0], 0, shift[0], 0, factor[1], shift[1]),
                                resample=Image.Resampling.BILINEAR, fillcolor=(0, 0, 0, 0))

    def _python_detail_raster(self,kind,data,selected,pixels,low,density,thickness,axes=None):
            # Portable fallback, retained for development without the optional DLL.
            mesh = Image.new("RGBA", tuple(map(int,pixels)), (0,0,0,0))
            d = ImageDraw.Draw(mesh)
            lengths = data["lengths"][selected]
            ends = np.r_[0, np.cumsum(lengths)]
            indices = np.repeat(self.starts[selected], lengths) + np.arange(ends[-1]) - np.repeat(ends[:-1], lengths)
            points = list(map(tuple, ((data[kind][indices]-low)*density).tolist()))
            if kind == "iso":
                self._draw_detail_ground(d, low, density, axes)
                lookup = np.empty(len(self.vertices), dtype=np.int32)
                lookup[indices] = np.arange(len(indices))
                for n, i in enumerate(selected):
                    a, b = ends[n:n+2]
                    for p, q, exterior in self.boundaries[i]:
                        if exterior:
                            p, q = points[lookup[p]], points[lookup[q]]
                            d.polygon((p, q, (q[0], q[1]+thickness), (p[0], p[1]+thickness)), fill=data["side"][i])
                    d.polygon(points[a:b], fill=data["top"][i])
                    for p, q, _ in self.boundaries[i]:
                        d.line((points[lookup[p]], points[lookup[q]]), fill=data["edge"][i], width=1)
            else:
                for n, i in enumerate(selected):
                    a, b = ends[n:n+2]
                    ring = points[a:b]
                    d.line(ring + ring[:1], fill=data["profile"][i], width=1)
            return mesh

    def _draw_detail_ground(self, draw, low, density, axes=None):
        matrix=self.iso_axes if axes is None else axes
        ground = lambda x, z: tuple(((matrix @ [x, self.lo[1]-2, z])-low)*density)
        for x in np.linspace(self.lo[0], self.hi[0], 7):
            draw.line((ground(x, self.lo[2]), ground(x, self.hi[2])), fill=(124, 148, 157, 68))
        for z in np.linspace(self.lo[2], self.hi[2], 7):
            draw.line((ground(self.lo[0], z), ground(self.hi[0], z)), fill=(124, 148, 157, 68))

    def native_transforms(self, layout, xyz, viewport=None):
        """Exact projections for visible geometry; absent panels return (None, None)."""
        iso_scale = iso_offset = section_scale = section_offset = None
        if layout["show_iso"]:
            il,it,ir,ib = layout["iso"]
            fitted = min((ir-il)/(self.iso_box[2]-self.iso_box[0]),(ib-it)/(self.iso_box[3]-self.iso_box[1]))
            size_gain = math.sqrt(fitted) if fitted > 1 else fitted
            zoom, anchor = 1., xyz
            axes = self.orbit_axes(viewport)
            if viewport is not None:
                zoom = float(np.clip(viewport[2],.5,4.))
                if not viewport[3] and len(viewport)>4 and viewport[4] is not None:
                    anchor = np.asarray(viewport[4],float)
            iso_scale = self.iso_scale*size_gain*(self.follow_zoom if anchor is not None else 1.)*zoom
            target = np.array([(il+ir)*.5,it+(ib-it)*.54])
            if viewport is not None and len(viewport)>=7:
                pan = np.asarray(viewport[5:7],float)
                if np.isfinite(pan).all():target += pan*[ir-il,ib-it]
            projected = axes@((self.lo+self.hi)*.5 if anchor is None else anchor)
            iso_offset = target-projected*iso_scale
        if layout["show_section"]:
            sl,st,sr,sb = layout["section"]
            section_scale = np.array([(sr-sl)/(self.hi[2]-self.lo[2]+12),(sb-st)/(self.hi[1]-self.lo[1]+18)])
            if xyz is None:
                section_offset = np.array([sl-self.z0*section_scale[0],st+self.y0*section_scale[1]])
            else:
                section_scale *= self.follow_zoom
                section_offset = np.array([(sl+sr)*.5,st+(sb-st)*.54])-xyz[[2,1]]*[1,-1]*section_scale
        return (iso_scale,iso_offset),(section_scale,section_offset)

    def _native_section_axes(self, draw, layout, scale, offset):
        x1, y1, x2, y2 = layout["section"]
        low_y, high_y = (offset[1]-y2)/scale[1], (offset[1]-y1)/scale[1]
        magnitude = 10 ** math.floor(math.log10(max(1, high_y-low_y)/3))
        step = next(n*magnitude for n in (1, 2, 5, 10) if n*magnitude >= (high_y-low_y)/3)
        for y in np.arange(math.ceil(low_y/step)*step, high_y+step*.01, step):
            at = offset[1]-y*scale[1]
            if y1+3 <= at <= y2-3:
                draw.line((x1, at, x2, at), fill=(132, 154, 161, 85))
                self._native_text(draw, (x1-6, at), f"{y:g}", 10, layout["u"], MUTED, "mono", "rm")
        bottom = layout["section_frame"][3]-round(13*layout["u"])
        for x, anchor, text in ((x1, "la", f"Z {(x1-offset[0])/scale[0]:.0f}"), (x2, "ra", f"{(x2-offset[0])/scale[0]:.0f} →")):
            self._native_text(draw, (x, bottom), text, 9, layout["u"], MUTED, "mono", anchor)

    def _native_footer(self, draw, layout, xyz):
        w, h, u = layout["width"], layout["height"], layout["u"]
        left, right, top = round(14*u), w-round(14*u), h-round(32*u)
        draw.rectangle((left, top, right, h-round(4*u)), fill=(16, 24, 28, 105), outline=(137, 158, 166, 110))
        if xyz is None:
            self._native_text(draw, (left+round(12*u), top+round(7*u)), "静态预览", 12, u, MUTED)
            return
        self._native_text(draw, (left+round(12*u), top+round(8*u)), "POS" if w < 720 else "POSITION", 10, u, MUTED, "mono")
        for x, axis, value in zip((w*.164, w*.416, w*.668), "XYZ", xyz):
            self._native_text(draw, (x, top+round(7*u)), axis, 12, u, MUTED, "mono")
            self._native_text(draw, (x+round(21*u), top+round(4*u)), f"{value:9.1f}", 17, u, INK, "mono")
        if w >= 700:
            self._native_text(draw, (right-10, top+9), "m · NUM + / −", 9, u, MUTED, "mono", "ra")

    def _mechanism_layer(self, panel, box, scale, offset, xyz, tier, axes=None):
        """Vectorized projection/culling followed by bounded fixed-pixel work.

        Authored positions and two constant projections are prepared once. The
        raster cache depends on camera and floor, not player XY, for plan maps.
        Dense screen cells retain the closest-floor glyph and a count badge.
        """
        width,height=box[2]-box[0],box[3]-box[1]
        local_offset=np.asarray(offset)-box[:2]
        height_band=None if xyz is None else math.floor(float(xyz[1])/4)
        slice_band=None if xyz is None or panel!="section" else math.floor(float(xyz[0])/8)
        key=(panel,width,height,tuple(np.asarray(scale).ravel()),tuple(local_offset),tier,height_band,slice_band,
             None if axes is None else tuple(np.asarray(axes).ravel()))
        cached=self._mechanism_cache.get(key)
        if cached is not None:
            self._mechanism_cache.move_to_end(key)
            self.mechanism_stats["hits"]+=1
            self.mechanism_stats["drawn"]=len(cached[1])
            return cached
        started=time.perf_counter()
        world=self._mechanism_plan if panel=="plan" else self._mechanism_section if panel=="section" else self._mechanism_xyz@axes.T
        points=world*scale+local_offset
        ids=np.flatnonzero((points[:,0]>=8)&(points[:,0]<width-12)&(points[:,1]>=12)&(points[:,1]<height-10))
        same=np.ones(len(self.mechanisms),dtype=bool)
        separation=np.zeros(len(self.mechanisms))
        if height_band is not None:
            separation=np.abs(self._mechanism_xyz[:,1]-(height_band*4+2))
            same=separation<=6
        if tier is not None:
            known=self._mechanism_tiers!=-2147483648
            same[known]=self._mechanism_tiers[known]==tier
        if slice_band is not None:
            same &= np.abs(self._mechanism_xyz[:,0]-(slice_band*8+4))<=max(8,(self.hi[0]-self.lo[0])*.02)
        # Screen-cell aggregation bounds drawing even for thousands of authored
        # points; a larger window naturally reveals more individual locations.
        cell=max(15,math.ceil(math.sqrt(max(1,width*height)/650)))
        ids=ids[np.lexsort((ids,separation[ids],~same[ids]))]
        cells=np.floor_divide(points[ids],cell).astype(np.int64)
        cell_ids=cells[:,1]*(math.ceil(width/cell)+1)+cells[:,0]
        _,first,counts=np.unique(cell_ids,return_index=True,return_counts=True)
        ids=ids[first]
        layer=Image.new("RGBA",(width,height))
        entries=[]
        for index,count in zip(ids,counts):
            item=self.mechanisms[index]
            color=MECHANISM_COLORS.get(item.kind,MECHANISM_COLORS["device"])+(225 if same[index] else 105,)
            point=tuple(points[index])
            x,y=map(round,point)
            layer.alpha_composite(mechanism_sprite(item.kind,color),(x-8,y-8))
            if count>1:layer.alpha_composite(mechanism_count_sprite(min(100,int(count)),bool(same[index])),(x+4,y-9))
            entries.append((int(index),point,int(count),bool(same[index])))
        cached=layer,tuple(entries)
        self._mechanism_cache[key]=cached
        while len(self._mechanism_cache)>6 or (len(self._mechanism_cache)>1 and sum(v[0].width*v[0].height for v in self._mechanism_cache.values())>12000000):
            self._mechanism_cache.popitem(last=False)
        self.mechanism_stats.update(builds=self.mechanism_stats["builds"]+1,projected=len(points),drawn=len(entries),last_build_ms=(time.perf_counter()-started)*1000)
        return cached

    def _draw_mechanisms(self,image,panel,box,scale,offset,xyz,tier,axes=None):
        if not self.mechanisms:
            return
        layer,entries=self._mechanism_layer(panel,box,scale,offset,xyz,tier,axes)
        image.alpha_composite(layer,box[:2])
        self.mechanism_stats["labels"]=0
        if xyz is None or not entries:
            return
        player=(self.plan_axes@xyz[[0,2]] if panel=="plan" else xyz[[2,1]]*[1,-1] if panel=="section" else axes@xyz)*scale+offset
        occupied=[(player[0]-17,player[1]-17,player[0]+17,player[1]+17),
                  (box[0],box[1],box[2],box[1]+18),(box[0],box[3]-22,box[2],box[3])]
        indexes=np.asarray([entry[0] for entry in entries],int)
        distance=np.linalg.norm(self._mechanism_xyz[indexes]-xyz,axis=1)
        candidates=np.argsort(distance,kind="stable")
        draw=ImageDraw.Draw(image)
        for candidate in candidates:
            if self.mechanism_stats["labels"]>=4 or distance[candidate]>90:
                break
            index,local,count,same=entries[candidate]
            point=np.asarray(local)+box[:2]
            item=self.mechanisms[index]
            delta=float(item.position[1]-xyz[1])
            text=item.label[:9]
            if count>1:text+=f" +{count-1}"
            if abs(delta)>=4:text+=f" {'↑' if delta>0 else '↓'}{abs(delta):.0f}m"
            text_width=math.ceil(font(9).getlength(text))+4
            for left,top in ((point[0]+9,point[1]-7),(point[0]-text_width-9,point[1]-7),(point[0]+9,point[1]+9)):
                rect=(round(left),round(top),round(left+text_width),round(top+14))
                if rect[0]<box[0]+2 or rect[1]<box[1]+2 or rect[2]>box[2]-2 or rect[3]>box[3]-2:
                    continue
                if any(rect[0]<b[2] and rect[2]>b[0] and rect[1]<b[3] and rect[3]>b[1] for b in occupied):
                    continue
                draw.rectangle(rect,fill=(8,14,18,170))
                color=MECHANISM_COLORS.get(item.kind,MECHANISM_COLORS["device"])+(235 if same else 170,)
                label(draw,(rect[0]+2,rect[1]),text,9,color)
                occupied.append(rect)
                self.mechanism_stats["labels"]+=1
                break

    def _native_compact(self, xyz, neutral, width, plan, tier):
        w, h = render_size(width, True)
        u, map_width = min(1., w/480), round(w*256/480)
        image = Image.new("RGBA", (w, h), BG)
        box = (0, 0, map_width, h)
        center = (self.lo+self.hi)*.5 if xyz is None else xyz
        scale = self.compact_scale if xyz is not None else min((map_width-12)/max(1, self.hi[0]-self.lo[0]), (h-12)/max(1, self.hi[2]-self.lo[2]))
        anchor = np.array([map_width*.5, h*.5])
        offset = anchor-scale*(self.plan_axes @ center[[0, 2]])
        image.paste(self._atlas_raster(box, offset, scale, None if neutral else plan), (0, 0))
        self._draw_mechanisms(image,"plan",box,scale,offset,xyz,tier)
        d = ImageDraw.Draw(image)
        self._scale_bar(d, box, scale)
        text_x = map_width+round(13*u)
        title_width = max(20, w-text_x-(5*max(26,round(34*min(1.,w/960)))+42))
        title = self.display_name
        title_size = max(9, round(20*u))
        while title and font(title_size, "bold").getlength(title) > title_width:
            title = title[:-1]
        if title != self.display_name:
            title = title[:-1]+"…"
        label(d, (text_x, round(10*u)), title, title_size, INK, "bold")
        self._native_text(d, (text_x, round(40*u)), neutral or self.layer_choices[tier], 12, u, MUTED)
        if xyz is None:
            self._native_text(d, (text_x, round(74*u)), "静态预览", 14, u, MUTED)
        else:
            marker(d, anchor)
            for n, (axis, value) in enumerate(zip("XYZ", xyz)):
                y = round(h*(73+43*n)/218)
                self._native_text(d, (text_x+round(3*u), y), axis, 14, u, MUTED, "mono")
                self._native_text(d, (text_x+round(37*u), y-round(3*u)), f"{value:.1f}", 19, u, INK, "mono")
        return image

    def capture_layer(self):
        with self._layer_lock:
            return self.plan,self.tier,self.revision

    def project_iso(self,width,sample,viewport=None,display_size=None,view_sample=None):
        """Pure projection for controls; never touches geometry caches or GPU state.

        view_sample fixes the camera of an older displayed following frame while
        sample supplies the current character. Manual views already carry an anchor.
        """
        if width < 280 or not self.has_geometry or not sample or not sample.get("valid") or sample.get("scene")!=self.scene_id:
            return None
        def position(record):
            try:
                xyz=np.array([record["position"][axis] for axis in "xyz"],float)
            except (KeyError,TypeError,ValueError):
                return None
            return xyz if np.isfinite(xyz).all() else None
        xyz=position(sample)
        if xyz is None:
            return None
        camera_xyz=position(view_sample) if view_sample is not None else xyz
        source_width=max(280,int(width))
        layout=self.native_layout(source_width,view_mask=viewport_mask(viewport))
        if not layout["show_iso"]:
            return None
        (scale,offset),_=self.native_transforms(layout,camera_xyz,viewport)
        point=self.orbit_axes(viewport)@xyz*scale+offset
        size=render_size(width) if display_size is None else tuple(map(int,display_size))
        if len(size)!=2 or min(size)<=0:
            return None
        factor=np.asarray(size,float)/[layout["width"],layout["height"]]
        left,top,right,bottom=layout["iso"]
        rect=np.array([left,top,right-left,bottom-top])*np.tile(factor,2)
        point*=factor
        normalized=(point-rect[:2])/rect[2:]
        return {"point":tuple(map(float,point)),"rect":tuple(map(float,rect)),
                "normalized":tuple(map(float,normalized)),"xyz":tuple(map(float,xyz))}

    def edge_indicator(self,width,sample,viewport=None,display_size=None,view_sample=None):
        projection=self.project_iso(width,sample,viewport,display_size,view_sample)
        return None if projection is None else iso_edge_indicator_for_point(projection["point"],projection["rect"])

    iso_edge_indicator=edge_indicator

    @staticmethod
    def draw_edge_indicator(image,indicator,editable=False):
        """Draw in place on an owned presentation frame; do not pass a cached raster."""
        if indicator is None:
            return image
        d=ImageDraw.Draw(image)
        x,y,width,height=indicator["hit_rect"]
        d.rectangle((x,y,x+width-1,y+height-1),fill=(9,15,19,225),outline=GOLD if editable else EDGE)
        d.polygon(indicator["triangle"],fill=GOLD,outline=(7,11,14,255),width=1)
        if indicator["label"]:
            label(d,indicator["label_xy"],"回到角色" if editable else "角色方向",9,INK if editable else MUTED)
        return image

    def _native_profile(self,image,layout,xyz,scale,offset,tier=None):
        sl,st,sr,sb=layout["section"]
        raster=self._detail_raster("section",(sr-sl,sb-st),scale,offset-[sl,st])
        image.alpha_composite(raster,(sl,st))
        d=ImageDraw.Draw(image)
        self._native_section_axes(d,layout,scale,offset)
        self._draw_mechanisms(image,"section",layout["section"],scale,offset,xyz,tier)
        if xyz is None:
            return
        x,y,z=xyz
        point=xyz[[2,1]]*[1,-1]*scale+offset
        cut=Image.new("RGBA",(sr-sl,sb-st));cd=ImageDraw.Draw(cut)
        local=point-[sl,st]
        dashed(cd,(0,local[1]),(sr-sl,local[1]),(255,220,66,140))
        dashed(cd,local,(local[0],sb-st),(235,240,230,145))
        old=self._cut(x).reshape(-1,2)
        world=(old-self.section_box[:2])/[self.z_scale,self.y_scale]+[self.z0,-self.y0]
        for line in (world*scale+offset-[sl,st]).reshape(-1,4):
            cd.line(tuple(line),fill=(205,232,229,225))
        image.alpha_composite(cut,(sl,st))
        if visible(point,layout["section"]):
            marker(d,point,"slice")
            label(d,(max(sl+4,min(sr-70,point[0]+12)),max(st+2,min(sb-18,point[1]-19))),f"{y:.1f} m",11,GOLD,"mono")
        else:
            label(d,(sr-3,sb-2),"角色在图外",11,GOLD,anchor="rb")

    def render(self, sample=None, *, width=960, compact=False, viewport=None, editable=False, layer_snapshot=None, edge_indicator=True):
        if width < 280:
            # Very small hosts get a downsample of the same submitted layer
            # snapshot, never a racing copy of the mutable legacy canvas.
            small_view=(0.,0.,1.,True,None,0.,0.,IDENTITY,1)
            image=self.render(sample,width=280,compact=compact,viewport=small_view,editable=editable,
                              layer_snapshot=layer_snapshot,edge_indicator=False).resize(render_size(width,compact),Image.Resampling.LANCZOS)
            if edge_indicator and not compact:
                self.draw_edge_indicator(image,self.edge_indicator(width,sample,viewport),editable)
            return image
        xyz, neutral = None, None
        if sample and sample.get("valid") and sample.get("scene") == self.scene_id:
            candidate = np.array([sample["position"][k] for k in "xyz"], float)
            if np.isfinite(candidate).all():
                xyz = candidate
            caption = {"unknown": "等待楼层", "unavailable": "本层无图", "loading": "读取楼层"}.get(sample.get("display_layer_status"))
            if caption:
                neutral = ("通行面" if self.has_geometry else "地表参考")+" · "+caption
        # set_layer can run on the UI thread; it only holds this lock for the
        # immutable image references. No expensive drawing blocks input dispatch.
        plan,tier,_ = self.capture_layer() if layer_snapshot is None else layer_snapshot
        if compact:
            return self._native_compact(xyz, neutral, width, plan, tier)
        layout = self.native_layout(width,view_mask=viewport_mask(viewport))
        static_key=(width,layout["view_mask"],id(plan),tier,neutral,self.geometry_status,None if xyz is None else tuple(xyz))
        if self._static_frame is None or self._static_frame[0]!=static_key:
            base=self._native_base(layout,plan,tier,neutral)
            bd=ImageDraw.Draw(base)
            if layout["show_plan"]:
                self._draw_mechanisms(base,"plan",layout["plan"],layout["plan_scale"],layout["plan_center"],xyz,tier)
            if xyz is not None and layout["show_plan"]:
                p=layout["plan_scale"]*(self.plan_axes@xyz[[0,2]])+layout["plan_center"]
                if visible(p,layout["plan"]):marker(bd,p)
                else:label(bd,(layout["plan"][2]-3,layout["plan"][3]-2),"角色在图外",11,GOLD,anchor="rb")
            if layout["show_section"]:
                _,(scale,offset)=self.native_transforms(layout,xyz)
                self._native_profile(base,layout,xyz,scale,offset,tier)
            self._native_footer(bd,layout,xyz)
            self._static_frame=static_key,base
        image=self._static_frame[1].copy()
        d = ImageDraw.Draw(image)
        if layout["show_iso"]:
            (iscl, ioff), _ = self.native_transforms(layout, xyz, viewport)
            axes=self.orbit_axes(viewport)
            il, it, ir, ib = layout["iso"]
            image.alpha_composite(self._native_iso((ir-il,ib-it),iscl,ioff-[il,it],axes),(il,it))
            self._draw_mechanisms(image,"iso",layout["iso"],iscl,ioff,xyz,tier,axes)
            origin = np.array([il+26, ib-19])
            for index, title, color in ((0, "X", (213,158,136,235)), (1,"Y",GOLD), (2,"Z",(135,192,215,235))):
                direction = axes[:, index]
                direction = direction/max(1e-8, np.linalg.norm(direction))*15
                d.line((tuple(origin), tuple(origin+direction)), fill=color, width=2)
                label(d, tuple(origin+direction*1.35), title, 9, color, "mono", "mm")
            if ir-il >= 210:
                hint = "左键旋转 · 右键平移 · 滚轮缩放 · 双击复位" if editable else "解锁可旋转"
                label(d, (il+5,it+3), hint, 9, (185,204,204,210))
                if viewport is not None:
                    state="跟随" if viewport[3] else "浏览"
                    zoom_text=f"{float(viewport[2]):.2f}".rstrip("0").rstrip(".")
                    label(d,(ir-5,ib-4),f"{state} {zoom_text}× · 双击复位",9,GOLD,anchor="rb")
            if xyz is not None:
                x, y, z = xyz
                ip = (axes @ xyz)*iscl+ioff
                ground = (axes @ [x, self.lo[1]-2, z])*iscl+ioff
                guides = Image.new("RGBA", (ir-il, ib-it))
                dashed(ImageDraw.Draw(guides), ground-[il,it], ip-[il,it], (255,220,66,170))
                image.alpha_composite(guides, (il,it))
                indicator=iso_edge_indicator_for_point(ip,(il,it,ir-il,ib-it))
                if indicator is None and visible(ip,layout["iso"]):
                    marker(d,ip)
                elif edge_indicator:
                    self.draw_edge_indicator(image,indicator,editable)
        return image

    def _legacy_render(self, sample=None, *, width=960, compact=False):
        xyz = None
        neutral = None
        if sample and sample.get("valid") and sample.get("scene") == self.scene_id:
            pos = sample["position"]
            candidate = np.array([pos[k] for k in "xyz"], dtype=float)
            if np.isfinite(candidate).all():
                xyz = candidate
            status = sample.get("display_layer_status")
            if status in ("unknown", "unavailable", "loading"):
                status_text = {
                    "unknown": "等待楼层",
                    "unavailable": "本层无图",
                    "loading": "读取楼层",
                }[status]
                neutral = (
                    ("通行面" if self.has_geometry else "地表参考")
                    + " · "
                    + status_text
                )
        if compact:
            image = self._compact(xyz, neutral)
        else:
            image = self.full.copy()
            if neutral:
                image.paste(self._neutral_panel, self.plan_box[:2])
                self._plan_title(image, neutral)
            d = ImageDraw.Draw(image)
            if xyz is not None:
                x, y, z = xyz
                positions = [
                    (
                        self.plan_scale * (self.plan_axes @ xyz[[0, 2]])
                        + self.plan_center,
                        self.plan_box,
                    )
                ]
                if self.has_geometry:
                    (izoom, ioffset), (szoom, soffset) = self._focused_views(image, xyz)
                    iso_player = (self.iso_scale * (self.iso_axes @ xyz) + self.iso_center) * izoom + ioffset
                    ground = (self.iso_scale * (self.iso_axes @ [x, self.lo[1] - 2, z]) + self.iso_center) * izoom + ioffset
                    # Draw guides/cuts in clipped local layers so zoomed geometry
                    # can never paint across neighboring panels or their headers.
                    il, it, ir, ib = self.iso_box
                    guides = Image.new("RGBA", (ir - il, ib - it), (0, 0, 0, 0))
                    gd = ImageDraw.Draw(guides)
                    dashed(gd, ground - [il, it], iso_player - [il, it], (255, 220, 66, 170), 1)
                    if visible(ground, self.iso_box):
                        gx, gy = ground - [il, it]
                        gd.ellipse((gx - 3, gy - 1, gx + 3, gy + 1), outline=(255, 220, 66, 170))
                    image.alpha_composite(guides, (il, it))
                    section_player = self._section_xy(z, y) * szoom + soffset
                    sl, st, sr, sb = self.section_box
                    cut = Image.new("RGBA", (sr - sl, sb - st), (0, 0, 0, 0))
                    cd = ImageDraw.Draw(cut)
                    section_local = section_player - [sl, st]
                    dashed(cd, (0, section_local[1]), (sr - sl, section_local[1]), (255, 220, 66, 140))
                    dashed(cd, section_local, (section_local[0], sb - st), (235, 240, 230, 145))
                    segments = (self._cut(x).reshape(-1, 2) * szoom + soffset - [sl, st]).reshape(-1, 4)
                    for s in segments:
                        cd.line(tuple(s), fill=(205, 232, 229, 225), width=1)
                    image.alpha_composite(cut, (sl, st))
                    positions.extend(
                        (
                            (
                                iso_player,
                                self.iso_box,
                            ),
                            (section_player, self.section_box),
                        )
                    )
                for xy, box in positions:
                    if visible(xy, box):
                        marker(
                            d,
                            xy,
                            "point"
                            if box == self.plan_box or box == self.iso_box
                            else "slice",
                        )
                        if self.has_geometry and box == self.section_box:
                            tx = max(box[0] + 4, min(box[2] - 70, xy[0] + 12))
                            ty = max(box[1] + 2, min(box[3] - 18, xy[1] - 19))
                            label(d, (tx, ty), f"{y:.1f} m", 11, GOLD, "mono")
                    else:
                        label(
                            d,
                            (box[2] - 3, box[3] - 2),
                            "角色在图外",
                            12,
                            GOLD,
                            anchor="rb",
                        )
            self._footer(d, xyz)
        target_width = max(1, int(width))
        if target_width != image.width:
            image = image.resize(
                (
                    target_width,
                    max(1, round(image.height * target_width / image.width)),
                ),
                Image.Resampling.LANCZOS,
            )
        return image


# Preserve the import used by the 0.3 development tools.
QuarryRenderer = SceneRenderer
