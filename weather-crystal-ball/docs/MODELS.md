# Adding a diorama model

A model is the swappable 3D subject inside the snow globe. It submits geometry
through the shared `ModelMaterials` slots and declares whether it wants the
scene's default ground disc, pine trees and snow drifts.

## Layout

- `main/model/` — `Model` interface, `ModelContext`, `ModelFeatures`,
  `ModelDescriptor`, geometry helpers (`model_builder.hpp`), and runtime
  registry (`registerModel`, `modelCount`, `modelDescriptorAt`, `modelAt`,
  `findModel`).
- `main/models/model_house/` — the cottage (`house`).
- `main/models/model_dog/` — the animated dog (`dog`), a skinned glTF
  with trot/run/jump clips played through `rig::Instance`. It is scaled to
  0.45 and wanders the ground disc on a random walk: each destination is
  checked for line-of-sight clearance around the pines and snow drifts, and
  the dog idles, trots, occasionally runs and hops between spots.
- `main/models/model_tree/` — the four-season big tree on a solid base (`tree`).

Each model lives in its own folder. Only the model selected by the Kconfig
choice `SNOWGLOBE_MODEL` (prompt "Diorama model compiled into the firmware",
under main/Kconfig.projbuild) is compiled into the firmware; switch it with
`idf.py menuconfig` or `tools/snowglobe_cli.py config set model <id>` and
rebuild. `main/CMakeLists.txt` compiles just that model's folder (and, for
dog, its exclusive web page and emotion bubble). Within the compiled model,
runtime availability is still controlled by the manifest file in littlefs
(`/littlefs/model/<id>.json`, staged from `data/model/`): `app::setup()` and
storage changes rescan `/model/*.json` and rebuild the model registry, so
adding or removing the compiled model's manifest adds or removes it from the
web portal and serial commands without rebuilding the firmware. Manifests for
models that are not compiled in are ignored, and boot falls back to the
compiled model if its manifest is missing.

## Add a model

1. Copy an existing model folder (e.g. `main/models/model_dog/` or
   `main/models/model_tree/`) to `main/models/model_<name>/`.
2. Update `CMakeLists.txt` to compile the folder under
   `CONFIG_SNOWGLOBE_MODEL_<NAME>`.
3. Implement `Model` in `src/model_<name>.cpp`:
   - `id()` and `title()`
   - `features()` — override if the model replaces the default ground disc,
     cottage pines or snow drifts (e.g. a standalone diorama with a solid base)
   - `build(r, mats, stage, ctx)` — emit geometry using `ModelContext`
   - `ventCount()` / `vent(i)` — optional smoke emitter positions
4. Export a `ModelDescriptor` (`{id, title, &createFn}`) from
   `include/model_<name>.hpp`.
5. Add the option to the `SNOWGLOBE_MODEL` choice in `main/Kconfig.projbuild`,
   add the folder to `main/CMakeLists.txt` under
   `CONFIG_SNOWGLOBE_MODEL_<NAME>`, and register its descriptor in
   `main/app/app.cpp` under `#if defined(CONFIG_SNOWGLOBE_MODEL_<NAME>)`.
6. Run `idf.py reconfigure && idf.py build`.

`modelCount()`, `modelDescriptorAt()`, and the serial `model` command pick up
all registered descriptors automatically.

## Fixed placement

Every model is authored in the same world coordinate space:

- ground plane is `y = 0`;
- front faces `+Z`;
- globe interior dome is centred at `(0, 0.30, 0)` with radius `1.0`;
- the scene never translates, rotates or scales a model.

Do not add a root transform to a model. Keep its geometry in these fixed
world coordinates.

## Solid bases & clipping

For models that replace the default flat ground disc (`usesSceneGround = false`),
always build a **solid, closed** underside volume (with a closed bottom cap and
outward CCW normals) rather than a thin flat plate or open cylinder, so orbiting
the camera never clips through or reveals a hollow bottom.

## Two stages & `ModelContext`

`Model::build()` is called twice per frame:

- `ModelStage::Unlit`: glowing parts (windows, door pane), typically using `m.detail`;
- `ModelStage::Lit`: main lit geometry (walls, roof, trunk, canopy, solid base).

`ModelContext` provides:

- `snowCover` (`0..1`): 1 in winter, fading to 0 in summer;
- `leafCover` (`0..1`): ground leaf litter amount in autumn;
- `time`: elapsed scene time in seconds;
- `seasonWeights[4]` / `seasonWeight(ModelSeason)`: normalized blend weights
  for Spring, Summer, Autumn and Winter so seasonal models morph smoothly.

## Shared material slots (`ModelMaterials`)

`lit`, `detail`, `wall`, `stone`, `brick`, `snow`, `trunk`, `pine`, `base`.
The scene re-tints them for time of day, season and weather, so models follow
the ambient mood automatically.

## Shared geometry helpers (`model_builder.hpp`)

- `MeshBuf::quad`, `tri`, `quadAuto`, `triAuto`, `wallQuad`, `window`
- `MeshBuf::taperedLimb` — watertight tapered trunk/branch/root with closed caps
- `MeshBuf::facetedEllipsoid` — flat-shaded foliage puff / snow cushion / stone
