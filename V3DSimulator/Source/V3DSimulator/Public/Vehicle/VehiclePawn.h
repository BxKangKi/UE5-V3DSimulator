// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file VehiclePawn.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Chaos/PhysicsObject.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Simulator/ModelDefinitionTypes.h"
#include "VehiclePawn.generated.h"

class UBoxComponent;
class UPhysicalMaterial;
class UStaticMesh;
class UWorldBakedModelAsset;
class UBuoyancyComponent;
class UDynamicPointLightComponent;
class ULocalLightComponent;
struct FLightData;
class USpringArmComponent;
class UCameraComponent;
class UAudioComponent;
class APlayerController;
class UInputComponent;
class UWorld;
struct FCollisionQueryParams;
class FJsonObject;

UCLASS(BlueprintType)
class V3DSIMULATOR_API AVehiclePawn : public APawn
{
    GENERATED_BODY()

public:
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Gravity")
    TObjectPtr<class UGravityFieldComponent> GravityField;

    AVehiclePawn();

    UFUNCTION(BlueprintCallable, Category="Vehicle")
    bool EnterVehicle(APlayerController* PlayerController, APawn* PreviousPawn);

    UFUNCTION(BlueprintCallable, Category="Vehicle")
    void ExitVehicle();

    void ForceExitVehicle();

    UFUNCTION(BlueprintPure, Category="Vehicle|Model")
    const FString& GetObjectName() const { return ObjectName; }

    UFUNCTION(BlueprintPure, Category="Vehicle|Model")
    const FString& GetBaseName() const { return BaseName; }

    UFUNCTION(BlueprintPure, Category="Vehicle")
    bool IsOccupied() const { return IsValid(OccupyingController.Get()); }

    UFUNCTION(BlueprintPure, Category="Vehicle")
    bool IsAutonomousDriving() const;

    UFUNCTION(BlueprintPure, Category="Vehicle|Model")
    bool IsVehicleModelLoaded() const { return bVehicleModelLoaded; }

    bool ShouldUpdateVehicleSimulation() const;

    UFUNCTION(BlueprintCallable, Category="Vehicle|Input")
    void SetDriveInput(float Throttle, float Steering);

    UFUNCTION(BlueprintCallable, Category="Vehicle|Input")
    void SetThrottleInput(float Throttle);

    UFUNCTION(BlueprintCallable, Category="Vehicle|Input")
    void SetSteeringInput(float Steering);

    UFUNCTION(BlueprintCallable, Category="Vehicle|Input")
    void SetHandbrakeInput(bool bPressed);

    UFUNCTION(BlueprintPure, Category="Vehicle|Input")
    bool IsHandbrakeActive() const { return bHandbrakeInput; }

    UFUNCTION(BlueprintCallable, Category="Vehicle|Input")
    void ClearDriveInput();

    UFUNCTION(Server, Unreliable)
    void ServerSetDriveInput(float Throttle, float Steering);

    UFUNCTION(Server, Unreliable)
    void ServerSetHandbrakeInput(bool bPressed);

    UFUNCTION(BlueprintPure, Category="Vehicle")
    APawn* GetStoredPawn() const { return StoredPawn.Get(); }

    /** Runtime-only load. InModelReference must resolve to an immutable .v3d member. */
    UFUNCTION(BlueprintCallable, Category="Vehicle|Model")
    bool LoadVehicleModel(const FString& InModelReference, const FString& InObjectName);

    UFUNCTION(BlueprintCallable, Category="Vehicle|Physics")
    void ResetVehiclePoseAboveGround();

    /** Cycles through 3 third-person camera distance presets (0: Close, 1: Medium, 2: Far) and returns the new stage. */
    UFUNCTION(BlueprintCallable, Category="Vehicle|Camera")
    int32 CycleCameraDistanceStage();

    UFUNCTION(BlueprintCallable, Category="Vehicle|Camera")
    void SetCameraDistanceStage(int32 NewStage, bool bImmediate = false);

    UFUNCTION(BlueprintPure, Category="Vehicle|Camera")
    int32 GetCameraDistanceStage() const { return CameraDistanceStage; }

    void UpdateEngineAudioAndCameraLag(float DeltaSeconds);

    struct FVehicleParallelControlInput
    {
        float DeltaSeconds = 0.0f;
        float ThrottleInput = 0.0f;
        float SteeringInput = 0.0f;
        float SmoothedThrottleInput = 0.0f;
        float SmoothedSteeringInput = 0.0f;
        float ThrottleInputInterpSpeed = 2.4f;
        float SteeringInputRiseRate = 4.0f;
        float SteeringInputReturnRate = 11.0f;
        float SteeringInputSpeedDamping = 0.0f;
        float SteeringInputCurveExponent = 1.0f;
        float SteeringSpeedForFullAssist = 2800.0f;
        FVector BodyForward = FVector::ForwardVector;
        FVector BodyVelocity = FVector::ZeroVector;
    };

