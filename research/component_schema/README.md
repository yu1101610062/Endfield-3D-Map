# Component schema evidence and regeneration

This directory retains registration and serialization evidence for the installed
resource version recorded in `provenance.json`. The production table is
`native/assets/interactive_capabilities_schema.inc`; its generator reads actual
MemoryPack wrapper fields and inheritance, rather than a list of template names.

Inputs retained here:

- `component-union-registry.json`: 341 native union registrations, exact data to
  runtime component mappings from `ComponentDataDefinitionAttribute`, and the
  native enum to component property key dictionary. Conflicting identities are
  explicitly marked and are not usable navigation declarations.
- `payload-wire-evidence.json`: native formatter disassembly for the non-object
  payloads AudioId, LayerMask, AnimationCurve, and the generic Param<bool> wrapper.
- `action-union-registry.json` and `condition-union-registry.json`: all 1,387
  action and 51 condition runtime union registrations. A nested union cannot be
  decoded as its abstract base's empty object record.
- `getter-union-registry.json` and `header-union-registry.json`: the separate
  PureGetter (1,109) and ActionHeader (248) dictionaries used by
  ActionSerializedMap. Their tags are local to each dictionary; they cannot be
  looked up in the ActionBase dictionary merely because of class inheritance.
- `mvsc-behavior-union-registry.json`: authored model state behavior union
  registration, including navigation obstacle add/remove operations.
- The entity property and lift/rope disassemblies preserve the native separation
  between entity properties and component blackboards. Template config and save
  defaults are loaded first; level-instance properties overwrite the same entity
  keys. Map/global variable authoring values are retained without claiming they
  are the current runtime values.
- `provenance.json`: resource version, metadata and assembly hashes, types-array
  virtual address, and the generated production table hash.

The proprietary game binaries and Unity header are not copied into this repository.
Supply the matching locally installed artifacts. Python requires `pefile`:

```powershell
python native/assets/interactive_capabilities_schema.py `
  --metadata <global-metadata.dat> `
  --metadata-header <GlobalMetadataFileInternals.h> `
  --assembly <GameAssembly.dll> `
  --types-array 0x18e40c3f0 `
  --resource-version 29286495 `
  --registry research/component_schema/component-union-registry.json `
  --output <output.inc> `
  --json-output <diagnostic.json>
```

This command was rerun against the recorded artifacts and reproduced the checked-in
table byte for byte. The source generator does not import temporary files from
`build/`. A new game version requires new registration evidence and type-table
location; changing only the resource version argument does not establish that the
old registry is compatible.

The native reader checks the resource version, exact object member counts and
complete template consumption. Unknown native references cannot be skipped by
guessing their byte size. `UnityEngine.Transform` remains an unsupported wire type;
the containing template is reported as unresolved with its byte offset.

The known nested `AbilitySystemData.plungingAttackData` edge has an explicit
16-byte unmanaged layout proven at the parent formatter call site. Its standalone
wrapper is a different, four-member object format. The generator preserves that
distinction instead of assuming that every value type or every wrapper uses the
same encoding.

After these nested formats were included, the real `int_fognest_bossfightonly`,
`int_accelerate_buff`, and `int_jumpmachine` root templates were consumed exactly
to their ends (1,032, 1,546, and 4,059 bytes respectively). This verifies binary
structure consumption; it does not claim arbitrary action opcodes have known
navigation semantics.

Successful template parsing records every component, including components for which
navigation semantics are unknown. Variant and instance properties only override
the actual registered component scope. The exact native component identities select
verified behavior capabilities; UI marker names and kinds do not select paths.


## Additional wire and shared launch evidence

`ParamKeyValue.key` may be the serialized null/empty StringPool token
`0xffffffff`/`0xfffffffe`. Preserve that token as `key_index`; no semantic
property name is synthesized. One complete real template has a null-key
`tempProperties` entry at byte 3735, with its remaining fields ending exactly
at byte 3764. Vector-list authoring also contains 774 and 543 atoms (258 and
181 points); the property parser uses a finite 65536-atom budget and validates
13 available bytes per atom before allocation. These are wire rules, independent
of template and map identity.

