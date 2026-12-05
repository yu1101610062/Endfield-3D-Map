"""Filter static colliders by shape, activation bits and known modifiers."""

# Keep this mask in sync with supported_static_collider in assets/collision.hpp.
# These modifiers do not request ignoring player collisions. Keep dynamic,
# destructible, IgnoreCollider, AirWall and unknown options outside this policy.
STATIC_BOX_MODIFIERS = {
    "IgnoreCamera": 0x2,
    "IgnoreSkillSelect": 0x4,
    "Unwalkable": 0x8,
    "IgnoreProjectile": 0x100,
    "IgnoreBomb": 0x200,
    "Unclimbable": 0x800,
    "IgnoreEnemyFloor": 0x1000,
    "IgnoreEnemyCollision": 0x8000,
    "IgnoreTravelPoleBlock": 0x10000,
    "Stairs": 0x20000,
    "IgnoreFollow": 0x40000,
    "IgnoreWater": 0x80000,
}
STATIC_BOX_MASK = sum(STATIC_BOX_MODIFIERS.values())


def exclusion_reason(shape, version=None):
    """Older exporters may still pass a version. It only identifies the cache."""
    if not shape["key"][0].endswith("_0_0"):
        return "phase_shapes"
    packed = shape.get("layer", shape.get("layerCode"))
    if packed is None or packed & 3 != 1:
        return "unsupported_enable_trigger_bits"
    flags = shape["flags"]
    if flags == 0:
        return None
    if shape["key"][2] == "box" and flags > 0 and flags & ~STATIC_BOX_MASK == 0:
        return None
    return "unknown_options"