    struct FVehicleParallelControlOutput
    {
        float SmoothedThrottleInput = 0.0f;
        float SmoothedSteeringInput = 0.0f;
        bool bValid = false;
    };

    struct FVehicleAsyncWheelSnapshot
    {
        FVector LocalOffset = FVector::ZeroVector;
        FVector ImpactPoint = FVector::ZeroVector;
        FVector ImpactNormal = FVector::UpVector;
        FVector GroundVelocity = FVector::ZeroVector;
        float WheelRadius = 38.0f;
        float MinSpringLength = 12.0f;
        float MaxSpringLength = 70.0f;
        float TargetRideSpringLength = 42.0f;
        float BumpStopStartLength = 24.0f;
        float EffectiveSpringRate = 1.0f;
        float EffectiveDamping = 1.0f;
        float RequiredSupportForce = 0.0f;
        float SuspensionForceLimit = 0.0f;
        float SuspensionForceScale = 1.0f;
        float SlopeSupportMultiplier = 1.0f;
        float SuspensionStrength = 0.0f;
        float SuspensionDamping = 0.0f;
        float GroundContactGuardStrength = 0.0f;
        float GroundContactGuardDamping = 0.0f;
        float GroundContactGuardForceLimit = 0.0f;
        float SteerAngleRad = 0.0f;
        bool bHasContact = false;
        bool bFront = false;
        bool bRightSide = false;
    };

    struct FVehicleAsyncStepSnapshot
    {
        Chaos::FConstPhysicsObjectHandle PhysicsObject = nullptr;
        TArray<FVehicleAsyncWheelSnapshot, TInlineAllocator<8>> Wheels;
        FVector GravityUp = FVector::UpVector;
        FVector BodyExtent = FVector(190.0f, 88.0f, 48.0f);
        FVector TargetRoadUp = FVector::UpVector;
        FVector ExtraWorldForce = FVector::ZeroVector;
        FVector ExtraWorldTorque = FVector::ZeroVector;
        float VehicleMassKg = 1000.0f;
        float MassScale = 1.0f;
        float Wheelbase = 240.0f;
        float TrackWidth = 150.0f;
        float MaxSpeedForward = 4200.0f;
        float SmoothedThrottleInput = 0.0f;
        float SmoothedSteeringInput = 0.0f;
        float GearTorqueMultiplier = 1.0f;
        float DrivenFrontTorqueShare = 0.5f;
        float EngineForce = 0.0f;
        float ReverseForce = 0.0f;
        float BrakeForce = 0.0f;
        float EngineBrakingForce = 0.0f;
        float RollingResistance = 0.0f;
        float TireLongitudinalFriction = 1.0f;
        float TireLateralFriction = 1.0f;
        float TireCorneringStiffness = 1.0f;
        float LateralGrip = 1.0f;
        float MaxLateralGripForce = 0.0f;
        float TireSlipReferenceSpeed = 200.0f;
        float TireLateralForceScale = 1.0f;
        float FrontSteeringGripMultiplier = 1.0f;
        float RearSteeringGripMultiplier = 1.0f;
        float SpeedLateralGripScale = 1.0f;
        float HighSpeedGripAlpha = 0.0f;
        float HighSpeedSteeringAuthority = 1.0f;
        float HighSpeedFrontGripBoost = 1.0f;
        float SteeringLateralGripReserve = 0.0f;
        float DriveForceCenterOfMassHeightBlend = 0.5f;
        float LateralForceCenterOfMassHeightBlend = 0.5f;
        float AntiRollBarStiffness = 0.0f;
        float MaxAntiRollForce = 0.0f;
        float GroundedPitchRollDampingTorque = 0.0f;
        float MaxGroundedPitchRollDampingTorque = 0.0f;
        float TerrainAttitudeTorqueStrength = 0.0f;
        float TerrainAttitudeTorqueDamping = 0.0f;
        float MaxTerrainAttitudeTorque = 0.0f;
        float SteeringYawRateAssist = 0.0f;
        float SteeringYawDamping = 0.0f;
        float MaxSteeringAssistTorque = 0.0f;
        float BaseSteeringAngleRad = 0.0f;
        float LowSpeedSteeringYawAssistSpeed = 420.0f;
        float HighSpeedYawAssistStartSpeed = 900.0f;
        float HighSpeedYawAssistStrength = 0.0f;
        float SteeringSpeedForFullAssist = 2800.0f;
        float MaxAngularVelocityRadians = 4.0f;
        float AirborneAngularDampingTorque = 0.0f;
        float MaxAirborneAngularDampingTorque = 0.0f;
        bool bStraightLineDrive = false;
        bool bHasTargetRoadUp = false;
        bool bHandbrakeInput = false;
        bool bIsOccupied = false;
        bool bValid = false;
    };

