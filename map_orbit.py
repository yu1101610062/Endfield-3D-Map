"""Small, allocation-bounded screen-space model rotations; no OS or game input."""
from __future__ import annotations

import math

IDENTITY = (1., 0., 0., 0.)  # Hamilton quaternion: w, x, y, z.


def normalize_orientation(value):
    try:
        q = tuple(map(float, value))
        length = math.hypot(*q)
        if len(q) != 4 or not all(map(math.isfinite, q)) or not math.isfinite(length) or length < 1e-12:
            return IDENTITY
    except (TypeError, ValueError, OverflowError):
        return IDENTITY
    q = tuple(v/length for v in q)
    # q and -q describe the same orientation. Canonicalization keeps cache keys
    # stable across complete turns, including a half turn with w close to zero.
    if next((v for v in q if abs(v) > 1e-12), 1.) < 0:
        q = tuple(-v for v in q)
    return q


def orientation_key(viewport):
    return normalize_orientation(viewport[7]) if viewport is not None and len(viewport) > 7 else IDENTITY


def view_mask(viewport):
    """Requested views: plan=1, model=2, section=4; legacy booleans stay valid."""
    value = viewport[8] if viewport is not None and len(viewport) > 8 else 7
    if type(value) is bool:
        return 7 if value else 6
    return (value & 7) or 7 if type(value) is int else 7


def effective_view_mask(viewport, available=7):
    """Keep a usable view without rewriting preferences for another scene."""
    available = (available & 7) or 1 if type(available) is int else 7
    return (view_mask(viewport) & available) or (available & -available)


def show_plan(viewport):
    return bool(view_mask(viewport) & 1)


def show_iso(viewport):
    return bool(view_mask(viewport) & 2)


def show_section(viewport):
    return bool(view_mask(viewport) & 4)


def multiply(left, right):
    w,x,y,z = left
    a,b,c,d = right
    return (w*a-x*b-y*c-z*d, w*b+x*a+y*d-z*c,
            w*c-x*d+y*a+z*b, w*d+x*c-y*b+z*a)


def drag_orientation(start, dx, dy, width, height):
    """Rotate a model's front toward the drag in screen right/down coordinates.

    The delta is applied in screen space, so an upside-down model still follows
    the same gesture. Two viewport widths/heights make a complete turn. Use the
    press-time orientation and cumulative displacement; delivery rate is irrelevant.
    """
    start = normalize_orientation(start)
    values = (dx,dy,width,height)
    if not all(math.isfinite(float(v)) for v in values) or min(width,height) <= 0:
        return start
    x,y = float(dx)/width, float(dy)/height
    distance = math.hypot(x,y)
    if distance < 1e-12:
        return start
    half = math.pi*distance*.5
    sine = math.sin(half)/distance
    delta = (math.cos(half), -y*sine, x*sine, 0.)
    return normalize_orientation(multiply(delta,start))


def orientation_matrix(value):
    w,x,y,z = normalize_orientation(value)
    return ((1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)),
            (2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)),
            (2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)))
