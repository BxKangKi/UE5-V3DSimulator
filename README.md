# V3DSimulator

An Unreal Engine 5.8 3D world simulation, authoring, and runtime platform built around the portable **Virtual3D (`.v3d` / `.v3dx`)** binary specification, embedded **Lua 5.5** scripting, on-device AI/navigation, dynamic weather/water shaders, and modular streaming worlds.

- **Project Version**: `1.0.0`
- **Format & Schema Version**: Revision `1` (`.v3d`, `.v3dx`, `LUAC`, AI models, and project schemas)
- **Engine**: Unreal Engine `5.8`

## Architecture Overview

`V3DSimulator` is organized into two project modules and two in-repo runtime plugins (alongside `glTFRuntime`):

| Component | Type | Role |
|---|---|---|
| `Source/V3DSimulator` | Runtime Module | Core simulation framework: world streaming & building, character/vehicle/weapon controllers, custom gravity fields, dynamic environment/weather/water management, adaptive Ray Tracing budget control, audio/footstep systems, Lua command integration, and native multi-touch/HUD/settings/editor UI. |
| `Source/V3DSimulatorEditor` | UncookedOnly Module | Custom AnimGraph node (`UAnimGraphNode_EntityNativeGraph`) and Unreal Editor integration (`NativeWidgetDesignerLibrary`, gated with `#if WITH_EDITOR`). |
| `Plugins/V3DRuntime` | Runtime Plugin (`1.0.0`) | Pure C11 `.v3d`/`.v3dx`/`.luac` format implementation, embedded Lua 5.5 VM & Unreal host bridge, on-device AI inference (`UV3DAISubsystem`), NavMesh navigation (`UV3DAINavigationSubsystem`), user-defined tag registry (`UV3DTagSubsystem`), glTF/GLB baking, native archive-backed texture mipmap streaming (`UWorldBakedTextureMipProvider`), 4-layer terrain, hemi-octahedral impostors, and streaming budget controls. |
| `Plugins/ShaderLibrary` | Runtime Plugin (`1.0.0`) | Shared HLSL library (`/Plugin/ShaderLibrary`): Lumen-responsive selective lit Toon shading, Beer-Lambert water/underwater optics, dynamic water surface interaction wakes & rain ripples, interactive foliage, skybox, wireframe/Niagara helpers, and `R16F` roof-occluded runtime weather (`UWeatherRuntimeSubsystem`). |

## Core Features

- **World Authoring, Baking, Lighting & Streaming (`World/`, `Model/`, `Simulator/`, `System/`)**
  - Loads and streams `.v3d` / `.v3dx` world and module archives with authored multi-LOD (`;LOD0`–`;LOD3` + hemi-octahedral impostor), single-HISM-per-mesh instancing backed by 1024-grid chunk transform batching and pre-baked `.v3dx` quadtree spatial grids (`v3dx.spatial.quadtree`), native archive-backed UE5 texture mipmap streaming (`UWorldBakedTextureMipProvider`), texture-array, and terrain finalization (`FV3DStreamingBudget`).
  - Manages local dynamic point lights (`UDynamicLightSubsystem`) via view-frustum and hysteresis distance culling, quality-scaled active/shadow budgets, and physically calibrated ambient-adapted light decal fallbacks (`M_DynamicLightDecal`), alongside continuous Chaos async physics transform interpolation (`FV3DTransformSpring`).
  - Dynamically regulates Hardware Ray Tracing geometry budgets (`AWorldEnvManager::UpdateAdaptiveRayTracingBudget`) by adapting culling radius, solid angle, per-frame BLAS build limits, Lumen HWRT iteration counts, and far-field tracing under runtime VRAM and scene pressure while keeping Ray Tracing active.
  - Supports project creation, glTF/GLB import & validation, parallel single-read project discovery, inline scalar and 3-component vector (`X`/`Y`/`Z`) authoring alongside drill-down struct/array editors, type-aware JSON reset (`Reset (Keep Core)`) and incompatible-field cleanup (`Clean Invalid`), searchable mesh (`MeshData`), material (`Materials`), and physical material (`PhysicalMaterials`) authoring with model/mesh/material tags (`Tags`, `MeshData[name].Tags`, `Materials[name].Tags`), and live-previewed morph target blend shape & event preset authoring (`BlendShapes`, `BlendShapeEvents`) in `ProjectEditorWidget`, per-character playable flags (`IsPlayer`), image asset management (`AssetType: "Image"`) with live decoded `SImage` preview, world-level player-switching, default-character, and world-icon settings (`bAllowPlayerSwitching`, `DefaultPlayerCharacter`, `WorldIcon`) with live Name/UUID search pickers, build-time PNG/JPEG/BMP/TGA normalization & archive/sidecar icon embedding (`WorldIconData`), multi-mesh skinned humanoid character loading, terrain/impostor baking, and interactive world/model placement directly inside the simulator.