    FVehicleParallelControlInput BuildParallelControlInput(float DeltaSeconds) const;
    static FVehicleParallelControlOutput CalculateParallelControlOutput(const FVehicleParallelControlInput& Input);
    void ApplyParallelControlOutput(const FVehicleParallelControlOutput& Output);
    void UpdateVehicleFromSubSystem(float DeltaSeconds);
    bool BuildAsyncStepSnapshot(float DeltaSeconds, FVehicleAsyncStepSnapshot& OutSnapshot);

protected:
    virtual void BeginPlay() override;
    virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void Destroyed() override;
    virtual void SetupPlayerInputComponent(UInputComponent* PlayerInputComponent) override;

private:
    UPROPERTY(VisibleAnywhere)
    TObjectPtr<UBoxComponent> Body;

    UPROPERTY(VisibleAnywhere)
    TObjectPtr<UBuoyancyComponent> BuoyancyComponent;

    UPROPERTY(VisibleAnywhere)
    TObjectPtr<USpringArmComponent> SpringArm;

    UPROPERTY(VisibleAnywhere)
    TObjectPtr<UCameraComponent> Camera;

    UPROPERTY()
    TObjectPtr<APlayerController> OccupyingController;

    UPROPERTY()
    TObjectPtr<APawn> StoredPawn;

    FRotator StoredControlRotation = FRotator::ZeroRotator;
    FTransform StoredPawnTransformBeforeEnter = FTransform::Identity;
    bool bHasStoredControlRotation = false;
    bool bHasStoredPawnTransform = false;

    UPROPERTY(EditAnywhere, Category="Vehicle|Camera")
    bool bResetCharacterCameraOnExit = true;

    // 3-stage camera distance presets (0: Close, 1: Medium [default], 2: Far).
    int32 CameraDistanceStage = 1;
    float TargetCameraArmLength = 880.0f;
    FVector TargetCameraSocketOffset = FVector(0.0, 0.0, 165.0);
    void ComputeCameraStageParameters(int32 Stage, float& OutArmLength, FVector& OutSocketOffset) const;

    UPROPERTY(Transient)
    TObjectPtr<UPhysicalMaterial> LowFrictionPhysicalMaterial;

    UPROPERTY(Transient)
    TArray<TObjectPtr<ULocalLightComponent>> LoadedLightComponents;

    void SpawnVehicleLights(const TArray<FLightData>& Lights);
    void ClearVehicleLights();

    // Default chassis mass is one metric ton. ApplyVehicleBodyPhysicsSettings() pushes this
    // into Chaos so suspension, tire load, drive force, and damping are tuned around a 1000 kg car.
    UPROPERTY(EditAnywhere, Category="Vehicle", meta=(ClampMin="1.0"))
    float VehicleMassKg = 1000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float SuspensionRestLength = 56.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float SuspensionTraceExtra = 82.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float SuspensionStrength = 16000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float SuspensionDamping = 3800.0f;

    // Limits spring speed used by the damper. Compression is allowed to react quickly for a one-ton chassis,
    // while rebound is still damped in code so the vehicle does not hop after sharp contacts.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0"))
    float MaxSuspensionVelocity = 270.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0"))
    float SuspensionContactSmoothingSpeed = 112.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension")
    bool bUseSuspensionSweep = true;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.05", ClampMax="1.0"))
    float SuspensionSweepRadiusScale = 0.82f;

    // Near-miss wheel traces can help the chassis pitch/roll toward a ramp before full tire load returns.
    // This restores contact on slopes without adding fake support force or snapping to the floor.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0", ClampMax="1.0"))
    float UngroundedRoadTraceAttitudeWeight = 0.42f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float MaxSuspensionForcePerWheel = 820000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float UprightTorqueDamping = 150000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float LoadedWheelVisualRestLengthRatio = 0.68f;

    // Visual-only wheel travel scale. Physics still uses the full suspension trace, but the rendered tire
    // moves a smaller amount around the authored ride pose so the gap changes like a real passenger car.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.1", ClampMax="1.0"))
    float WheelVisualSuspensionTravelScale = 0.42f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.1"))
    float WheelVisualSuspensionInterpSpeed = 34.0f;

    // Maximum upward compression from the authored/static wheel pose.
    // Keep this short so tires cannot travel deep into the chassis.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="2.0", ClampMax="30.0"))
    float MaxWheelCompressionTravel = 4.5f;

    // Downward droop from the authored/static wheel pose. This is separate from compression:
    // the wheel does not need to move far into the body, but it does need enough extension
    // to stay in contact over slopes, crests, and uneven ground.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="4.0", ClampMax="80.0"))
    float MaxWheelDroopTravel = 16.0f;

