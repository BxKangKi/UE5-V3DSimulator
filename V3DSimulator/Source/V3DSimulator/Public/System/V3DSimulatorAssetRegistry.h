// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Model/MaterialDefaultAsset.h"
#include "V3DSimulatorAssetRegistry.generated.h"

class AActor;
class AStaticActor;
class ADynamicActor;
class AVehiclePawn;
class AWeaponActor;
class AWeaponProjectileActor;
class AWorldEnvManager;
class AWaterActor;
class UCreatorHUDWidget;
class UPauseMenuWidget;
class USettingsMenuWidget;
class UBuildStatusWidget;
class UMainWorldWidget;
class UWorldSelectionWidget;
class UProjectSelectionWidget;
class UFont;
class UMaterialInterface;
class UMaterialParameterCollection;
class UTexture2D;
class UStaticMesh;
class USkeletalMesh;
class UPhysicsAsset;
class UPhysicalMaterial;
class USkeleton;
class USoundBase;
class UInputMappingContext;
class UInputAction;
class UAnimInstance;
class UAnimSequence;
class UNiagaraSystem;
class UUserWidget;
class UWorld;


USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DSimulatorFootstepBinding
{
    GENERATED_BODY()

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio")
    TSoftObjectPtr<UPhysicalMaterial> PhysicalMaterial;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio")
    TArray<TSoftObjectPtr<USoundBase>> Sounds;


    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio") bool bLoop = false;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio")
    TSoftObjectPtr<UNiagaraSystem> Effect;
};

/** One random candidate per playback. Loop never changes the shared source asset. */
USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DDefaultSoundSettings
{
    GENERATED_BODY()
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio") TArray<TSoftObjectPtr<USoundBase>> Sounds;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio") bool bLoop = false;
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DSimulatorAudioDefaults
{
    GENERATED_BODY()
    FV3DSimulatorAudioDefaults() { Water.bLoop = Underwater.bLoop = EnvironmentMusic.bLoop = true; }
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio") FV3DDefaultSoundSettings Footstep;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio") FV3DDefaultSoundSettings Water;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio") FV3DDefaultSoundSettings Underwater;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio") FV3DDefaultSoundSettings EnvironmentMusic;
    /** Fallback for cooked physical-material assets. Project mappings live in configs/sounds.json. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio") TArray<FV3DSimulatorFootstepBinding> Footsteps;
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DSimulatorEffectDefaults
{
    GENERATED_BODY()

    /** Unified master VFX material (/V3DRuntime/VFX/M_V3D_VFX) customized at runtime from Lua/JSON via pooled MID. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="VFX", meta=(DisplayName="Master VFX Material (M_V3D_VFX)"))
    TSoftObjectPtr<UMaterialInterface> VFXMaterial;

    /** Unified master Niagara system (/V3DRuntime/VFX/NS_V3D_VFX) driven by User.VFXMaterial and runtime User.* parameters. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="VFX", meta=(DisplayName="Master VFX System (NS_V3D_VFX)"))
    TSoftObjectPtr<UNiagaraSystem> VFXSystem;
};

/**
 * Default humanoid animation sequences registered in the central Asset Registry.
 * Each slot maps to a reserved V3D animation key (e.g. walk.forward, run.backward, jump, fall);
 * when a runtime .v3d character supplies a clip matching a reserved key, that clip overrides the slot.
 */
USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DSimulatorCharacterAnimations
{
    GENERATED_BODY()

    // Idle & Turn (TurnLeft / TurnRight drive standing turn-in-place, crouched turning, and walk/run curve blends)
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Idle", meta=(DisplayName="Idle (idle)"))
    TSoftObjectPtr<UAnimSequence> Idle;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Turn", meta=(DisplayName="Turn Left (turn.left)"))
    TSoftObjectPtr<UAnimSequence> TurnLeft;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Turn", meta=(DisplayName="Turn Right (turn.right)"))
    TSoftObjectPtr<UAnimSequence> TurnRight;

    // Walk (Forward / Backward clips; lateral & diagonal gaze-locked travel rotates lower body while locking upper body to aim)
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Walk", meta=(DisplayName="Walk Forward (walk.forward)"))
    TSoftObjectPtr<UAnimSequence> WalkForward;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Walk", meta=(DisplayName="Walk Backward (walk.backward)"))
    TSoftObjectPtr<UAnimSequence> WalkBackward;

    // Run (Forward / Backward clips; lateral & diagonal gaze-locked travel rotates lower body while locking upper body to aim)
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Run", meta=(DisplayName="Run Forward (run.forward)"))
    TSoftObjectPtr<UAnimSequence> RunForward;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Run", meta=(DisplayName="Run Backward (run.backward)"))
    TSoftObjectPtr<UAnimSequence> RunBackward;

    // Crouch (Idle & Forward/Backward locomotion; Turn-In-Place is procedural)
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Crouch", meta=(DisplayName="Crouch Idle (crouch.idle)"))
    TSoftObjectPtr<UAnimSequence> CrouchIdle;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Crouch", meta=(DisplayName="Crouch Walk Forward (crouch.walk.forward)"))
    TSoftObjectPtr<UAnimSequence> CrouchWalkForward;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Crouch", meta=(DisplayName="Crouch Walk Backward (crouch.walk.backward)"))
    TSoftObjectPtr<UAnimSequence> CrouchWalkBackward;

    // Airborne
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Airborne", meta=(DisplayName="Jump (jump)"))
    TSoftObjectPtr<UAnimSequence> Jump;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Airborne", meta=(DisplayName="Fall (fall)"))
    TSoftObjectPtr<UAnimSequence> Fall;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Airborne", meta=(DisplayName="Land (land)"))
    TSoftObjectPtr<UAnimSequence> Land;

    // Flying
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Flying", meta=(DisplayName="Fly Idle (fly.idle)"))
    TSoftObjectPtr<UAnimSequence> FlyIdle;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Flying", meta=(DisplayName="Fly Forward (fly.forward)"))
    TSoftObjectPtr<UAnimSequence> FlyForward;

    // Swimming & Diving
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Swimming", meta=(DisplayName="Swim Idle (swim.idle)"))
    TSoftObjectPtr<UAnimSequence> SwimIdle;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Swimming", meta=(DisplayName="Swim Forward (swim.forward)"))
    TSoftObjectPtr<UAnimSequence> SwimForward;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Swimming", meta=(DisplayName="Swim Fast (swim.fast)"))
    TSoftObjectPtr<UAnimSequence> SwimFast;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Swimming", meta=(DisplayName="Swim Surface Freestyle (swim.surface)"))
    TSoftObjectPtr<UAnimSequence> SwimSurface;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Swimming", meta=(DisplayName="Dive (dive)"))
    TSoftObjectPtr<UAnimSequence> Dive;

    // Ragdoll & Recovery
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Ragdoll", meta=(DisplayName="Ragdoll Fall (ragdoll.fall)"))
    TSoftObjectPtr<UAnimSequence> RagdollFall;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Ragdoll", meta=(DisplayName="Get Up Back (getup.back)"))
    TSoftObjectPtr<UAnimSequence> GetUpBack;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Ragdoll", meta=(DisplayName="Get Up Front (getup.front)"))
    TSoftObjectPtr<UAnimSequence> GetUpFront;

    // Combat & Action (Upper-body masked overlays)
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations|Combat", meta=(DisplayName="Punch (punch)"))
    TSoftObjectPtr<UAnimSequence> Punch;

};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DWorldLaunchProfile
{
    GENERATED_BODY()

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="World Launch")
    FString WorldFolderName;

    /** Destination map for local play. Its World Settings owns the local GameMode class. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="World Launch")
    TSoftObjectPtr<UWorld> SinglePlayerWorld;

    /** Destination map for hosting. Assign explicitly; it is not inferred from SinglePlayerWorld. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="World Launch")
    TSoftObjectPtr<UWorld> HostWorld;

};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DSimulatorInputMappingContextConfig
{
    GENERATED_BODY()

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputMappingContext> MappingContext;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    int32 Priority = 50;
};

/**
 * Project-wide editor asset registry.
 *
 * The custom GameInstance creates one private transient instance from AssetRegistryClass. Every
 * heavyweight asset/class/world inside the registry is a soft reference, so creating the registry does not make those
 * packages resident. Runtime systems resolve only what they need and keep a reflected strong
 * reference for exactly as long as the resolved asset is in use.
 */