- **Embedded Lua 5.5 Scripting & Simulation Commands (`V3DRuntime/Script`, `SimulatorCommandSubsystem`)**
  - Executes sandboxed Lua 5.5 scripts packaged as `LUAC` v1 members (`scripts/*.luac`) across both the loaded world and mounted `.v3dx` modules with per-call instruction budgets, post-world-ready `start()` lifecycle guarantees, `V3DRuntime`-native module/data/environment registries, live `project.json` read/write/apply (`project.get`/`set`/`getAll`/`getJson`/`apply`), universal `data.*` reflection, `modules.*` cross-module asset access, `tag.getSurfaces(tag, ...)` generic tagged-surface queries, material & tag-aware raycasting (`material`, `tags`, `physMat`, `physMatTags`), `nav.moveTo`/`nav.findPath` NavMesh APIs, and worker-partitioned parallel batch APIs (`parallel.distanceBatch`, `parallel.raycastBatch`, `parallel.forChunks`).
  - Supports declarative `.v3dx` module dependency management in `project.json` (`RequiredModules` UUID lists on worlds and modules with transitive dependency resolution, plus `AllowedModules` allowlists when `bAllowProjectAssets` is enabled).
  - Exposes world time, weather, model transforms/physics/materials/animations/blend shapes (`model.blendShape.*`), player state (mass, strength, health, status, blend shapes/events, playable character listing/switching via `player.*`), universal `UObject` reflection access to all exposed Data classes (`data.list`, `data.fields`, `data.get`, `data.set`, `data.getAll`, `data.open`), unified Niagara VFX (`UV3DEffectSubsystem` built on a single master `M_V3D_VFX` material and `NS_V3D_VFX` system in `AssetRegistry.EffectDefaults`, customizable and controllable via `effect.spawn` / `effect.update` / `effect.stop` / `effect.isActive` / `effect.stopAll` (both one-shot bursts and continuous loops) with pooled dynamic material instances for shape, color, emissive, opacity, softness, depth fade, UV scale/scroll, texture, arbitrary scalar/vector params, and simulation overrides), sound, HUD, chat, built-in `/help [command]` usage reference, and custom `/function` commands through `FV3DRuntimeServices` and `UV3DScriptSubsystem`.
- **Dynamic Environment, Weather & Water (`World/`, `Weather/`, `ShaderLibrary`)**
  - Full 24-hour day/night cycle (`86400s` default day length), smoothly crossfaded time-of-day & biome ambient audio with time-sliced async Fibonacci-hemisphere multi-raycast indoor enclosure classification (`Outdoor` / `Sheltered` / `Courtyard` / `Indoor` with ceiling/wall split, continuous enclosure-ratio exterior attenuation, open-portal directional spatialization, LPF muffling, Sabine room reverb, and hysteresis), full exterior ambient muting underwater with universal low-pass muffling on submerged world SFX, gapless dual-channel crossfaded underwater ambient playback, low-mid water entry/exit audio (`WaterEnter`/`WaterExit`), synthesized seamless stereo rain audio (exclusively replacing exterior ambient tracks during rainfall) and cold winter wind audio during snowfall, biome atmosphere/post-process blending, and `UWeatherRuntimeSubsystem` precipitation (`Rain`, `Snow`, `Blizzard`, `Sleet`) with top-down `R16F` roof/bridge occlusion and noise-dissolved wet/snow surface decals.
  - Multi-body water volumes (`AWaterActor`), underwater light-shaft occlusion (`UUnderwaterShaftOcclusionComponent`), Beer-Lambert optical attenuation, ceiling-masked rain ripples, and rotation-independent world-locked Huygens circular ripple packet superposition across characters, vehicles, and dynamic models (up to 32 simultaneous expanding wave packets via `32x2 RGBA32F` data texture in `WaterSurface.ush`).