    // Required fallback gap between the top of the tire and the lower chassis collision box
    // when no authored wheel-rest length is available. Runtime glTF wheels preserve their
    // authored rest pose and use MaxWheelCompressionTravel for the upward limit.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0", ClampMax="30.0"))
    float MinimumWheelBodyClearance = 8.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float WheelGroundContactBuffer = 0.05f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float MaxWheelStepHeight = 28.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float GroundedDownforceCoefficient = 0.0022f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float MaxGroundedDownforce = 140000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float AirborneDownforceCoefficient = 0.00115f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float MaxAirborneDownforce = 56000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float MinimumDownforceSpeed = 180.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float FrontDownforceCoefficient = 0.0012f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float MaxFrontDownforce = 65000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float ThrottleFrontDownforce = 3200.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Pitch", meta=(ClampMin="0.0", ClampMax="1.0"))
    float DriveForceCenterOfMassHeightBlend = 0.92f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Roll", meta=(ClampMin="0.0", ClampMax="1.0"))
    float LateralForceCenterOfMassHeightBlend = 0.96f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float EngineForce = 760000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float ReverseForce = 460000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float BrakeForce = 1850000.0f;

    /** Enables load- and slope-aware automatic gear shifting to multiply wheel torque on climbs. */
    UPROPERTY(EditAnywhere, Category="Vehicle|Transmission")
    bool bEnableAutomaticTransmission = true;

    UPROPERTY(EditAnywhere, Category="Vehicle|Transmission")
    TArray<float> GearRatios = { 3.60f, 2.35f, 1.62f, 1.18f, 0.90f, 0.72f };

    UPROPERTY(EditAnywhere, Category="Vehicle|Transmission", meta=(ClampMin="0.1"))
    float ReverseGearRatio = 3.40f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Transmission", meta=(ClampMin="0.1"))
    float FinalDriveRatio = 3.42f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Transmission", meta=(ClampMin="400.0"))
    float IdleRPM = 900.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Transmission", meta=(ClampMin="2000.0"))
    float RedlineRPM = 6800.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Transmission", meta=(ClampMin="1500.0"))
    float UpshiftRPM = 5800.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Transmission", meta=(ClampMin="800.0"))
    float DownshiftRPM = 2400.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Transmission", meta=(ClampMin="0.05", ClampMax="2.0"))
    float GearShiftCooldownSeconds = 0.35f;

    UFUNCTION(BlueprintPure, Category="Vehicle|Transmission")
    int32 GetCurrentGear() const { return CurrentGear; }

