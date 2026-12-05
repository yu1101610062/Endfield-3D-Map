# Static physical ground missing from NavMesh

Navigation now recovers standing surfaces from the installed scene's ordinary
`Data/Streaming/PC/<world>/Streaming/{Init,Streaming}ChunkData_*_0_0.bytes`.
Previously those colliders were used for obstruction tests only, while extra
standing surfaces came exclusively from DynamicStreaming and mechanism models.

`native/assets/static_supports.cpp` applies the same policy to every scene:

- Resolve the world and owned chunks from LevelConfig, never a map name,
  model-name allowlist, player coordinate, or observed travel path.
- Reuse the ECS collider decoder, actual movement-profile layer masks, enabled
  state, trigger bit and verified stationary options. Recovery is limited to
  compound bodies also represented by the existing full-solid collision cache.
- Use actual cooked collision vertices and complete transforms. Only upward
  surfaces within the existing 46-degree slope limit become candidates.
- Recover continuous planar components large enough for the character's
  footprint. Tessellation density does not affect their combined area. This
  deliberately leaves small non-planar rock facets to existing navigation;
  it is not a complete replacement NavMesh bake for arbitrary curved terrain.
- Remove areas already represented by the union of authored NavMesh polygons.
  Retained faces are clipped against real boundaries, including non-walkable
  areas. A 0.2 m vertical and 0.41 m boundary tolerance is removal-only, to avoid
  duplicating voxelization/agent-erosion rims; it never widens a physical floor.
- Merge only shared-edge, coplanar, convex polygons (at most six vertices).
  Preserve holes, different elevations, original standing collision topology,
  and the full-solid obstacles in the separate collision cache.
- Keep faces with a standing sample using the same footprint radius and sample
  refinement as the planner, both on the physical surface and on the union of
  newly uncovered faces. Thin de-duplication slivers do not create graph nodes.
  This is conservative: unsampled narrow features
  can remain omitted; no floor is invented between disconnected surfaces.
- Generate stable scene/chunk/row/shape IDs and explicit `always` activation for
  these static base resources. Conditional dynamic resources retain their
  existing runtime activation policy.

Coverage and footprint work runs in at most six worker threads in the external
asset worker, not on the game's main thread. All tasks join before publishing;
unsupported data, complexity limits and omitted geometry remain in diagnostics.
The static and dynamic support layers each have a 64 MiB budget. The existing
bounded, compressed worker transport still applies to the complete scene.
Recovered static faces are navigation-only; they do not add a dense layer of
collision geometry to the structure-map renderer or automatic camera terrain.

The planner can reuse validated reciprocal walk connectivity between active static
supports to avoid redundant nearby-pair shortcuts. A change in the active resource
set rebuilds the graph. It only groups walks with no
uncertainty, no device transition, and identical gate dependencies. Different
dynamic supports, disconnected components, conditions, jumps and falls retain their
existing validation.
Already-present static resource IDs are ignored only when comparing connectivity;
the emitted edges retain those dependencies, and removing an active model rebuilds
the graph. Regression coverage includes that removal case.

Worker transfer accepts validated convex planar polygons with three to six vertices.
The merger and receiver use the same standing-face validator; near-collinear or
otherwise invalid merges retain their original triangles. The production packet
probe decodes all support records after compression and transport, rather than
checking only their byte count and CRC.

Walk joins sample the closest floor boundaries, rather than requiring large
floor centres to be within a step's distance. Swept-footprint checks include
the endpoints' complete physical standing geometry, so NavMesh de-duplication
does not manufacture a seam. Static footprints are first cut away from authored
non-walkable areas; full solid collision and actual gaps still block movement.

Regression checks cover unsafe collider options, triggers, walkable layers,
model/location independence, union coverage, overlapping polygons, interior
holes, elevation differences, convex merging and clipping to missing areas.