- **Character, Animation, Gravity, Vehicle & Weapon Systems (`Character/`, `Gravity/`, `Vehicle/`, `Weapon/`)**
  - Layered C++ animation architecture: generic `UEntityAnimInstance` (multi-layer crossfade/weight blending and runtime custom animation notifies for footsteps, sounds, and events exposed to Lua via `model.anim.play`/`blend`/`setWeight`/`setRate`/`stop`/`addNotify`/`clearNotifies`/`getNotifyCount`, plus `V3D Native Animation Graph` AnimBP node for downstream Control Rig / IK composition in `ABP_Humanoid`) inherited by `UCharacterAnimInstance` (AssetRegistry default slots, `.v3d` reserved-key overrides, automatic foot-lift phase alignment across Forward/Backward locomotion, gaze-locked lateral/diagonal movement & aiming jumps driven by Forward/Backward clips with travel-aligned lower-body rotation and aim-locked upper body, procedural standing/crouched Turn-In-Place with hip lag, upper-body lead, and subtle foot-shuffle cadence, velocity-scaled surface-locked freestyle swimming (`SwimIdle ↔ SwimSurface` / `swim.surface` with fixed-reference speed-proportional stroke rate, speed- and yaw-rate-driven freestyle-to-underwater stroke blending, and idle-anchored head-above-water waterline ceiling), independent moderate-cadence submerged swimming (`SubmergedSwimCycleTime`), 4-way aim-mode swimming (forward/backward/strafe) for both surface and submerged states, upper-body-masked bare-handed punch (`punch` slot), analytical two-bone dual-hand weapon IK (`RightHand` + `LeftHandIK` foregrip lock) with bone-axis-invariant multi-phalanx finger grip & trigger-discipline IK, smooth low-ready muzzle-lowered to hip-fire/aim posture interpolation, character-forward non-aim firing, and automatic weapon stowing with unarmed animation behavior during swimming, ragdoll, recovery, or vehicle occupancy, procedural submerged vertical swim pitch rotation, procedural waist and weapon-aim upper-body orientation, continuous speed-blended `Idle ↔ Walk ↔ Run`, `Crouch`, and `FlyIdle ↔ FlyForward`, procedural upper-body arc lean, grounded & ground-getup Foot IK gating via `bEnableFootIK`/`FootIKAlpha`, ragdoll recovery blending, and translational-lockstep speed-attenuated silky dynamic hair and `dynRoot` secondary-bone animation physics with stretch-proof ragdoll-aligned position-pinned first-child root pivots).
  - Euphoria-style active ragdoll (`UCharacterFunctionLibrary::UpdateEuphoriaActiveRagdoll`) blending the dedicated `RagdollFall` (`ragdoll.fall`) flailing animation with compliant world-space reflexes (head stabilization/ground avoidance, ground-proximity fall bracing, impact-shock protective curl/face guard, and torso roll damping) and soft mass-scaled Chaos SLERP drives, plus zero-snap C2-continuous entry and ragdoll-to-getup recovery blending, and `TG_PostPhysics` / `TG_PostUpdateWork` tick-synchronized jitter-free SpringArm third-person camera tracking with smooth entry/exit lag ramping.
  - Custom character movement supporting arbitrary directional/radial gravity fields (`GravityFieldTypes`), mass- and strength-scaled physics object pushing (`PlayerMassKg`, `PlayerStrength`, per-player `Strength`), stable ground recognition at intersecting non-walkable steep planes (V-wedges), surface-aware footstep/audio events (including `PM_Terrain` multi-layer vertex-weight linear volume-lerp footsteps across blended terrain textures), persistent vehicle occupancy across save/load, autonomous & player-driven vehicles with 3D spatial RPM/speed-modulated engine audio, and modular weapon actors with JSON-configurable fire audio (`FireSound`), thin fast white tracers (`TracerColor`, `TracerThickness`, `TracerDuration`), and muzzle/impact Niagara VFX (`MuzzleEffect`, `ImpactEffect`).