    UFUNCTION(BlueprintPure, Category="Vehicle|Transmission")
    float GetCurrentEngineRPM() const { return CurrentEngineRPM; }

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.0"))
    float SteeringTorque = 0.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="1.0", ClampMax="55.0"))
    float MaxSteeringAngleDegrees = 38.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.0"))
    float MinSteeringSpeedFactor = 0.30f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.0"))
    float MaxSteeringSpeedFactor = 1.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="1.0"))
    float SteeringSpeedForFullAssist = 2800.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.0"))
    float SteeringYawRateAssist = 72000.0f;

    // Adds smooth anti-understeer yaw assistance at medium and highway speeds (GTA5-style tracking).
    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.0"))
    float HighSpeedYawAssistStrength = 48000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="100.0"))
    float HighSpeedYawAssistStartSpeed = 650.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.0"))
    float SteeringYawDamping = 78000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.0"))
    float MaxSteeringAssistTorque = 780000.0f;

    // Smooth low-speed yaw helper so parking and tight city turns feel crisp without pivoting in place.
    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.0"))
    float LowSpeedSteeringYawAssistSpeed = 95.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.1"))
    float FrontSteeringGripMultiplier = 1.35f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.1"))
    float RearSteeringGripMultiplier = 1.48f;

    /** Extra front-axle cornering stiffness blended in only while steering at high speed. */
    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="1.0", ClampMax="2.0"))
    float HighSpeedFrontGripBoost = 1.45f;

    /**
     * Multiplies high-speed steering angle, front grip reservation, and understeer yaw assistance.
     */
    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="1.0", ClampMax="2.0"))
    float HighSpeedSteeringAuthorityScale = 1.25f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering")
    float LateralGrip = 1.55f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering")
    float MaxLateralGripForce = 850000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float RollingResistance = 0.012f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float UprightTorqueStrength = 0.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float WheelRadius = 33.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float WheelWidth = 24.0f;

    /**
     * User-authored chassis ride-height adjustment in centimeters.
     * Positive values raise the complete vehicle; negative values lower it without changing wheel geometry.
     */
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="-30.0", ClampMax="30.0"))
    float RideHeightOffset = 0.0f;

    /** Additive wheel-mount height in centimeters, loaded from the vehicle JSON. */
    UPROPERTY(EditAnywhere, Category="Vehicle|Wheels", meta=(ClampMin="-200.0", ClampMax="200.0"))
    float WheelHeightOffset = 0.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Wheels", meta=(ClampMin="-200.0", ClampMax="200.0"))
    float FrontWheelHeightOffset = 0.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Wheels", meta=(ClampMin="-200.0", ClampMax="200.0"))
    float RearWheelHeightOffset = 0.0f;

    /** Optional additive offsets per sorted wheel (front-right, front-left, rear-right, rear-left). */
    UPROPERTY(EditAnywhere, Category="Vehicle|Wheels")
    TArray<float> WheelHeightOffsets;

    /**
     * Visual rolling direction for forward travel. Unreal's vehicle-forward axis requires -1 for
     * the usual glTF wheel orientation. Set this to 1 in the read-only vehicle JSON only when an
     * authored model uses the opposite wheel-axis convention.
     */
    UPROPERTY(EditAnywhere, Category="Vehicle|Wheels", meta=(ClampMin="-1.0", ClampMax="1.0"))
    float WheelSpinDirection = -1.0f;

    /**
     * Optional exact node/mesh names that identify wheel meshes when the model does not use the
     * built-in wheel/tire naming convention. Identified wheels are excluded from the chassis hitbox.
     */
    UPROPERTY(EditAnywhere, Category="Vehicle|Wheels")
    TArray<FString> WheelMeshNames;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float MaxSpeedForward = 4200.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Tires", meta=(ClampMin="0.1"))
    float TireLongitudinalFriction = 1.48f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Tires", meta=(ClampMin="0.1"))
    float TireLateralFriction = 1.85f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Tires", meta=(ClampMin="0.1"))
    float TireCorneringStiffness = 12.5f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Tires", meta=(ClampMin="1.0"))
    float TireSlipReferenceSpeed = 120.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Tires", meta=(ClampMin="0.1", ClampMax="1.0"))
    float HighSpeedLateralGripScale = 1.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Tires", meta=(ClampMin="100.0"))
    float HighSpeedLateralGripSpeed = 3400.0f;

    /**
     * Minimum share of the tire friction circle reserved for cornering while steering at speed.
     * This prevents full throttle from consuming all lateral authority and making the car run wide.
     */
    UPROPERTY(EditAnywhere, Category="Vehicle|Tires", meta=(ClampMin="0.0", ClampMax="0.90"))
    float SteeringLateralGripReserve = 0.72f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Tires", meta=(ClampMin="0.0", ClampMax="1.0"))
    float DrivenFrontTorqueShare = 0.25f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Tires", meta=(ClampMin="0.0"))
    float EngineBrakingForce = 95000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="1.0", ClampMax="45.0"))
    float HighSpeedSteeringAngleDegrees = 9.5f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Steering", meta=(ClampMin="0.0", ClampMax="1.0"))
    float AckermannStrength = 1.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float AerodynamicDragCoefficient = 0.010f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Aero", meta=(ClampMin="0.0"))
    float MaxAerodynamicDrag = 480000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Roll", meta=(ClampMin="0.0"))
    float AntiRollBarStiffness = 94000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Roll", meta=(ClampMin="0.0"))
    float MaxAntiRollForce = 250000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Air", meta=(ClampMin="0.0"))
    float AirborneAngularDampingTorque = 150000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Air", meta=(ClampMin="0.0"))
    float MaxAirborneAngularDampingTorque = 260000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Air", meta=(ClampMin="0.5"))
    float MaxAngularVelocityRadians = 3.20f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Input", meta=(ClampMin="0.1"))
    float ThrottleInputInterpSpeed = 2.4f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Input", meta=(ClampMin="0.1"))
    float SteeringInputInterpSpeed = 14.0f;

    // Progressive steering-wheel wind-up rate so turning feels like rotating a real wheel, never snapping.
    UPROPERTY(EditAnywhere, Category="Vehicle|Input", meta=(ClampMin="0.1"))
    float SteeringInputRiseRate = 3.2f;

    // Smooth caster self-centering return rate when releasing steering input.
    UPROPERTY(EditAnywhere, Category="Vehicle|Input", meta=(ClampMin="0.1"))
    float SteeringInputReturnRate = 5.6f;

    // High speed smoothly moderates hand-wheel turn-in speed for calm highway stability.
    UPROPERTY(EditAnywhere, Category="Vehicle|Input", meta=(ClampMin="0.0", ClampMax="1.0"))
    float SteeringInputSpeedDamping = 0.42f;

    // Analog curve exponent (progressive S-curve is applied on top of smoothed wheel position).
    UPROPERTY(EditAnywhere, Category="Vehicle|Input", meta=(ClampMin="1.0", ClampMax="3.0"))
    float SteeringInputCurveExponent = 1.0f;

    // The subsystem update path is the authority. Mixing Actor async physics tick with normal tick
    // caused duplicate/flickering integration on projects where Chaos async tick availability changes.
    // Chassis clearance is intentionally lower than the tire diameter. A normal car body should sit
    // roughly half a wheel radius above the road, while wheels occupy the wheel wells.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.10", ClampMax="1.00"))
    float BodyGroundClearanceWheelRadiusRatio = 0.32f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension")
    bool bPreventWheelVisualGroundPenetration = true;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0", ClampMax="6.0"))
    float WheelVisualGroundContactBuffer = 0.05f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.1", ClampMax="1.0"))
    float WheelVisualGroundSweepRadiusScale = 0.86f;

    // Hard bottom-out support used only when a wheel trace says the tire would be pushed into the road.
    // It prevents uphill ramp entry from swallowing the tire without acting as a constant ride-height lift.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0"))
    float WheelGroundContactGuardStrength = 340000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0"))
    float WheelGroundContactGuardDamping = 56000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0"))
    float MaxWheelGroundContactGuardForce = 1050000.0f;

    // Extra compression support for curbs/steps. It lifts the chassis with the wheel instead of
    // letting the visual tire consume the whole step by itself.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0"))
    float StepBodyFollowAssistStrength = 52000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0"))
    float StepBodyFollowAssistDamping = 26000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0"))
    float MaxStepBodyFollowAssistForce = 360000.0f;

    // Bounds visual/tire smoothing changes during a hitch. The suspension derivative uses the
    // actual sample interval; continuous Chaos forces must never be multiplied by this value.
    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.004", ClampMax="0.05"))
    float MaxWheelForceControlDeltaSeconds = 0.0166667f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0", ClampMax="1.0"))
    float MinSuspensionHitNormalDot = 0.66f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0", ClampMax="1.0"))
    float SuspensionForceScale = 1.0f;

    // Hard cap for raycast suspension support. The cap allows the one-ton chassis to stay above the wheels
    // on uphill transitions and deep compression; asymmetric rebound damping still prevents hop.
    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="1.0", ClampMax="2.5"))
    float MaxSuspensionSupportMultiplier = 1.92f;

    // Downward damping applied only while grounded and moving upward quickly; this removes rebound pops
    // without teleporting or gluing the chassis to uneven terrain.
    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float GroundedReboundDamping = 36000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float MaxGroundedReboundDampingForce = 500000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float GroundedReboundSpeedThreshold = 48.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.1"))
    float SuspensionForceInterpSpeed = 240.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="1000.0"))
    float MaxSuspensionForceChangePerSecond = 14500000.0f;

    // Extra force-response speed used only when the suspension is compressing into the ground.
    // This compensates for the one-ton chassis without making rebound launch the car upward.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.1", ClampMax="5.0"))
    float SuspensionCompressionRiseMultiplier = 3.85f;

    // Unloading/rebound releases promptly so the chassis never stays floating after crests or bumps.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.1", ClampMax="5.0"))
    float SuspensionReboundReleaseMultiplier = 2.20f;

    // Uses measured wheel trace-length change as an early bump/compression signal. Body velocity alone
    // can react late when a rising curb or uneven ground reaches the tire before the chassis starts moving.
    UPROPERTY(EditAnywhere, Category="Vehicle|Suspension", meta=(ClampMin="0.0", ClampMax="1.0"))
    float SuspensionTraceCompressionVelocityBlend = 1.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0", ClampMax="1.0"))
    float TireLateralForceScale = 0.96f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.1"))
    float TireForceInterpSpeed = 45.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="1000.0"))
    float MaxLateralForceChangePerSecond = 4500000.0f;

    // Direct pitch/roll angular damping used only while wheels are grounded.
    // This removes slow chassis wallow without locking yaw or snapping the car flat.
    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float GroundedPitchRollAngularDamping = 28.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.05"))
    float MaxGroundedPitchRollAngularVelocity = 0.40f;

    // Pitch/roll-only chassis stabilizer. It damps the loose body sway without locking yaw.
    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float GroundedPitchRollDampingTorque = 360000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float MaxGroundedPitchRollDampingTorque = 680000.0f;

    // Aligns the chassis toward the wheel-supported road plane, not flat world-up.
    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float TerrainAttitudeTorqueStrength = 176000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float TerrainAttitudeTorqueDamping = 440000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float MaxTerrainAttitudeTorque = 760000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.1"))
    float MaxGroundedPitchRollRateRadians = 0.58f;

    UPROPERTY(EditAnywhere, Category="Vehicle|Stability", meta=(ClampMin="0.0"))
    float LowSpeedPitchRollAngularDamping = 28.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    FVector BodyExtent = FVector(160.0f, 78.0f, 42.0f);

    UPROPERTY(EditAnywhere, Category="Vehicle")
    TArray<FVector> WheelOffsets;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float MinimumBodyGroundClearance = 6.0f;

    // Soft skid-plate clearance guard. It only adds force when the chassis underside is already
    // below the intended clearance, so it prevents uphill ground digging without snapping to ground.
    UPROPERTY(EditAnywhere, Category="Vehicle")
    float ChassisAntiGroundStickStrength = 68000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float ChassisAntiGroundStickDamping = 24000.0f;

    UPROPERTY(EditAnywhere, Category="Vehicle")
    float MaxChassisAntiGroundStickForce = 460000.0f;

    UPROPERTY()
    /** Range-reading facade for one v3d:// model; it never contains or opens a source GLB. */
    TObjectPtr<UWorldBakedModelAsset> BakedAsset;

    UPROPERTY()
    TMap<int32, TObjectPtr<UStaticMesh>> MeshCache;

    // Mesh payloads are prepared concurrently off-thread. Only the final Unreal resource commit
    // is serialized by UWorldBakedModelAsset/glTFRuntime on the game thread.
    uint64 AsyncMeshLoadGeneration = 0;
    int32 PendingAsyncMeshLoads = 0;
    bool bAsyncMeshLoadFailed = false;
    bool bResumingAsyncMeshLoad = false;
    bool bDispatchingAsyncMeshPreload = false;
    FString PendingAsyncModelReference;
    FString PendingAsyncObjectName;

    int32 InstancedRenderRegistrationId = INDEX_NONE;
    TArray<int32> LoadedWheelRenderPartIndices;
    bool bVehicleModelLoaded = false;

