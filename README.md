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
| `Source/V3DSimulatorEditor` | Editor Module | Unreal Editor integration (`V3DSimulatorEditor`) and native UMG widget authoring utilities (`NativeWidgetDesignerLibrary`). |
| `Plugins/V3DRuntime` | Runtime Plugin (`1.0.0`) | Pure C11 `.v3d`/`.v3dx`/`.luac` format implementation, embedded Lua 5.5 VM & Unreal host bridge, on-device AI inference (`UV3DAISubsystem`), `#road` spatial-hash/A* navigation (`UV3DAINavigationSubsystem`), tag registry (`UV3DTagSubsystem`), glTF/GLB baking, native archive-backed texture mipmap streaming (`UWorldBakedTextureMipProvider`), 4-layer terrain, hemi-octahedral impostors, and streaming budget controls. |
| `Plugins/ShaderLibrary` | Runtime Plugin (`1.0.0`) | Shared HLSL library (`/Plugin/ShaderLibrary`): selective lit Toon shading, Beer-Lambert water/underwater optics, dynamic water surface interaction wakes & rain ripples, interactive foliage, skybox, wireframe/Niagara helpers, and `R16F` roof-occluded runtime weather (`UWeatherRuntimeSubsystem`). |

## Core Features

- **World Authoring, Baking, Lighting & Streaming (`World/`, `Model/`, `Simulator/`, `System/`)**
  - Loads and streams `.v3d` / `.v3dx` world and module archives with authored multi-LOD (`;LOD0`–`;LOD3` + hemi-octahedral impostor), high-density HISM batching (up to 2,048 instances per chunk component), native archive-backed UE5 texture mipmap streaming (`UWorldBakedTextureMipProvider`), texture-array, and terrain finalization (`FV3DStreamingBudget`).
  - Manages local dynamic point lights (`UDynamicLightSubsystem`) via view-frustum and hysteresis distance culling, quality-scaled active/shadow budgets, and physically calibrated ambient-adapted light decal fallbacks (`M_DynamicLightDecal`), alongside continuous Chaos async physics transform interpolation (`FV3DTransformSpring`).
  - Dynamically regulates Hardware Ray Tracing geometry budgets (`AWorldEnvManager::UpdateAdaptiveRayTracingBudget`) by adapting culling radius, solid angle, per-frame BLAS build limits, Lumen HWRT iteration counts, and far-field tracing under runtime VRAM and scene pressure while keeping Ray Tracing active.
  - Supports project creation, glTF/GLB import & validation, terrain/impostor baking, and interactive world/model placement directly inside the simulator.
- **Embedded Lua 5.5 Scripting & Simulation Commands (`V3DRuntime/Script`, `SimulatorCommandSubsystem`)**
  - Executes sandboxed Lua 5.5 scripts packaged as `LUAC` v1 members (`scripts/*.luac`) with per-call instruction budgets, post-world-ready `start()` lifecycle guarantees, and worker-partitioned parallel chunk execution.
  - Exposes world time, weather, model transforms/physics/materials/animations, player state, sound, HUD, chat, and custom `/function` commands through `FV3DRuntimeServices` and `UV3DScriptSubsystem`.
- **Dynamic Environment, Weather & Water (`World/`, `Weather/`, `ShaderLibrary`)**
  - Full 24-hour day/night cycle (`86400s` default day length), biome atmosphere/post-process blending, and `UWeatherRuntimeSubsystem` precipitation (`Rain`, `Snow`, `Blizzard`, `Sleet`) with top-down `R16F` roof/bridge occlusion.
  - Multi-body water volumes (`AWaterActor`), underwater light-shaft occlusion (`UUnderwaterShaftOcclusionComponent`), Beer-Lambert optical attenuation, ceiling-masked rain ripples, and collider-gated real-time water surface interaction normal perturbation (absolute world-space stamped expanding wave packets with natural Doppler superposition in `WaterSurface.ush`).
- **Character, Gravity, Vehicle & Weapon Systems (`Character/`, `Gravity/`, `Vehicle/`, `Weapon/`)**
  - Custom character movement supporting arbitrary directional/radial gravity fields (`GravityFieldTypes`), surface-aware footstep/audio events, vehicles, and modular weapon actors.
- **On-Device AI & Road Navigation (`V3DAISubsystem`, `V3DAINavigationSubsystem`, `V3DTagSubsystem`)**
  - Runs quantized neural models (`FP32`/`FP16`/`INT8`/`INT4`) packaged in `.v3dx` archives directly on CPU and resolves pathfinding across `#road`-tagged geometry via spatial-hash graph construction and binary-heap A*.
- **Settings, Audio & Native UI (`Setting/`, `UI/`)**
  - Persistent graphics, audio, scalability, and control settings with native UMG menus, full concurrent multi-touch HUD controls (`UTouchControlsWidget`), pre-startup GPU shader/PSO precompilation across `/Game`, `/ShaderLibrary`, and `/V3DRuntime` materials (`AMainGameMode`), and automated test suites (`Private/Tests/`).

## Directory Structure

```text
README.md
V3DSimulator/
├── V3DSimulator.uproject
├── CHANGELOG.ko.md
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
- [`V3DSimulator/CHANGELOG.ko.md`](V3DSimulator/CHANGELOG.ko.md) — Korean release history.