The `jump-machine-*.txt` evidence records the installed-version native shared
launch chain: `JumpMachineComponent._Interact` -> `_TryBounceInnerPlayer` ->
`_DoBouncePlayer` -> `JumpMachineComponentBase.BouncePlayer` -> `CalcSpeed`.
`get_targetPosition` reads `Entity.properties` with literal `target_position`
(metadata string literal 49126). `get_freeJump` reads the component property
store. Only explicit `free_jump == false` admits a fixed world destination;
the common base computes the displacement from current player world position.
The capability is attached to the actual registered component, not its template
name, while unknown/free directional mode retains a diagnostic.


## Script-owned interactive entities

`LevelScriptData` is decoded as its complete 28-field wrapper, including the
`interactives` dictionary and the trailing `triggerVolumes` union. The separate
script trigger (3 tags) and module (21 tags) registration dictionaries are kept
here. Derived trigger fields follow inherited fields: Leader's `usePointCheck`
is last, so sorting all fields together would corrupt the stream.

The compiler matches an installed script resource to its recorded script ID,
then matches each slot ID, template, owner and world position against the
interactive registry. Script slots use `script_key(scriptId, slotId)` and are
never mistaken for globally allocated engine entity IDs. Their ordinary and
component properties enter the same capability compiler as level entities.
Operation maps and trigger regions are retained once per script; their mere
presence does not grant an unconditional movement command. Full EOF validation
is required before any slots from a script are accepted. Unknown fields are not skipped as empty payloads. The `--script-wire-audit`
command reads every installed script independently, checks complete EOF and
groups failures without loading scene geometry.


## Context-specific unmanaged and manual formatter payloads

`unmanaged-field-layouts.json` records exact parent wrapper/field pairs. A value
type is not globally presumed to use its memory layout: a scalar `Param<T>`
can use `ReadUnmanaged<T>`, while the same T in `List<T>` invokes its normal
object formatter. The retained parent callsites prove AudioBlackScreenBehaviour,
CameraControlStateInitialParam, LevelScriptPtr, WaterVolumePtr, AirWallPtr,
SpawnerPtr, LsmPtr, FunctionAreaPtr, EnvironmentVolumePtr, SplinePtr, NpcBehaviorTag,
PosRot, PlungingAttackData and the LevelEnemy nullable float payload. Nullable
bits are retained without inventing semantic activation. Field padding is
consumed, not interpreted as a Boolean. Pointer-list wrappers remain unchanged.

`SendLuaEvent1/2` have an outer generated wrapper and a distinct inner manual
formatter. The inner record stores inline length-prefixed UTF-8 (encoding
codepage 65001), including serialized parameter text; it does not use pooled
strings for those fields. Both layouts and all native callsites are retained in
`send-lua-manual-formatters.txt`; the compiler preserves that text and does not
execute or convert it into a navigation action. `GameCondition` uses the complete
360-entry native union dictionary. None of these wire rules grants a movement
capability by itself.


`SerializeFieldDictionary.DeserializeV2` consumes one object prefix: 255 means
null; every other prefix (including zero) is followed by an int32 count and
formatted keys/values. `serializedict-npc-native.txt` and
`serializedict-template-native.txt` verify both NPC and interactive-template
parent callsites. It is not a Boolean presence flag. Fixtures cover null,
zero-prefix empty and ordinary one-prefix empty dictionaries.

`InteractiveLifterButtonComponent` supplies lift-access metadata from its own
`target` and `target_state` properties. Native `_InitLifter` defaults a missing
integer floor to zero; an invalid or ambiguous explicitly supplied value is not
missing. This default is specific to the actual component contract and never
applies to an arbitrary switch. A button's height is no longer used to invent
a stop index, and lift access cannot become an arbitrary gate-opening effect.

The concrete `Dictionary<ulong,int>` formatter stores each key/value pair in a
16-byte unmanaged record (key at 0, value at 8, padding at 12). Native
`Deserialize` at 0x18acd0864 calls the 16-byte reader at 0x1888938bc; only that
verified generic instantiation receives the stride. Other dictionaries retain
their own element format. The fixture uses nonzero padding and multiple pairs
to detect accidental 12-byte stepping.