- **On-Device AI, Lane-Keeping Road Baking & Rail Tracking (`V3DAISubsystem`, `V3DAINavigationSubsystem`, `V3DTagSubsystem`, `URailTrackSubsystem`)**
  - Runs quantized neural models (`FP32`/`FP16`/`INT8`/`INT4`) packaged in `.v3dx` archives directly on CPU, provides pure NavMesh pathfinding and movement (`nav.moveTo` / `nav.findPath`), and leaves game-specific road/lane/intersection rules, vehicle traffic, and character facial expressions to project Lua scripts.
- **Settings, Audio & Native UI (`Setting/`, `UI/`)**
  - Persistent graphics, dedicated Audio tab with master & per-category volume controls (`Master`, `Environment`, `SFX`, `Water`, `Vehicle`, `Script`), scalability, and control settings with native UMG menus, full concurrent multi-touch HUD controls (`UTouchControlsWidget`), pre-startup GPU shader/PSO precompilation across `/Game`, `/ShaderLibrary`, and `/V3DRuntime` materials (`AMainGameMode`), and automated test suites (`Private/Tests/`).

## Directory Structure

```text
README.md
V3DSimulator/
├── V3DSimulator.uproject
├── Plugins/
│   ├── V3DRuntime/                # Pure C11 format, Lua 5.5 VM, AI/Nav, mipmap streaming, terrain/impostor & streaming (see Plugins/V3DRuntime/README.md)
│   └── ShaderLibrary/             # HLSL shader library & roof-occluded weather system (see Plugins/ShaderLibrary/README.md)
└── Source/
    ├── V3DSimulator.Target.cs
    ├── V3DSimulatorEditor.Target.cs
    ├── V3DSimulator/
    │   ├── V3DSimulator.Build.cs
    │   ├── V3DSimulator.cpp       # Module startup & V3DRuntime service hooks
    │   ├── Public/
    │   │   ├── V3DSimulator.h     # Shared module log categories & exports
    │   │   ├── Character/         # Player/NPC characters & movement
    │   │   ├── GameMode/          # Game modes & pre-startup shader compilation flow
    │   │   ├── Gravity/           # Custom gravity volumes & components
    │   │   ├── Interface/         # Shared gameplay & interaction interfaces
    │   │   ├── Model/             # Runtime model actors, HISM batching & attachments
    │   │   ├── Setting/           # Graphics, audio & input settings
    │   │   ├── Simulator/         # Simulator session, commands & project workflow
    │   │   ├── System/            # GameManagerSubSystem & core subsystems
    │   │   ├── UI/                # HUD, multi-touch controls, menus & settings widgets
    │   │   ├── Vehicle/           # Vehicle controllers
    │   │   ├── Weapon/            # Weapon actors & logic
    │   │   ├── Weather/           # World weather bridge
    │   │   └── World/             # WorldEnvManager, water actors & underwater occlusion
    │   └── Private/
    │       ├── ...
    │       └── Tests/             # Streaming, archive, audio & sound automation tests
    └── V3DSimulatorEditor/
        ├── V3DSimulatorEditor.Build.cs
        ├── Public/
        └── Private/
```

## Prerequisites & Building

1. **Engine**: Unreal Engine `5.8` with a C++20 toolchain (Visual Studio 2022 / MSVC 14.44+ on Windows, Xcode on macOS, or Clang on Linux).
2. **External Plugin**: Ensure `glTFRuntime` is installed in the engine or project `Plugins/` directory.
3. **Generate & Build**:
   - Right-click `V3DSimulator/V3DSimulator.uproject` → **Generate Visual Studio project files** (or run UnrealBuildTool directly).
   - Build the `V3DSimulatorEditor` target (`Development Editor`) to open in the Unreal Editor, or `V3DSimulator` (`Development` / `Shipping`) for standalone builds.

## Sub-Package Documentation

- [`V3DSimulator/Plugins/V3DRuntime/README.md`](V3DSimulator/Plugins/V3DRuntime/README.md) — Portable `.v3d`/`.v3dx`/`.luac` runtime, Lua 5.5 bridge, mipmap streaming, AI/navigation, and streaming pipeline.
- [`V3DSimulator/Plugins/ShaderLibrary/README.md`](V3DSimulator/Plugins/ShaderLibrary/README.md) — HLSL shader catalog, Toon/water/foliage shaders, and runtime weather subsystem.
