"""Stable cartographic regions of a navigation surface, not authored game districts.

Coarse world-space cells keep tiny navmesh polygons together. Shared geometric
edges/vertices define adjacency; graph coloring gives touching regions different
colors. Neither region assignment nor color depends on the player's position.
"""
import heapq

import numpy as np


REGION_PALETTE = np.array([
    [100, 174, 190], [181, 137, 104], [137, 166, 112], [151, 139, 191],
    [187, 115, 132], [94, 166, 147], [155, 176, 197], [191, 168, 104],
    [111, 138, 196], [181, 143, 174], [143, 186, 166], [191, 154, 129],
], dtype=np.float32)


def partition_surface(faces, vertices, starts, areas=(), *, cancelled=None):
    count = len(faces)
    if not count:
        return np.empty(0, dtype=int), np.empty(0, dtype=int), [], [], np.empty((0, 3))
    lengths = np.diff(starts)
    centers = np.add.reduceat(vertices, starts[:-1], axis=0) / lengths[:, None]
    extent = np.ptp(vertices, axis=0)
    cell = float(np.clip(max(extent[0], extent[2]) / 6, 24, 120))
    height = float(np.clip(extent[1] / 7, 10, 24))
    tags = np.floor(centers / [cell, height, cell]).astype(np.int64)
    if len(areas) == count:
        tags = np.column_stack((tags, np.asarray(areas, dtype=np.int64)))
    keys, regions = np.unique(tags, axis=0, return_inverse=True)
    graph = [set() for _ in keys]
    edge_faces = {}
    vertex_regions = {}
    quantized = np.rint(vertices * 100).astype(np.int64)
    for i, (a, b) in enumerate(zip(starts[:-1], starts[1:])):
        if i % 2048 == 0 and cancelled is not None and cancelled():
            raise InterruptedError("Scene changed during geometry preparation")
        ring = [tuple(v) for v in quantized[a:b]]
        region = int(regions[i])
        for point in ring:
            neighbors = vertex_regions.setdefault(point, set())
            for other in neighbors:
                if other != region:
                    graph[region].add(other)
                    graph[other].add(region)
            neighbors.add(region)
        for offset, (p, q) in enumerate(zip(ring, ring[1:] + ring[:1])):
            edge = (p, q) if p < q else (q, p)
            edge_faces.setdefault(edge, []).append((i, int(a + offset), int(a + (offset + 1) % (b - a))))
    # Boundary segments are retained per face so the painter can occlude them in
    # depth order. Interior triangulation edges never appear as visual regions.
    boundaries = [[] for _ in faces]
    for number, entries in enumerate(edge_faces.values()):
        if number % 4096 == 0 and cancelled is not None and cancelled():
            raise InterruptedError("Scene changed during geometry preparation")
        if len(entries) == 1 or len({int(regions[e[0]]) for e in entries}) > 1:
            for face, a, b in entries:
                boundaries[face].append((a, b, len(entries) == 1))
    # T-junctions at navigation tile borders can split one long edge into
    # several short edges without sharing endpoint vertices. A conservative
    # contact test on the *actual* region bounds covers these joins as well as
    # stacked touching surfaces. Extra contacts only use another palette color.
    low = np.full((len(keys), 3), np.inf)
    high = np.full((len(keys), 3), -np.inf)
    np.minimum.at(low, regions, np.minimum.reduceat(vertices, starts[:-1], axis=0))
    np.maximum.at(high, regions, np.maximum.reduceat(vertices, starts[:-1], axis=0))
    for i in range(len(keys)):
        if i % 64 == 0 and cancelled is not None and cancelled():
            raise InterruptedError("Scene changed during geometry preparation")
        contacts = np.flatnonzero(np.all(high[i] + .015 >= low[i + 1:], axis=1)
                                 & np.all(high[i + 1:] + .015 >= low[i], axis=1)) + i + 1
        for j in contacts:
            graph[i].add(int(j))
            graph[j].add(i)
    colors = np.full(len(keys), -1, dtype=int)
    saturation = [set() for _ in keys]
    pending = [(-len(neighbors), i) for i, neighbors in enumerate(graph)]
    heap = [(0, degree, i) for degree, i in pending]
    heapq.heapify(heap)
    while heap:
        neg_sat, neg_degree, region = heapq.heappop(heap)
        if colors[region] >= 0 or -neg_sat != len(saturation[region]):
            continue
        # A spatially stable preference varies isolated islands as well. Only
        # region keys participate, never individual triangle indices.
        key = keys[region]
        preferred = int(sum(int(v) * prime for v, prime in zip(key, (13, 7, 19, 3)))) % 6
        candidates = list(range(preferred, len(REGION_PALETTE))) + list(range(preferred))
        color = next((c for c in candidates if c not in saturation[region]), len(REGION_PALETTE))
        while color in saturation[region]:
            color += 1
        colors[region] = color
        for other in graph[region]:
            if colors[other] < 0:
                saturation[other].add(color)
                heapq.heappush(heap, (-len(saturation[other]), -len(graph[other]), other))
    return regions, colors, graph, boundaries, centers


def region_rgb(color_ids):
    """Allow dense nonplanar adjacency to use additional distinct palette colors."""
    import colorsys
    out = []
    for index in color_ids:
        if index < len(REGION_PALETTE):
            out.append(REGION_PALETTE[index])
        else:
            out.append(np.array(colorsys.hsv_to_rgb((index * .61803398875) % 1, .48, .78)) * 255)
    return np.asarray(out, dtype=np.float32)
