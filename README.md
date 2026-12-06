# V3DSimulator

A real-time 3D world and physics simulator built on **Unreal Engine 5.8** (C++20), supporting runtime `.v3d` / glTF asset streaming, multiplayer sessions, physically-based vehicle dynamics, character ragdoll simulation, and both keyboard/mouse and multi-touch controls across **Windows (Win64)** and **macOS (Apple Silicon)**.

## Key Features

### World Streaming & Rendering

* **Runtime `.v3d` World & Model Streaming**: Asynchronous chunked scene streaming (`UWorldSceneStreamingSubsystem`, `UWorldObjectStreamingSubsystem`) with spatial HISM clustering, parallel distance evaluation, and `.v3d` terrain palette fallback (`V3DRuntime`).

* **Dynamic Multi-Light & Environment System**: Supports authored Point, Spot, and Rect lights with dynamic light/decal budgets (`UDynamicLightSubsystem`), sky/weather cycling (`/weather`), astronomical time-of-day simulation (`/time`), ocean buoyancy, and underwater post-processing (`ShaderLibrary`).

* **Graphics & Performance Settings**: Persistent JSON configuration (`settings.json`) with quality profiles, render/shadow distance controls, global **Shadows** toggle, V-Sync, frame rate cap, exposure, and ray tracing options.

### Gameplay Modes, Rules & Ragdoll Physics

* **Creative (`Creator`) & Survival (`RealLife`) Modes**: Configurable per world in `config.json` (`Gameplay.WorldGameMode`) with authoritative health tracking and HUD in Survival mode.

* **Game Rules (`/gamerule`)**:

  * `creativeRagdoll` (`bCreativeRagdollEnabled` in `config.json`, replicated in multiplayer): Controls whether Creative-mode characters can transition into ragdoll. Disabling it prevents ragdoll entry and immediately releases active ragdolls in Creative mode.

* **Stuck-Ragdoll Recovery**:

  * **Creative Mode**: Automatically searches for the nearest unobstructed space, teleports the character there, and stands up immediately.

  * **Survival Mode**: Waits 5 seconds when trapped, then applies continuous damage equal to **10% of Max Health per second** until death. Teleporting before or during the countdown immediately cancels the timer and damage.

* **Underwater Ragdoll Recovery**: Accelerated underwater release timers (`1.0s` minimum active time, `0.375s` confirmation, `1.5s` swim blend).

### Physically-Based Vehicle Simulation

* **Symmetric Wheel-Track Alignment**: Physics center of mass is aligned laterally to the wheel-track centerline (`WheelTrackCenterY`) with centered straight-line drive projection and ESC yaw damping to eliminate drift.

* **Critical-Damped Suspension**: Per-wheel critical damping ($c_{\text{crit}} = 2\sqrt{k m_w}$), low chassis linear damping, and fast airborne lift decay for responsive bump absorption without prolonged floating.

* **6-Speed Automatic Transmission**: Load- and slope-aware automatic shifting (`GearRatios`, `FinalDriveRatio`, torque curve, uphill kickdown) to maintain climbing power on inclines.

* **Rail-Guided Trains**: Dedicated spline/rail kinematics mode for `VehicleType::Train`.

### Placement Aiming, Hotbar & Multi-Touch Interface

* **Aim-Before-Place Workflow**:

  * **Keyboard & Mouse**: Hold **Right-Click** to aim and preview placement, then **Left-Click** to place props or vehicles. Releasing Right-Click immediately clears the placement grid and silhouette.

  * **Touch Mode**: Tap the **AIM** toggle button to turn placement aiming on/off.

  * **High-Poly Optimization**: Models exceeding 20,000 triangles automatically render as a lightweight 12-triangle translucent bounding-box silhouette during placement preview.

  * **Hotbar Feedback**: The 7-slot creator hotbar highlights in amber/gold while aiming and supports direct touch slot selection in Touch Mode.

* **Multi-Touch Overlay (`UTouchControlsWidget`)**:

  * Toggleable via **Settings → Controls → Touch Interface** (`bEnableTouchInterface`), with a real-time **Touch Button Size** (`0.50x`–`2.00x`, `TouchButtonScale`) slider.

  * Includes a bottom-left virtual **analog movement stick**, bottom-right ergonomic thumb cluster (**LMB**, **JUMP**, **AIM** toggle, **CROUCH** toggle), and simultaneous background-drag camera look.

## Simulator Commands

Open the in-game simulation chat (`Enter` / `T`) or console to run authority/cheat-enabled commands:

| Command | Description | 
| ----- | ----- | 
| `/help` | List all available built-in and custom `/sim` commands | 
| `/gamerule creativeRagdoll [true|false]` | Query or toggle ragdoll transitions in Creative mode | 
| `/weather <clear|rain|snow> [timer <sec>]` | Set weather preset and optional duration | 
| `/time <dt|sec|day> <value>` | Offset or set world time of day / day count | 
| `/tp <x> <y> <z> [playerName]` | Preload destination chunks and teleport player | 
| `/sim list | /sim run <name>` | List or execute custom commands from `scripts/commands.json` | 

## Project Structure

```
V3DSimulator/
├── V3DSimulator.uproject
├── Source/
│   ├── V3DSimulator/            # Core runtime module (Character, Vehicle, World, UI, System, Setting)
│   ├── V3DSimulatorEditor/      # Editor-only utilities and widget designer helpers
│   ├── V3DSimulator.Target.cs
│   └── V3DSimulatorEditor.Target.cs
└── Plugins/
    ├── V3DRuntime/              # .v3d archive reader, terrain material/array handling, baked models
    ├── ShaderLibrary/           # Custom HLSL shaders (underwater, post-process, environment)
    └── glTFRuntime/             # Runtime glTF/GLB asset loader

```

## Building

### Requirements

* **Unreal Engine 5.8** (`5.8.4+`)

* **Windows**: Visual Studio 2022/2026 MSVC toolchain & Windows 10/11 SDK

* **macOS**: Xcode with Apple Clang (Apple Silicon `arm64`)

### Build Notes

* **Unity Build** (`bUseUnityBuild = true`) is enabled across all targets and modules for fast parallel compilation.

* For macOS Shipping packages with custom application icons (`Build/Mac/Application.icns`), enable **For Distribution** in Project Settings / Packaging so Unreal applies the distribution bundle metadata and icon automatically.

## License

Copyright © 2026 BxKangKi. Licensed under the **MIT License**.
Third-party plugins (`glTFRuntime`) and Unreal Engine components retain their respective licenses.