protected:
    // Kept non-private for UE 5.8 replication registration (DOREPLIFETIME accessibility check).
    UPROPERTY(ReplicatedUsing=OnRep_VehicleModelReplicationData)
    FString ReplicatedModelReference;

    UPROPERTY(ReplicatedUsing=OnRep_VehicleModelReplicationData)
    FString ReplicatedObjectName;

private:
    UFUNCTION()
    void OnRep_VehicleModelReplicationData();

    UPROPERTY()
    FString ModelReference;

    UPROPERTY()
    FString ObjectName = TEXT("Vehicle");

    UPROPERTY()
    FString BaseName = TEXT("Vehicle");

    TArray<FQuat> LoadedWheelBaseRotations;
    TArray<FVector> LoadedWheelBaseScales;
    TArray<FVector> LoadedWheelVisualCenterOffsets;
    TArray<float> WheelTargetSpringLengths;
    TArray<float> LoadedWheelGroundRadii;
    FBox LoadedBodyVisualBounds = FBox(ForceInit);
    FBox LoadedWheelVisualRestBounds = FBox(ForceInit);

    float RuntimeWheelRadius = 0.0f;
    float WheelTrackCenterY = 0.0f;
    int32 CurrentGear = 1;
    float CurrentEngineRPM = 900.0f;
    float GearShiftCooldownRemaining = 0.0f;

    TArray<float> WheelSpinDegrees;
    TArray<float> WheelSpringLengths;
    TArray<float> WheelVisualSpringLengths;
    TArray<float> WheelSuspensionForces;
    TArray<float> WheelLateralForces;
    TArray<bool> WheelGrounded;

    float ThrottleInput = 0.0f;
    float SteeringInput = 0.0f;
    float SmoothedThrottleInput = 0.0f;
    float SmoothedSteeringInput = 0.0f;
    bool bHandbrakeInput = false;
    FVector SmoothedRoadUp = FVector::UpVector;
    bool bHasSmoothedRoadUp = false;

    bool bSkipVehicleInputSmoothingForCurrentRun = false;
    bool bCaptureAsyncSnapshotForCurrentRun = false;
    FVehicleAsyncStepSnapshot PendingAsyncSnapshot;

    // Train (VehicleType::Train) rail-guided kinematics & tuning
    EModelVehicleType VehicleType = EModelVehicleType::Car;
    float TrainMaxSpeed = 3600.0f;
    float TrainAcceleration = 450.0f;
    float TrainBrakeDeceleration = 900.0f;
    float TrainCoastDeceleration = 80.0f;
    float TrainRailSnapDistance = 800.0f;
    float TrainRailHeightOffset = 0.0f;
    float TrainBogieWheelbase = 0.0f;
    int32 ActiveRailTrackId = INDEX_NONE;
    float TrainTrackDistanceCm = 0.0f;
    float TrainRailDirectionSign = 1.0f;
    float TrainSpeedCmPerSec = 0.0f;
    float TrainFrontBogieYawDeg = 0.0f;
    float TrainRearBogieYawDeg = 0.0f;
    bool bTrainLockedToRail = false;
    bool bTrainAutoCruise = true;
    float TrainAutoCruiseSpeedRatio = 0.48f;
    float TrainEndpointDwellRemaining = 0.0f;

    // 3D spatial looping engine audio (driven by RPM/speed for player & autonomous vehicles)
    FString EngineSoundReference;
    float EngineSoundVolume = 0.55f;
    float EngineSoundPitchMin = 0.72f;
    float EngineSoundPitchMax = 1.85f;
    UPROPERTY(Transient)
    TObjectPtr<UAudioComponent> EngineAudioComponent;
    FString LoadedEngineSoundReference;
    uint64 EngineAudioLoadGeneration = 0;
    float SmoothedEngineAudioPitch = 0.75f;
    float SmoothedEngineAudioVolume = 0.0f;
    FVector LastEngineAudioLocation = FVector::ZeroVector;
    bool bHasLastEngineAudioLocation = false;

    FString BrakeSoundReference;
    float BrakeSoundVolume = 0.72f;
    UPROPERTY(Transient)
    TObjectPtr<UAudioComponent> BrakeAudioComponent;
    FString LoadedBrakeSoundReference;
    uint64 BrakeAudioLoadGeneration = 0;
    float SmoothedBrakeAudioVolume = 0.0f;

    void EnsureEngineAudioLoaded();
    void StopEngineAudio();
    void EnsureBrakeAudioLoaded();
    void StopBrakeAudio();

    void RunVehiclePhysicsSteps(float DeltaSeconds);
    void StepVehiclePhysics(float DeltaSeconds);
    void UpdateVehicleInputSmoothing(float DeltaSeconds);
    void ResetVehicleTuningToClassDefaults();
    bool ApplyVehicleTuningJsonObject(const TSharedPtr<FJsonObject>& JsonObject);
    void AddVehicleForce(const FVector& Force);
    void AddVehicleForceAtLocation(const FVector& Force, const FVector& Location);
    void AddVehicleTorqueInRadians(const FVector& Torque);
    float UpdateAutomaticTransmission(float DeltaSeconds, float ForwardSpeed, float RoadGradeSin, float SignedThrottle);
    void ApplySuspensionAndDrive(float DeltaSeconds);
    void ApplyAeroDownforce(int32 GroundedWheels);
    void ApplyGroundedPitchRollDamping(int32 GroundedWheels, float DeltaSeconds);
    void ApplyChassisClearanceProtection(UWorld* World, const FTransform& BodyTransform, const FCollisionQueryParams& QueryParams);
    void ApplyVehicleBodyPhysicsSettings();
    FVector GetGravityUp() const;
    float GetGravityMagnitude() const;
    float GetVehicleMassScale() const;
    float GetEffectiveWheelRadius(int32 WheelIndex = INDEX_NONE) const;
    float GetPhysicsBodyGroundClearance() const;
    float GetMinimumWheelSpringLength(int32 WheelIndex = INDEX_NONE) const;
    float GetEffectiveSuspensionRestLength(int32 WheelIndex = INDEX_NONE) const;
    float GetTargetWheelSpringLength(int32 WheelIndex = INDEX_NONE) const;
    FVector GetFrontAxleForceLocation() const;
    void UpdateWheelVisuals(float DeltaSeconds);
    void UpdateTrainSimulation(float DeltaSeconds);
    void UpdateTrainWheelVisuals(float DeltaSeconds);
    void ComputeTrainBogieAxles(float& OutFrontAxleX, float& OutRearAxleX, float& OutWheelBottomLocalZ) const;
    void ClearLoadedVehicleModel();
    void ReleaseRuntimeResources();
    UStaticMesh* LoadMeshByIndex(int32 MeshIndex);
    bool BeginAsyncMeshPreload();
    void HandleAsyncMeshPreloadResult(uint64 Generation, int32 MeshIndex, UStaticMesh* Mesh);
    void FinishAsyncMeshPreload(uint64 Generation);
    bool IsWheelMeshName(const FString& Name) const;
    void ApplyConfiguredWheelHeightOffsets();
    float GetConfiguredWheelHeightOffset(int32 WheelIndex, float FrontRearSplitX) const;
    void ActivateVehicleAfterModelLoad();
    void DeactivateVehicleUntilModelLoaded();
    FVector GetExitLocation() const;
    void ExitVehicleInternal(bool bForceExit);
    bool FindSafeExitTransform(APawn* PawnToExit, FVector& OutLocation, FRotator& OutRotation) const;
    float GetDesiredCenterHeightAboveGround() const;
    float GetDownforceClearanceScale() const;
    void RestoreStoredPawnCamera(APlayerController* PlayerController, APawn* PawnToRestore) const;
    void UpdatePlayerControlCameraAndFadeState(bool bPlayerControlled);
};
