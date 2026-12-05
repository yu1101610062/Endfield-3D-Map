# Runtime navigation tile selection

The installed navigation manifest can contain a default tile plus several
replacement tiles at the same coordinate. These are terrain states, not extra
floors to merge. The previous seamless-map loader only used default tiles,
which can contain water where the game currently has raised ground.

The asset worker publishes the scene-owned conditional tile IDs and their
resource-world key. The game reader calls the read-only public
`GameWorld.navMeshChunkManager.GetSurfaceProtocolID(UInt64)` for these IDs.
This getter calculates the selection from scene-state masks, stronghold levels
and POI levels; the tile does not have to be streamed in near the player.
The current manager world must match the requested resource world.

`NavMeshProtocolID.ToString()` supplies the exact manifest prefix. Preserve the
entire string, including extended scene-state buckets. Empty means default;
missing means unknown. Neither a configured default nor a resource's presence
establishes its runtime selection. No actions, loading methods, state setters,
or server interfaces are invoked.

Sampling is bounded to 16 records and a 3 ms soft budget per batch. The desktop
waits for two matching complete sweeps, then requests replacement geometry in
the asset process. Each selected tile replaces the corresponding default tile.
An unavailable selected resource leaves navigation pending instead of silently
substituting another state. Scene/generation changes discard old observations.
Protocol changes invalidate the old navigation scene and derived planner; the
visible map remains until the replacement is ready. Unchanged protocol keys do
not reload geometry as observation timestamps advance.

The existing collision cache is retained. Geometry selection is independent of
device activation and collision checks, which remain part of route validation.
The diagnostic JSON exports the observed protocol selection and errors. The
offline navigation probe accepts the same `navigation_selection` mapping; an
explicit offline override is a controlled scenario, not a live observation.

Regression coverage checks replacement, return to default, unknown/missing
variants, extended protocol preservation and desktop IPC. Field/runtime
compatibility still requires a sample from the loaded game DLL after an update.