UCLASS(BlueprintType, Blueprintable)
class V3DSIMULATOR_API UV3DSimulatorAssetRegistry : public UDataAsset
{
    GENERATED_BODY()

public:
    UV3DSimulatorAssetRegistry(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

    /** Supplies current built-in menu classes when a class reference is empty. */
    void EnsureMenuDefaults();

    /** Synchronously resolves TerrainMaterial on the game thread. */
    UMaterialInterface* ResolveTerrainMaterial() const;

    /** Synchronously resolves FoliageMaterial on the game thread. */
    UMaterialInterface* ResolveFoliageMaterial() const;

    /** Synchronously resolves DecalMaterial (.decal / .decal.static parent) on the game thread. */
    UMaterialInterface* ResolveDecalMaterial() const;

    /** Synchronously resolves ImpostorMaterial on the game thread. */
    UMaterialInterface* ResolveImpostorMaterial() const;

    /** Synchronously resolves ImpostorPlaneMesh (1m x 1m unit plane) on the game thread. */
    UStaticMesh* ResolveImpostorPlaneMesh() const;

    /** Loaded once by the world surface subsystem; the registry retains only the soft path. */
    UPhysicalMaterial* ResolveDefaultPhysicalMaterial() const;

    /** Synchronously resolves DistanceFogPostProcessMaterial on the game thread. */
    UMaterialInterface* ResolveDistanceFogPostProcessMaterial() const;

    /** Synchronously resolves WaterDecalMaterial (caustics decal) on the game thread. */
    UMaterialInterface* ResolveWaterDecalMaterial() const;

    /** Synchronously resolves StaticDecalLightMaterial on the game thread. */
    UMaterialInterface* ResolveStaticDecalLightMaterial() const;


    /** Synchronously resolves ShaderLibraryMPC on the game thread. */
    UMaterialParameterCollection* ResolveShaderLibraryMPC() const;

    /** Synchronously resolves MainUIFont on the game thread. */
    UFont* ResolveMainUIFont() const;

    /** Synchronously resolves FallbackWhiteTexture on the game thread. */
    UTexture2D* ResolveFallbackWhiteTexture() const;

    /** Synchronously resolves PlacementGuideMaterial (custom wireframe/edge guide) on the game thread. */
    UMaterialInterface* ResolvePlacementGuideMaterial() const;

    /** Synchronously resolves PlacementGridMaterial on the game thread. */
    UMaterialInterface* ResolvePlacementGridMaterial() const;

    /** Synchronously resolves FallbackTranslucentMaterial on the game thread. */
    UMaterialInterface* ResolveFallbackTranslucentMaterial() const;

    /** Synchronously resolves the unified master VFX material (M_V3D_VFX) on the game thread. */
    UMaterialInterface* ResolveVFXMaterial() const;

    /** Synchronously resolves the unified master Niagara VFX system (NS_V3D_VFX) on the game thread. */
    UNiagaraSystem* ResolveVFXSystem() const;

    /** Fallback for runtime meshes without a project mapping or authored physical material. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Physics")
    TSoftObjectPtr<UPhysicalMaterial> DefaultPhysicalMaterial;

    /** Built-in program physical materials exposed by default in the Editor's PhysicalMaterials list. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Physics")
    TMap<FString, TSoftObjectPtr<UPhysicalMaterial>> BuiltinPhysicalMaterials;

    // Native actor classes can be replaced by Blueprint subclasses without forcing them to load at startup.
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Actors")
    TSoftClassPtr<AStaticActor> StaticActorClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Actors")
    TSoftClassPtr<ADynamicActor> DynamicActorClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Actors")
    TSoftClassPtr<AVehiclePawn> VehiclePawnClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Actors")
    TSoftClassPtr<AWeaponActor> WeaponActorClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Actors")
    TSoftClassPtr<AWeaponProjectileActor> WeaponProjectileActorClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Actors")
    TSoftClassPtr<AWorldEnvManager> WorldEnvManagerClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Actors")
    TSoftClassPtr<AWaterActor> WaterActorClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Actors")
    TSoftClassPtr<AActor> RainWeatherActorClass;

    /** Deferred decal parent or instance for wet ground, puddles and settled snow. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Weather")
    TSoftObjectPtr<UMaterialInterface> WeatherSurfaceDecalMaterial;

    // Only screen classes are configurable assets. Reusable buttons/settings rows are native
    // components, so opening a menu never synchronously loads separate component Blueprints.
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<UMainWorldWidget> StartMenuWidgetClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<UWorldSelectionWidget> WorldSelectionWidgetClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<UMainWorldWidget> MultiplayerMenuWidgetClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<UProjectSelectionWidget> ProjectSelectionWidgetClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<UPauseMenuWidget> PauseMenuWidgetClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<USettingsMenuWidget> SettingsMenuWidgetClass;

    /** WBP subclass of UBuildStatusWidget shown while a Projects entry is being built. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<UBuildStatusWidget> BuildStatusWidgetClass;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<UCreatorHUDWidget> CreatorHUDWidgetClass;

    /** Use a Blueprint child of UDebugHUDWidget; assign the current native HUD parent. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<UUserWidget> DebugWidgetClass;

    /** Use a Blueprint child of ULoadingHUDWidget; assign the current native HUD parent. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftClassPtr<UUserWidget> LoadingWidgetClass;

    /** Default font used across native HUD and menu widgets. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="UI")
    TSoftObjectPtr<UFont> MainUIFont;

    // Menu/navigation worlds. Soft references prevent menu maps from being resident in gameplay.
    // GameMode classes are deliberately not registered here; each destination map owns that choice.
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Worlds")
    TSoftObjectPtr<UWorld> GameplayWorld;

    /** Host map. Assign the same map explicitly only if that map intentionally uses a unified GameMode. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Worlds")
    TSoftObjectPtr<UWorld> HostWorld;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Worlds")
    TSoftObjectPtr<UWorld> ClientWorld;

    /** Single MainWorld. Set its menu GameMode explicitly in the map's World Settings. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Worlds")
    TSoftObjectPtr<UWorld> MainWorld;

    /** Optional per-world map overrides. Each referenced map owns its GameMode through World Settings. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Worlds", meta=(TitleProperty="WorldFolderName"))
    TArray<FV3DWorldLaunchProfile> WorldLaunchProfiles;

    // Rendering/default assets.
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> PlacementGridMaterial;

    /** Custom guide material (e.g., edge-only Masked or Wireframe) applied to placement preview meshes. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> PlacementGuideMaterial;

    /** Texture2DArray-based V3D parent materials (V3D_MaterialArray: 0=BaseColor, 1=Normal, 2=ORM, 3=Emissive): MI_Opaque (Masked) / MI_Translucent / MI_Toon, their TwoSided versions, and reserved names. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    FV3DMaterialSoftAssetReferences V3DMaterials;

    /** Base material used by baked V3D octahedral impostor LODs (ImpostorAtlasArray + /V3D/v3d.ush). */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> ImpostorMaterial;

    /** Optional 1m x 1m (100cm x 100cm) plane mesh (+X forward, +Z up, YZ plane) used for plane-based impostor rendering. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UStaticMesh> ImpostorPlaneMesh;

    /** Base material used by baked V3D terrain palettes (Texture2DArray + vertex-color layer weights). */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> TerrainMaterial;

    /** Parent material assigned to any material whose name ends with .foliage (e.g. TreeLeaf.foliage). */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> FoliageMaterial;

    /** Deferred decal parent material assigned to any material ending with .decal or .decal.static. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> DecalMaterial;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> StaticDecalLightMaterial;


    /** Underwater-only post-process material for the global ocean. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> OceanPostProcessMaterial;

    /** Global distance horizon fog post-process material (hides distant geometry without obscuring the skybox). */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> DistanceFogPostProcessMaterial;

    /** Fraction of MaxRenderDistance where distance horizon fog starts (0.1 .. 0.95). */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering", meta=(ClampMin="0.1", ClampMax="0.95"))
    float DistanceFogStartFraction = 0.72f;

    /** Falloff curve exponent for distance horizon fog (0.25 .. 6.0). */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering", meta=(ClampMin="0.25", ClampMax="6.0"))
    float DistanceFogExponent = 1.6f;

    /** Shared shader parameter collection used by global post-process/environment shaders. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialParameterCollection> ShaderLibraryMPC;

    /** Fallback white texture bound to shader parameters while dynamic render targets are inactive. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UTexture2D> FallbackWhiteTexture;

    /** Fallback translucent material used for placement preview when PlacementGuide/Grid materials are unassigned. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Rendering")
    TSoftObjectPtr<UMaterialInterface> FallbackTranslucentMaterial;


    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Environment")
    TSoftObjectPtr<UStaticMesh> SkyboxMesh;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Environment")
    TSoftObjectPtr<UMaterialInterface> CloudMaterial;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Water")
    TSoftObjectPtr<UStaticMesh> WaterMesh;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Water")
    TSoftObjectPtr<UMaterialInterface> WaterDecalMaterial;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Water")
    TSoftObjectPtr<UMaterialInterface> UnderWaterMaterial;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Weapon")
    TSoftObjectPtr<UStaticMesh> DefaultWeaponMesh;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character")
    TSoftObjectPtr<USkeletalMesh> DefaultCharacterSkeletalMesh;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character")
    TSoftObjectPtr<UPhysicsAsset> DefaultCharacterPhysicsAsset;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character")
    TSoftObjectPtr<USkeleton> DefaultCharacterSkeleton;


    /** Native C++ character AnimInstance class (defaults to UCharacterAnimInstance::StaticClass()). */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character")
    TSoftClassPtr<UAnimInstance> DefaultCharacterAnimInstanceClass;

    /** Default humanoid animations used by UCharacterAnimInstance's native C++ animation graph; overridden per-slot by matching .v3d clips. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Character|Animations", meta=(DisplayName="Default Character Animations"))
    FV3DSimulatorCharacterAnimations DefaultCharacterAnimations;

    /** All cooked sound defaults. Project-specific surfaces/events are configured in sounds.json. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Audio", meta=(DisplayName="Sound Defaults"))
    FV3DSimulatorAudioDefaults AudioDefaults;

    /** Unified master VFX material (M_V3D_VFX) and Niagara system (NS_V3D_VFX) customizable from Lua effect.spawn() and JSON configs. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="VFX", meta=(DisplayName="Effect Defaults"))
    FV3DSimulatorEffectDefaults EffectDefaults;

    // Enhanced Input is centralized for the same reason: controller Blueprints no longer hard-reference assets.
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputMappingContext> PrimaryInputMappingContext;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    int32 PrimaryInputMappingPriority = 50;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TArray<FV3DSimulatorInputMappingContextConfig> AdditionalInputMappingContexts;

    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> MoveAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> LookAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> JumpAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> SprintAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> CrouchAction;
    // Flying is now toggled by double-tapping Jump (Minecraft-style); FlyAction removed.
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> InteractAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> ToggleFirstPersonAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> ChangeCharacterAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> ToolbarScrollAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> ToggleItemListAction;

    /** Boolean action (default Q) to throw away / remove the active item from the hotbar (IA_ThrowAway). */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> ThrowAwayAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> SnapAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> VehicleMoveAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> VehicleThrottleAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> VehicleSteeringAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> VehicleStopAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> PauseAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> DebugAction;
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Input")
    TSoftObjectPtr<UInputAction> ChatAction;
};
