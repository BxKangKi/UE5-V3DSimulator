// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterAnimInstance.cpp
 * Role: Native C++ humanoid animation graph, AssetRegistry default loader, .v3d clip override resolver,
 * ragdoll recovery pose blender, and critically damped dynamic hair solver.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Character/CharacterAnimInstance.h"
#include "Model/V3DModelAnimation.h"
#include "Character/HairBonePolicy.h"
#include "Character/HairSimulationMath.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PhysicsEngine/AggregateGeom.h"
#include "Gravity/GravityFieldTypes.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "System/PhysicsHelper.h"
#include "System/MacroLibrary.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "Character/CharacterController.h"
#include "Character/CharacterComponent.h"
#include "System/GameManagerSubSystem.h"
#include "World/WaterQuerySubsystem.h"
#include "Weapon/WeaponActor.h"
#include "Components/SkeletalMeshComponent.h"
#include "Animation/AnimInstanceProxy.h"
#include "Animation/AnimNodeBase.h"
#include "Animation/AnimNotifies/AnimNotify.h"
#include "Animation/PoseSnapshot.h"
#include "BonePose.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Animation/AnimSequence.h"
#include "Animation/BlendSpace.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "Format/v3d.h"

namespace
{
    constexpr int32 GAnimSlotCount = static_cast<int32>(ECharacterAnimSlot::Count);

    enum class EHumanoidGraphState : uint8
    {
        GroundLocomotion = 0, // Continuous Idle -> Walk -> Run speed blend (+ Turn-In-Place when stationary)
        CrouchLocomotion,     // Continuous CrouchIdle -> CrouchWalk speed blend (+ Crouch Turn-In-Place)
        Jump,
        Fall,
        Land,
        Fly,
        Swim,
        Dive,
        Ragdoll,
        GetUp
    };

    struct FNativeGraphSnapshot
    {
        float Speed = 0.0f;
        float MoveSpeed = 0.0f;
        float UpSpeed = 0.0f;
        float RotationSpeed = 0.0f;
        float YawAngularVelocityDeg = 0.0f;
        float MoveDirectionAngle = 0.0f;
        float TurnInPlaceDirection = 0.0f;
        float TurnInPlaceWeight = 0.0f;
        float IsLieOnBack = 0.0f;
        float WalkSpeedRef = 200.0f;
        float RunSpeedRef = 533.3f;
        float CrouchSpeedRef = 100.0f;
        float SwimSpeedRef = 210.0f;
        float SwimSprintSpeedRef = 420.0f;
        float FlySpeedRef = CharacterConstants::FlyingSprintMaxSpeed;
        float VerticalVel = 0.0f;
        bool bShouldMove = false;
        bool bIsGazeLocked = false;
        bool bIsTurningInPlace = false;
        bool bIsFlying = false;
        bool bIsSwimming = false;
        bool bIsSwimmingSurface = false;
        bool bIsFalling = false;
        bool bIsGrounded = false;
        bool bIsCrouch = false;
        bool bIsDiving = false;
        bool bIsRagdoll = false;
        uint32 PunchTriggerSerial = 0;
        bool bIsGettingUp = false;
    };

    // Humanoid character animation proxy extending FEntityAnimInstanceProxy:
    // - Inherits generic multi-layer Lua/Entity playback & AnimBP node composability (FAnimNode_EntityNativeGraph).
    // - Adds continuous speed-blended humanoid locomotion (Idle <-> Walk <-> Run, CrouchIdle <-> CrouchWalk),
    //   Turn-In-Place, gaze-locked Forward/Backward locomotion with travel-aligned lower body, obstacle mantling,
    //   ragdoll recovery blending, and dynamic hair simulation.
    class FCharacterAnimInstanceProxy final : public FEntityAnimInstanceProxy
    {
    public:
        explicit FCharacterAnimInstanceProxy(UAnimInstance* Instance)
            : FEntityAnimInstanceProxy(Instance)
        {
            FMemory::Memzero(ResolvedClips, sizeof(ResolvedClips));
            FMemory::Memzero(SlotPhaseOffsets, sizeof(SlotPhaseOffsets));
            FMemory::Memzero(CachedPhaseClips, sizeof(CachedPhaseClips));
        }

    protected:
        struct FHairAnimNode
        {
            int32 MeshBoneIndex = INDEX_NONE;
            int32 ParentMeshBoneIndex = INDEX_NONE;
            int32 ParentNodeIndex = INDEX_NONE; // Nearest simulated ancestor, or INDEX_NONE for a scalp anchor.
            int32 ChainDepth = 0;
            FVector SimPosWS = FVector::ZeroVector;
            FVector VelocityWS = FVector::ZeroVector;
            FTransform PreviousParentWS = FTransform::Identity;
            FTransform AuthoredLocal = FTransform::Identity;
            FTransform SolvedBoneWS = FTransform::Identity;
            int32 AnchorIndex = INDEX_NONE;
            bool bSolvedThisEvaluation = false;
            bool bInitialized = false;
        };

        struct FHairAnchor
        {
            int32 MeshBoneIndex = INDEX_NONE;
            FTransform RagdollWorld = FTransform::Identity;
            bool bHasRagdollPose = false;
            bool bHasPrevRagdollPose = false;
        };

        enum class EHairColliderShape : uint8
        {
            Sphere,
            Capsule,
            Box
        };

        struct FHairColliderPrimitive
        {
            int32 MeshBoneIndex = INDEX_NONE;
            EHairColliderShape Shape = EHairColliderShape::Sphere;
            FVector LocalOffset = FVector::ZeroVector;
            FQuat LocalRotation = FQuat::Identity;
            FVector LocalHalfExtents = FVector::ZeroVector;
            float Radius = 10.0f;
            FTransform RagdollBoneWS = FTransform::Identity;
            bool bHasRagdollPose = false;
        };


        static constexpr int32 PhaseSampleCount = 16;
        static constexpr int32 DirectionalClipCount = 6;
        static constexpr ECharacterAnimSlot DirectionalSlots[DirectionalClipCount] = {
            ECharacterAnimSlot::WalkForward,
            ECharacterAnimSlot::WalkBackward,
            ECharacterAnimSlot::RunForward,
            ECharacterAnimSlot::RunBackward,
            ECharacterAnimSlot::CrouchWalkForward,
            ECharacterAnimSlot::CrouchWalkBackward
        };

        static float WrapUnitPhase(float Phase)
        {
            Phase = FMath::Fmod(Phase, 1.0f);
            return (Phase < 0.0f) ? (Phase + 1.0f) : Phase;
        }

        float GetSlotPhaseOffset(const ECharacterAnimSlot Slot) const
        {
            const int32 Idx = static_cast<int32>(Slot);
            return (Idx >= 0 && Idx < GAnimSlotCount) ? SlotPhaseOffsets[Idx] : 0.0f;
        }

        const UAnimSequence* GetClip(const ECharacterAnimSlot Slot) const
        {
            const int32 Idx = static_cast<int32>(Slot);
            return (Idx >= 0 && Idx < GAnimSlotCount) ? ResolvedClips[Idx] : nullptr;
        }

        const UAnimSequence* GetClipWithFallback(const ECharacterAnimSlot Primary, const ECharacterAnimSlot FallbackA,
            const ECharacterAnimSlot FallbackB = ECharacterAnimSlot::Idle) const
        {
            if (const UAnimSequence* P = GetClip(Primary)) return P;
            if (const UAnimSequence* A = GetClip(FallbackA)) return A;
            return GetClip(FallbackB);
        }

        static float GetTransitionDuration(const EHumanoidGraphState From, const EHumanoidGraphState To)
        {
            if (To == EHumanoidGraphState::Jump) return 0.14f;
            if (To == EHumanoidGraphState::Land) return 0.12f;
            if (From == EHumanoidGraphState::Land) return 0.15f;
            if (To == EHumanoidGraphState::Fall) return 0.24f;
            if (From == EHumanoidGraphState::Fall && To == EHumanoidGraphState::Ragdoll) return 1.15f;
            if (To == EHumanoidGraphState::Ragdoll) return 0.55f;
            if (From == EHumanoidGraphState::Ragdoll && To == EHumanoidGraphState::GetUp) return 0.0f;
            if (From == EHumanoidGraphState::GetUp) return 0.45f;
            if (From == EHumanoidGraphState::Ragdoll || To == EHumanoidGraphState::GetUp) return 0.36f;
            if (To == EHumanoidGraphState::Swim) return 0.48f;
            if (From == EHumanoidGraphState::Swim) return 0.42f;
            if (To == EHumanoidGraphState::Dive || To == EHumanoidGraphState::Fly) return 0.32f;
            if (From == EHumanoidGraphState::Fly) return 0.30f;
            return 0.26f;
        }

        virtual void DispatchSequenceNotifiesGT(UAnimInstance* Inst, USkeletalMeshComponent* MeshComp,
            UAnimSequence* Seq, const float PrevTime, const float CurrTime, const bool bLooping) const override
        {
            if (!IsValid(Inst) || !IsValid(MeshComp) || !IsValid(Seq) || Seq->Notifies.IsEmpty())
            {
                return;
            }
            const float Length = Seq->GetPlayLength();
            if (Length <= KINDA_SMALL_NUMBER || FMath::IsNearlyEqual(PrevTime, CurrTime))
            {
                return;
            }
            UCharacterAnimInstance* CharInst = Cast<UCharacterAnimInstance>(Inst);
            const bool bWrapped = bLooping && (CurrTime < PrevTime);
            for (const FAnimNotifyEvent& Event : Seq->Notifies)
            {
                const float TriggerTime = Event.GetTriggerTime();
                const bool bCrossed = bWrapped
                    ? ((TriggerTime > PrevTime && TriggerTime <= Length) || (TriggerTime >= 0.0f && TriggerTime <= CurrTime))
                    : (TriggerTime > PrevTime && TriggerTime <= CurrTime);
                if (!bCrossed) continue;

                if (IsValid(Event.Notify))
                {
                    const FAnimNotifyEventReference EventRef(&Event, Seq);
                    Event.Notify->Notify(MeshComp, Seq, EventRef);
                }
                else if (CharInst && Event.NotifyName == FName(TEXT("FootstepLeft")))
                {
                    CharInst->AnimNotify_FootstepLeft();
                }
                else if (CharInst && Event.NotifyName == FName(TEXT("FootstepRight")))
                {
                    CharInst->AnimNotify_FootstepRight();
                }
            }
        }

        void AdvanceHumanoidGraphGT(UCharacterAnimInstance* CharInst, USkeletalMeshComponent* MeshComp, const float Dt, const float RecoveryPoseWeight)
        {
            bHasAnyNativeClip = false;
            for (int32 i = 0; i < GAnimSlotCount; ++i)
            {
                UAnimSequence* Seq = CharInst->GetActiveSlotSequence(static_cast<ECharacterAnimSlot>(i));
                ResolvedClips[i] = IsValid(Seq) ? Seq : nullptr;
                bHasAnyNativeClip = bHasAnyNativeClip || (ResolvedClips[i] != nullptr);
            }
            bRunHumanoidGraph = CharInst->bUseNativeAnimationGraph && bHasAnyNativeClip;
            if (!bRunHumanoidGraph)
            {
                return;
            }

            const UCharacterMovementComponent* MoveComp = CachedMovementComponent.Get();
            const FVector GravityUp = IsValid(MoveComp) ? -MoveComp->GetGravityDirection() : FVector::UpVector;

            Graph.Speed = CharInst->Speed;
            Graph.MoveSpeed = CharInst->MoveSpeed;
            Graph.UpSpeed = CharInst->UpSpeed;
            Graph.RotationSpeed = CharInst->RotationSpeed;
            Graph.YawAngularVelocityDeg = FMath::Clamp(CharInst->GetYawAngularVelocity(), -540.0f, 540.0f);
            Graph.MoveDirectionAngle = CharInst->MoveDirectionAngle;
            Graph.TurnInPlaceDirection = CharInst->TurnInPlaceDirection;
            Graph.TurnInPlaceWeight = CharInst->TurnInPlaceWeight;
            Graph.IsLieOnBack = CharInst->IsLieOnBack;
            Graph.VerticalVel = static_cast<float>(FVector::DotProduct(CharInst->Velocity, GravityUp));
            Graph.bShouldMove = CharInst->bShouldMove;
            Graph.bIsGazeLocked = CharInst->bIsGazeLocked;
            Graph.bIsTurningInPlace = CharInst->bIsTurningInPlace;
            Graph.bIsFlying = CharInst->bIsFlying;
            Graph.bIsSwimming = CharInst->bIsSwimming;
            Graph.bIsSwimmingSurface = CharInst->bIsSwimmingSurface;
            Graph.bIsFalling = CharInst->bIsFalling;
            Graph.bIsGrounded = CharInst->bIsGrounded;
            Graph.bIsCrouch = CharInst->bIsCrouch;
            Graph.bIsDiving = CharInst->bIsDiving;
            Graph.bIsRagdoll = CharInst->bIsRagdoll;
            Graph.PunchTriggerSerial = CharInst->GetPunchTriggerSerial();
            Graph.bIsGettingUp = CharInst->bIsGettingUp;
            if (IsValid(MoveComp))
            {
                // Anchor walk/run thresholds to authored movement speeds (GroundWalkSpeed = 200, GroundSprintSpeed = 533.3).
                Graph.WalkSpeedRef = 200.0f;
                Graph.RunSpeedRef = FMath::Max(533.3f, MoveComp->MaxWalkSpeed);
                Graph.CrouchSpeedRef = FMath::Max(MoveComp->MaxWalkSpeedCrouched, 100.0f);
                // Anchor swimming thresholds to fixed normal/sprint speeds (210 / 420 cm/s)
                // instead of per-mode MaxSwimSpeed so stroke rate scales visibly with actual speed.
                Graph.SwimSpeedRef = 210.0f;
                Graph.SwimSprintSpeedRef = FMath::Max(420.0f, MoveComp->MaxSwimSpeed);
                // Always anchor flying pose blend ceiling to fast-fly (sprint) max speed, never per-mode MaxFlySpeed.
                Graph.FlySpeedRef = FMath::Max(CharacterConstants::FlyingSprintMaxSpeed, MoveComp->MaxFlySpeed);
            }

            // Smooth locomotion speed for continuous Idle <-> Walk <-> Run and CrouchIdle <-> CrouchWalk blending.
            const float TargetLocoSpeed = (Graph.bIsGrounded && !Graph.bIsRagdoll && !Graph.bIsGettingUp) ? Graph.Speed : 0.0f;
            const float SpeedInterpRate = (TargetLocoSpeed > SmoothedSpeed) ? 8.5f : 6.5f;
            SmoothedSpeed = FMath::FInterpTo(SmoothedSpeed, TargetLocoSpeed, Dt, SpeedInterpRate);
            if (SmoothedSpeed < 0.5f && TargetLocoSpeed < 0.5f)
            {
                SmoothedSpeed = 0.0f;
            }

            // Smooth planar (horizontal) flying speed for continuous FlyIdle (0) <-> FlyForward (FlyingSprintMaxSpeed)
            // blending; pure vertical ascent/descent has Graph.Speed == 0 so FlyIdle is preserved.
            const float TargetFlySpeed = (Graph.bIsFlying && !Graph.bIsRagdoll && !Graph.bIsGettingUp) ? Graph.Speed : 0.0f;
            const float FlyInterpRate = (TargetFlySpeed > SmoothedFlySpeed) ? 6.5f : 5.5f;
            SmoothedFlySpeed = FMath::FInterpTo(SmoothedFlySpeed, TargetFlySpeed, Dt, FlyInterpRate);
            if (SmoothedFlySpeed < 0.5f && TargetFlySpeed < 0.5f)
            {
                SmoothedFlySpeed = 0.0f;
            }

            // Smooth Forward <-> Backward blend weight (0 = Forward, 1 = Backward).
            // All gaze-locked lateral and diagonal travel is driven by Forward/Backward clips paired with
            // smooth lower-body travel yaw rotation and aim-locked upper body.
            if (Graph.bIsGazeLocked && Graph.Speed > 3.0f)
            {
                const float TargetFwd = FMath::Cos(FMath::DegreesToRadians(Graph.MoveDirectionAngle));
                const float TargetBackward = (TargetFwd < -0.20f) ? 1.0f : 0.0f;
                if (SmoothedSpeed < 4.0f)
                {
                    SmoothedBackwardWeight = TargetBackward;
                }
                else
                {
                    SmoothedBackwardWeight = FMath::FInterpTo(SmoothedBackwardWeight, TargetBackward, Dt, 6.5f);
                    if (SmoothedBackwardWeight < 0.002f && TargetBackward <= 0.0f)
                    {
                        SmoothedBackwardWeight = 0.0f;
                    }
                    else if (SmoothedBackwardWeight > 0.998f && TargetBackward >= 1.0f)
                    {
                        SmoothedBackwardWeight = 1.0f;
                    }
                }
            }
            else if (!Graph.bIsGazeLocked)
            {
                SmoothedBackwardWeight = 0.0f;
            }

            // Capture smoothed upper-body lean, travel lower-body yaw, waist aim, and upper-body aim parameters.
            SmoothedTurnLeanDeg = CharInst->TurnLeanAngle;
            SmoothedLowerBodyTravelYawDeg = CharInst->LowerBodyTravelYawDeg;
            SmoothedWaistAimAlpha = CharInst->WaistAimAlpha;
            SmoothedUpperBodyAimAlpha = CharInst->UpperBodyAimAlpha;
            SmoothedAimYawDeg = CharInst->AimYawOffsetDeg;
            SmoothedAimPitchDeg = CharInst->AimPitchOffsetDeg;
            bWeaponAimActive = CharInst->bIsAiming && CharInst->bHasWeaponIK && CharInst->bEquippedWeaponRequiresAim;
            bWeaponHoldHasLeftIK = CharInst->bHasWeaponIK && CharInst->bWeaponHasLeftHandIK;
            WeaponHoldTransformLocal = CharInst->WeaponHoldTransformLocal;
            WeaponLeftHandIKLocal = CharInst->WeaponLeftHandIKLocal;

            const bool bCanHoldWeapon = CharInst->bHasWeaponIK
                && !Graph.bIsRagdoll && !Graph.bIsGettingUp && !Graph.bIsSwimming
                && !Graph.bIsDiving && !bPunchActive;
            const float TargetWeaponHold = bCanHoldWeapon ? 1.0f : 0.0f;
            if (!bCanHoldWeapon && Graph.bIsRagdoll)
            {
                SmoothedWeaponHoldAlpha = 0.0f;
            }
            else
            {
                SmoothedWeaponHoldAlpha = FMath::FInterpTo(
                    SmoothedWeaponHoldAlpha, TargetWeaponHold, Dt,
                    (TargetWeaponHold > SmoothedWeaponHoldAlpha) ? 10.0f : 16.0f);
                if (SmoothedWeaponHoldAlpha < 0.002f && TargetWeaponHold <= 0.0f) SmoothedWeaponHoldAlpha = 0.0f;
            }

            const float TargetWeaponAimBlend = (bCanHoldWeapon && CharInst->bIsAiming) ? 1.0f : 0.0f;
            SmoothedWeaponAimBlendAlpha = FMath::FInterpTo(
                SmoothedWeaponAimBlendAlpha, TargetWeaponAimBlend, Dt,
                (TargetWeaponAimBlend > SmoothedWeaponAimBlendAlpha) ? 7.5f : 6.0f);
            if (SmoothedWeaponAimBlendAlpha < 0.002f && TargetWeaponAimBlend <= 0.0f) SmoothedWeaponAimBlendAlpha = 0.0f;

            const float TargetWeaponHipFire = (bCanHoldWeapon && !CharInst->bIsAiming && CharInst->bWeaponRecentlyFired) ? 1.0f : 0.0f;
            SmoothedWeaponHipFireAlpha = FMath::FInterpTo(
                SmoothedWeaponHipFireAlpha, TargetWeaponHipFire, Dt,
                (TargetWeaponHipFire > SmoothedWeaponHipFireAlpha) ? 14.0f : 4.5f);
            if (SmoothedWeaponHipFireAlpha < 0.002f && TargetWeaponHipFire <= 0.0f) SmoothedWeaponHipFireAlpha = 0.0f;

            const float TargetTriggerPull = bCanHoldWeapon ? CharInst->WeaponTriggerPullTarget : 0.0f;
            SmoothedWeaponTriggerPullAlpha = FMath::FInterpTo(
                SmoothedWeaponTriggerPullAlpha, TargetTriggerPull, Dt,
                (TargetTriggerPull > SmoothedWeaponTriggerPullAlpha) ? 18.0f : 8.0f);

            const float TargetSwimTurn = Graph.bIsSwimming
                ? FMath::SmoothStep(30.0f, 165.0f, FMath::Abs(Graph.YawAngularVelocityDeg))
                : 0.0f;
            SmoothedSwimTurnAlpha = FMath::FInterpTo(
                SmoothedSwimTurnAlpha, TargetSwimTurn, Dt,
                (TargetSwimTurn > SmoothedSwimTurnAlpha) ? 6.5f : 3.8f);

            const float TargetSwimTurnSigned = Graph.bIsSwimming
                ? FMath::Clamp(Graph.YawAngularVelocityDeg / 140.0f, -1.0f, 1.0f)
                : 0.0f;
            SmoothedSwimTurnSigned = FMath::FInterpTo(
                SmoothedSwimTurnSigned, TargetSwimTurnSigned, Dt,
                (FMath::Abs(TargetSwimTurnSigned) > FMath::Abs(SmoothedSwimTurnSigned)) ? 7.0f : 4.5f);
            if (FMath::Abs(SmoothedSwimTurnSigned) < 0.002f && TargetSwimTurnSigned == 0.0f)
            {
                SmoothedSwimTurnSigned = 0.0f;
            }

            // Determine desired high-level state. Idle/Walk/Run share GroundLocomotion for continuous speed blending.
            EHumanoidGraphState Desired = EHumanoidGraphState::GroundLocomotion;
            if (Graph.bIsGettingUp)
            {
                Desired = EHumanoidGraphState::GetUp;
            }
            else if (Graph.bIsRagdoll)
            {
                Desired = EHumanoidGraphState::Ragdoll;
            }
            else if (Graph.bIsDiving)
            {
                Desired = EHumanoidGraphState::Dive;
            }
            else if (Graph.bIsSwimming)
            {
                Desired = EHumanoidGraphState::Swim;
            }
            else if (Graph.bIsFlying)
            {
                Desired = EHumanoidGraphState::Fly;
            }
            else if (Graph.bIsFalling)
            {
                const UAnimSequence* JumpClip = GetClip(ECharacterAnimSlot::Jump);
                const float JumpLen = JumpClip ? FMath::Max(JumpClip->GetPlayLength(), 0.15f) : 0.0f;
                if (CurrentState == EHumanoidGraphState::Jump)
                {
                    const bool bJumpFinished = (JumpLen <= 0.0f) || (StateTime >= JumpLen * 0.88f) || (Graph.VerticalVel <= -40.0f);
                    Desired = bJumpFinished ? EHumanoidGraphState::Fall : EHumanoidGraphState::Jump;
                }
                else if (bWasGroundedLastFrame && Graph.VerticalVel > 60.0f && JumpClip != nullptr)
                {
                    Desired = EHumanoidGraphState::Jump;
                }
                else
                {
                    Desired = EHumanoidGraphState::Fall;
                }
            }
            else if (Graph.bIsGrounded)
            {
                const UAnimSequence* LandClip = GetClip(ECharacterAnimSlot::Land);
                const float LandLen = LandClip ? FMath::Clamp(LandClip->GetPlayLength(), 0.16f, 0.45f) : 0.0f;
                if (CurrentState == EHumanoidGraphState::Land)
                {
                    const bool bLandFinished = (LandLen <= 0.0f) || (StateTime >= LandLen) || (Graph.bShouldMove && StateTime >= 0.13f);
                    Desired = bLandFinished
                        ? (Graph.bIsCrouch ? EHumanoidGraphState::CrouchLocomotion : EHumanoidGraphState::GroundLocomotion)
                        : EHumanoidGraphState::Land;
                }
                else if (bWasAirborneLastFrame && LandClip != nullptr)
                {
                    Desired = EHumanoidGraphState::Land;
                }
                else
                {
                    Desired = Graph.bIsCrouch ? EHumanoidGraphState::CrouchLocomotion : EHumanoidGraphState::GroundLocomotion;
                }
            }

            bWasGroundedLastFrame = Graph.bIsGrounded;
            bWasAirborneLastFrame = Graph.bIsFalling;

            if (Desired != CurrentState)
            {
                PreviousState = CurrentState;
                PrevStateTime = StateTime;
                CurrentState = Desired;
                StateTime = 0.0f;
                TransitionDuration = GetTransitionDuration(PreviousState, CurrentState);
                TransitionAlpha = (TransitionDuration <= KINDA_SMALL_NUMBER) ? 1.0f : 0.0f;
            }

            // Advance timers and phase-synchronized locomotion cycles.
            // Sync land Ragdoll -> GetUp playback rate with the ragdoll deactivation window (MaxRagdollWeight = 3.0s)
            // so prone and supine get-up motions finish right before deactivation.
            const float PrevStateTimeCopy = StateTime;
            if (CurrentState == EHumanoidGraphState::GetUp && !Graph.bIsSwimming)
            {
                const UAnimSequence* GetUpClip = (Graph.IsLieOnBack >= 0.5f)
                    ? GetClipWithFallback(ECharacterAnimSlot::GetUpBack, ECharacterAnimSlot::GetUpFront)
                    : GetClipWithFallback(ECharacterAnimSlot::GetUpFront, ECharacterAnimSlot::GetUpBack);
                const float ClipLen = GetUpClip ? FMath::Max(GetUpClip->GetPlayLength(), 0.5f) : 2.35f;
                const float TargetRate = FMath::Clamp(ClipLen / 2.35f, 1.0f, 1.85f);
                const float EaseFactor = (RecoveryPoseWeight > 0.01f)
                    ? FMath::Lerp(1.0f, 0.65f, FMath::SmoothStep(0.0f, 1.0f, RecoveryPoseWeight))
                    : 1.0f;
                StateTime += Dt * TargetRate * EaseFactor;
            }
            else
            {
                StateTime += Dt;
            }
            PrevStateTime += Dt;
            if (TransitionAlpha < 1.0f)
            {
                TransitionAlpha = FMath::Min(1.0f, TransitionAlpha + (TransitionDuration > KINDA_SMALL_NUMBER ? Dt / TransitionDuration : 1.0f));
            }

            const float PrevLocoPhase = LocomotionCyclePhase;
            if ((CurrentState == EHumanoidGraphState::GroundLocomotion || PreviousState == EHumanoidGraphState::GroundLocomotion)
                && SmoothedSpeed > 3.0f)
            {
                const float RunAlpha = FMath::SmoothStep(Graph.WalkSpeedRef, Graph.RunSpeedRef, SmoothedSpeed);
                const UAnimSequence* WalkRef = GetClipWithFallback(ECharacterAnimSlot::WalkForward, ECharacterAnimSlot::RunForward);
                const UAnimSequence* RunRef = GetClipWithFallback(ECharacterAnimSlot::RunForward, ECharacterAnimSlot::WalkForward);
                const float WalkLen = WalkRef ? FMath::Max(WalkRef->GetPlayLength(), 0.25f) : 0.9f;
                const float RunLen = RunRef ? FMath::Max(RunRef->GetPlayLength(), 0.25f) : 0.65f;
                const float BlendedLen = FMath::Lerp(WalkLen, RunLen, RunAlpha);
                const float ExpectedSpeed = FMath::Lerp(Graph.WalkSpeedRef, Graph.RunSpeedRef, RunAlpha);
                const float StrideRate = FMath::Clamp(SmoothedSpeed / FMath::Max(ExpectedSpeed, 80.0f), 0.55f, 1.55f);
                LocomotionCyclePhase = FMath::Fmod(LocomotionCyclePhase + (Dt * StrideRate) / BlendedLen, 1.0f);

                const UAnimSequence* NotifyClip = (RunAlpha >= 0.5f) ? RunRef : WalkRef;
                if (CurrentState == EHumanoidGraphState::GroundLocomotion && SmoothedSpeed >= 25.0f && NotifyClip)
                {
                    const float Len = NotifyClip->GetPlayLength();
                    DispatchSequenceNotifiesGT(CharInst, MeshComp, const_cast<UAnimSequence*>(NotifyClip),
                        PrevLocoPhase * Len, LocomotionCyclePhase * Len, true);
                }
            }

            const float PrevCrouchPhase = CrouchCyclePhase;
            if ((CurrentState == EHumanoidGraphState::CrouchLocomotion || PreviousState == EHumanoidGraphState::CrouchLocomotion)
                && SmoothedSpeed > 3.0f)
            {
                const UAnimSequence* CrouchRef = GetClipWithFallback(ECharacterAnimSlot::CrouchWalkForward, ECharacterAnimSlot::WalkForward);
                const float CrouchLen = CrouchRef ? FMath::Max(CrouchRef->GetPlayLength(), 0.25f) : 1.0f;
                const float StrideRate = FMath::Clamp(SmoothedSpeed / FMath::Max(Graph.CrouchSpeedRef, 60.0f), 0.55f, 1.45f);
                CrouchCyclePhase = FMath::Fmod(CrouchCyclePhase + (Dt * StrideRate) / CrouchLen, 1.0f);
                if (CurrentState == EHumanoidGraphState::CrouchLocomotion && SmoothedSpeed >= 18.0f && CrouchRef)
                {
                    const float Len = CrouchRef->GetPlayLength();
                    DispatchSequenceNotifiesGT(CharInst, MeshComp, const_cast<UAnimSequence*>(CrouchRef),
                        PrevCrouchPhase * Len, CrouchCyclePhase * Len, true);
                }
            }

            if (CurrentState == EHumanoidGraphState::Swim || PreviousState == EHumanoidGraphState::Swim)
            {
                const float RawSwimSpeed = Graph.bIsSwimmingSurface
                    ? Graph.Speed
                    : FMath::Max(Graph.Speed, Graph.MoveSpeed);
                // Fluid water inertia: gentle acceleration/deceleration avoids abrupt SwimIdle <-> SwimSurface snaps.
                const float SwimInterpRate = (RawSwimSpeed > SmoothedSwimSpeed) ? 4.2f : 3.4f;
                SmoothedSwimSpeed = FMath::FInterpTo(SmoothedSwimSpeed, RawSwimSpeed, Dt, SwimInterpRate);
                if (SmoothedSwimSpeed < 0.5f && RawSwimSpeed < 0.5f)
                {
                    SmoothedSwimSpeed = 0.0f;
                }
                const float TargetSurfaceAlpha = Graph.bIsSwimmingSurface ? 1.0f : 0.0f;
                SurfaceSwimAlpha = FMath::FInterpTo(SurfaceSwimAlpha, TargetSurfaceAlpha, Dt, 2.8f);
                if (SurfaceSwimAlpha < 0.002f && TargetSurfaceAlpha == 0.0f) SurfaceSwimAlpha = 0.0f;
                else if (SurfaceSwimAlpha > 0.998f && TargetSurfaceAlpha == 1.0f) SurfaceSwimAlpha = 1.0f;

                const float SwimRatio = FMath::Clamp(SmoothedSwimSpeed / FMath::Max(Graph.SwimSpeedRef, 120.0f), 0.0f, 2.2f);
                const float SwimStrokeRate = (SwimRatio <= 1.0f)
                    ? FMath::Lerp(0.18f, 1.0f, SwimRatio)
                    : FMath::Lerp(1.0f, 1.65f, FMath::Clamp(SwimRatio - 1.0f, 0.0f, 1.0f));
                SwimCycleTime = FMath::Fmod(SwimCycleTime + Dt * SwimStrokeRate, 10000.0f);

                // Submerged swimming uses a tighter, natural stroke rate curve so slow swimming does not
                // freeze in slow-motion and fast swimming does not flap excessively fast.
                const float SubRatio = FMath::Clamp(SmoothedSwimSpeed / FMath::Max(Graph.SwimSprintSpeedRef, 240.0f), 0.0f, 1.25f);
                const float SubStrokeRate = FMath::Lerp(0.78f, 1.22f, FMath::SmoothStep(0.0f, 1.0f, SubRatio));
                SubmergedSwimCycleTime = FMath::Fmod(SubmergedSwimCycleTime + Dt * SubStrokeRate, 10000.0f);

                // Aim-mode 4-way swim directional blend weights (Forward / Backward / Left / Right).
                const float SwimMoveActive = FMath::SmoothStep(8.0f, 65.0f, SmoothedSwimSpeed);
                const float AbsDirDeg = FMath::Abs(Graph.MoveDirectionAngle);
                const float TargetSwimAimBack = Graph.bIsGazeLocked
                    ? (FMath::SmoothStep(105.0f, 155.0f, AbsDirDeg) * SwimMoveActive)
                    : 0.0f;
                const float TargetSwimAimStrafe = Graph.bIsGazeLocked
                    ? (FMath::Sin(FMath::DegreesToRadians(FMath::Clamp(AbsDirDeg, 0.0f, 180.0f))) * SwimMoveActive)
                    : 0.0f;
                SmoothedSwimAimBackAlpha = FMath::FInterpTo(SmoothedSwimAimBackAlpha, TargetSwimAimBack, Dt, 6.0f);
                SmoothedSwimAimStrafeAlpha = FMath::FInterpTo(SmoothedSwimAimStrafeAlpha, TargetSwimAimStrafe, Dt, 6.0f);
            }
            else
            {
                SmoothedSwimSpeed = 0.0f;
                SwimCycleTime = 0.0f;
                SubmergedSwimCycleTime = 0.0f;
                SmoothedSwimAimBackAlpha = 0.0f;
                SmoothedSwimAimStrafeAlpha = 0.0f;
                SurfaceSwimAlpha = Graph.bIsSwimmingSurface ? 1.0f : 0.0f;
            }

            const float AbsYawRateDeg = FMath::Abs(Graph.YawAngularVelocityDeg);
            // Continuous turn sharpness (0 = gentle curve, 1 = sharp pivot >= 360 deg/s).
            const float TurnSharpness = FMath::SmoothStep(35.0f, 360.0f, AbsYawRateDeg);
            float TargetTurnLeft = 0.0f;
            float TargetTurnRight = 0.0f;
            float TargetSignedTurn = 0.0f;
            if (!Graph.bIsRagdoll && !Graph.bIsGettingUp
                && (CurrentState == EHumanoidGraphState::GroundLocomotion
                    || CurrentState == EHumanoidGraphState::CrouchLocomotion))
            {
                const bool bIsCrouchState = (CurrentState == EHumanoidGraphState::CrouchLocomotion);
                const float MoveBlend = bIsCrouchState
                    ? FMath::SmoothStep(4.0f, Graph.CrouchSpeedRef, SmoothedSpeed)
                    : FMath::SmoothStep(4.0f, Graph.WalkSpeedRef, SmoothedSpeed);
                const float RunBlend = bIsCrouchState
                    ? 0.0f
                    : FMath::SmoothStep(Graph.WalkSpeedRef, Graph.RunSpeedRef, SmoothedSpeed);

                // Continuous crossfade between stationary turn-in-place and moving curve/pivot turn.
                const float MaxStationary = bIsCrouchState ? 0.50f : 0.85f;
                const float StationaryWeight = Graph.TurnInPlaceWeight * MaxStationary * (1.0f - MoveBlend);
                if (StationaryWeight > 0.001f)
                {
                    if (Graph.TurnInPlaceDirection < 0.0f)
                    {
                        TargetTurnLeft += StationaryWeight;
                    }
                    else if (Graph.TurnInPlaceDirection > 0.0f)
                    {
                        TargetTurnRight += StationaryWeight;
                    }
                    TargetSignedTurn += Graph.TurnInPlaceDirection * Graph.TurnInPlaceWeight * (1.0f - MoveBlend);
                }

                // Balance rotation against linear locomotion speed: slower movement blends deeper
                // into the turn clip, while fast running preserves stride dominance and pairs it
                // with banking lean and subtle torso anticipation.
                const float MaxMoving = bIsCrouchState
                    ? FMath::Lerp(0.24f, 0.36f, TurnSharpness)
                    : FMath::Lerp(
                        FMath::Lerp(0.24f, 0.44f, TurnSharpness),
                        FMath::Lerp(0.16f, 0.30f, TurnSharpness),
                        RunBlend);
                const float MovingTurnAlpha = FMath::SmoothStep(35.0f, 320.0f, AbsYawRateDeg);
                const float MovingWeight = MovingTurnAlpha * MaxMoving * MoveBlend;
                if (MovingWeight > 0.001f)
                {
                    const float TurnDirSign = (Graph.YawAngularVelocityDeg < 0.0f) ? -1.0f : 1.0f;
                    if (TurnDirSign < 0.0f)
                    {
                        TargetTurnLeft += MovingWeight;
                    }
                    else
                    {
                        TargetTurnRight += MovingWeight;
                    }
                    // Subtle athletic torso lead & pelvis lag proportional to turn sharpness while moving
                    // (disabled during gaze-locked aiming so weapon aim never drifts).
                    if (!Graph.bIsGazeLocked)
                    {
                        TargetSignedTurn += TurnDirSign * MovingTurnAlpha * FMath::Lerp(0.20f, 0.42f, TurnSharpness) * MoveBlend;
                    }
                }

                const float MaxTurnCap = bIsCrouchState ? 0.54f : 0.88f;
                TargetTurnLeft = FMath::Clamp(TargetTurnLeft, 0.0f, MaxTurnCap);
                TargetTurnRight = FMath::Clamp(TargetTurnRight, 0.0f, MaxTurnCap);
                TargetSignedTurn = FMath::Clamp(TargetSignedTurn, -1.0f, 1.0f);
            }

            const float RiseRate = FMath::Lerp(5.0f, 7.5f, TurnSharpness);
            const float LeftRate = (TargetTurnLeft > SmoothedTurnLeftWeight)
                ? RiseRate
                : (TargetTurnRight > 0.01f ? 6.5f : 4.5f);
            const float RightRate = (TargetTurnRight > SmoothedTurnRightWeight)
                ? RiseRate
                : (TargetTurnLeft > 0.01f ? 6.5f : 4.5f);
            SmoothedTurnLeftWeight = FMath::FInterpTo(SmoothedTurnLeftWeight, TargetTurnLeft, Dt, LeftRate);
            SmoothedTurnRightWeight = FMath::FInterpTo(SmoothedTurnRightWeight, TargetTurnRight, Dt, RightRate);
            if (SmoothedTurnLeftWeight < 0.002f && TargetTurnLeft <= 0.0f) SmoothedTurnLeftWeight = 0.0f;
            if (SmoothedTurnRightWeight < 0.002f && TargetTurnRight <= 0.0f) SmoothedTurnRightWeight = 0.0f;

            const float SignedRate = (FMath::Abs(TargetSignedTurn) > FMath::Abs(SmoothedTurnSignedWeight))
                ? FMath::Lerp(5.5f, 7.5f, TurnSharpness)
                : 5.0f;
            SmoothedTurnSignedWeight = FMath::FInterpTo(SmoothedTurnSignedWeight, TargetSignedTurn, Dt, SignedRate);
            if (FMath::Abs(SmoothedTurnSignedWeight) < 0.002f && FMath::Abs(TargetSignedTurn) <= 0.0f)
            {
                SmoothedTurnSignedWeight = 0.0f;
            }

            const float TurnRate = FMath::Clamp(0.70f + (AbsYawRateDeg / 260.0f) * 0.70f, 0.70f, 1.80f);
            if (SmoothedTurnLeftWeight > 0.002f)
            {
                TurnLeftCycleTime = FMath::Fmod(TurnLeftCycleTime + Dt * TurnRate, 100.0f);
            }
            else
            {
                TurnLeftCycleTime = 0.0f;
            }
            if (SmoothedTurnRightWeight > 0.002f)
            {
                TurnRightCycleTime = FMath::Fmod(TurnRightCycleTime + Dt * TurnRate, 100.0f);
            }
            else
            {
                TurnRightCycleTime = 0.0f;
            }

            if (CurrentState == EHumanoidGraphState::Land)
            {
                if (const UAnimSequence* LandClip = GetClip(ECharacterAnimSlot::Land))
                {
                    DispatchSequenceNotifiesGT(CharInst, MeshComp, const_cast<UAnimSequence*>(LandClip),
                        PrevStateTimeCopy, StateTime, false);
                }
            }

            // Upper-body punch overlay state machine (runs independently of lower-body locomotion).
            if (Graph.bIsRagdoll || Graph.bIsGettingUp || Graph.bIsDiving)
            {
                bPunchActive = false;
                PunchTime = 0.0f;
                PunchDuration = 0.0f;
                PunchBlendAlpha = 0.0f;
                LastConsumedPunchSerial = Graph.PunchTriggerSerial;
            }
            else
            {
                const UAnimSequence* PunchClip = GetClip(ECharacterAnimSlot::Punch);
                if (Graph.PunchTriggerSerial != LastConsumedPunchSerial)
                {
                    LastConsumedPunchSerial = Graph.PunchTriggerSerial;
                    const bool bCanRetrigger = !bPunchActive || (PunchDuration > 0.0f && PunchTime >= PunchDuration * 0.65f);
                    if (PunchClip && bCanRetrigger)
                    {
                        bPunchActive = true;
                        PunchTime = 0.0f;
                        PunchDuration = FMath::Max(PunchClip->GetPlayLength(), 0.15f);
                    }
                }

                if (bPunchActive)
                {
                    if (!PunchClip || PunchDuration <= KINDA_SMALL_NUMBER)
                    {
                        bPunchActive = false;
                        PunchTime = 0.0f;
                        PunchDuration = 0.0f;
                        PunchBlendAlpha = 0.0f;
                    }
                    else
                    {
                        const float PrevPunchTime = PunchTime;
                        PunchTime += Dt;
                        DispatchSequenceNotifiesGT(CharInst, MeshComp, const_cast<UAnimSequence*>(PunchClip),
                            PrevPunchTime, FMath::Min(PunchTime, PunchDuration), false);

                        if (PunchTime >= PunchDuration)
                        {
                            bPunchActive = false;
                            PunchTime = 0.0f;
                            PunchDuration = 0.0f;
                            PunchBlendAlpha = 0.0f;
                        }
                        else
                        {
                            const float BlendInDur = FMath::Min(0.08f, PunchDuration * 0.20f);
                            const float BlendOutDur = FMath::Min(0.14f, PunchDuration * 0.30f);
                            const float InAlpha = (BlendInDur > KINDA_SMALL_NUMBER)
                                ? FMath::SmoothStep(0.0f, BlendInDur, PunchTime)
                                : 1.0f;
                            const float OutAlpha = (BlendOutDur > KINDA_SMALL_NUMBER)
                                ? FMath::SmoothStep(0.0f, BlendOutDur, PunchDuration - PunchTime)
                                : 1.0f;
                            PunchBlendAlpha = FMath::Clamp(FMath::Min(InAlpha, OutAlpha), 0.0f, 1.0f);
                        }
                    }
                }
                else
                {
                    PunchBlendAlpha = 0.0f;
                }
            }
        }

        // Evaluates Forward/Backward locomotion with foot-lift phase synchronization.
        // Lateral and diagonal gaze-locked travel uses Forward/Backward clips with procedural lower-body
        // travel yaw rotation and upper-body aim lock in ApplyProceduralUpperBodyLean.
        void EvaluateForwardBackwardPose(const ECharacterAnimSlot FwdSlot, const ECharacterAnimSlot BackSlot,
            const ECharacterAnimSlot FallbackPrimary, const ECharacterAnimSlot FallbackSecondary,
            const float NormalizedPhase, FPoseContext& OutPose)
        {
            const UAnimSequence* FwdClip = GetClipWithFallback(FwdSlot, FallbackPrimary, FallbackSecondary);
            const float FwdPhase = WrapUnitPhase(NormalizedPhase + GetSlotPhaseOffset(FwdSlot));
            if (!Graph.bIsGazeLocked || SmoothedBackwardWeight <= 0.005f)
            {
                EvaluateNormalizedSequencePose(FwdClip, FwdPhase, OutPose);
                return;
            }

            const UAnimSequence* BackClip = GetClipWithFallback(BackSlot, FwdSlot, FallbackSecondary);
            const float BackPhase = WrapUnitPhase(NormalizedPhase + GetSlotPhaseOffset(BackSlot));
            if (SmoothedBackwardWeight >= 0.995f || BackClip == FwdClip)
            {
                EvaluateNormalizedSequencePose(BackClip, BackPhase, OutPose);
                return;
            }

            EvaluateNormalizedSequencePose(FwdClip, FwdPhase, OutPose);
            FPoseContext BackPose(this);
            EvaluateNormalizedSequencePose(BackClip, BackPhase, BackPose);
            BlendPoseInto(OutPose, BackPose, SmoothedBackwardWeight);
        }

        void BlendSmoothedTurnOverlay(
            FPoseContext& OutPose,
            const float MaxCap,
            const float CycleScale,
            const ECharacterAnimSlot FallbackStepSlot,
            const float FallbackCycleScale,
            const float FallbackMaxWeight)
        {
            const float LeftWeight = FMath::Clamp(SmoothedTurnLeftWeight, 0.0f, MaxCap);
            const float RightWeight = FMath::Clamp(SmoothedTurnRightWeight, 0.0f, MaxCap);
            if (LeftWeight <= 0.004f && RightWeight <= 0.004f)
            {
                return;
            }

            auto BlendDirection = [&](const ECharacterAnimSlot TurnSlot, const float CycleTime, const float Weight) -> bool
            {
                if (Weight <= 0.004f)
                {
                    return false;
                }
                if (const UAnimSequence* TurnClip = GetClip(TurnSlot))
                {
                    const float TurnLen = FMath::Max(TurnClip->GetPlayLength(), 0.2f);
                    // Apply gentle S-curve easing near 0..MaxCap so enter/exit transitions feel organic.
                    const float Normalized = FMath::Clamp(Weight / FMath::Max(MaxCap, 0.01f), 0.0f, 1.0f);
                    const float EasedWeight = FMath::SmoothStep(0.0f, 1.0f, Normalized) * MaxCap;
                    FPoseContext TurnPose(this);
                    EvaluateSequencePose(TurnClip, FMath::Fmod(CycleTime * CycleScale, TurnLen), true, TurnPose);
                    BlendPoseInto(OutPose, TurnPose, EasedWeight);
                    return true;
                }
                return false;
            };

            const bool bAppliedLeft = BlendDirection(ECharacterAnimSlot::TurnLeft, TurnLeftCycleTime, LeftWeight);
            const bool bAppliedRight = BlendDirection(ECharacterAnimSlot::TurnRight, TurnRightCycleTime, RightWeight);

            if (!bAppliedLeft && !bAppliedRight)
            {
                const float CombinedWeight = FMath::Max(LeftWeight, RightWeight);
                const float ActiveCycleTime = (LeftWeight >= RightWeight) ? TurnLeftCycleTime : TurnRightCycleTime;
                if (const UAnimSequence* StepClip = GetClipWithFallback(FallbackStepSlot, ECharacterAnimSlot::WalkForward))
                {
                    const float StepLen = FMath::Max(StepClip->GetPlayLength(), 0.2f);
                    const float Normalized = FMath::Clamp(CombinedWeight / FMath::Max(MaxCap, 0.01f), 0.0f, 1.0f);
                    const float FallbackWeight = FMath::SmoothStep(0.0f, 1.0f, Normalized) * FallbackMaxWeight;
                    FPoseContext StepPose(this);
                    EvaluateSequencePose(StepClip, FMath::Fmod(ActiveCycleTime * FallbackCycleScale, StepLen), true, StepPose);
                    BlendPoseInto(OutPose, StepPose, FallbackWeight);
                }
            }
        }

        void EvaluateStatePose(const EHumanoidGraphState State, const float TimeSec, FPoseContext& OutPose)
        {
            switch (State)
            {
            case EHumanoidGraphState::GroundLocomotion:
            {
                const float WalkBlend = FMath::SmoothStep(4.0f, Graph.WalkSpeedRef, SmoothedSpeed);
                const float RunBlend = FMath::SmoothStep(Graph.WalkSpeedRef, Graph.RunSpeedRef, SmoothedSpeed);

                if (WalkBlend <= 0.01f)
                {
                    EvaluateSequencePose(GetClip(ECharacterAnimSlot::Idle), TimeSec, true, OutPose);
                }
                else if (WalkBlend < 0.99f)
                {
                    EvaluateSequencePose(GetClip(ECharacterAnimSlot::Idle), TimeSec, true, OutPose);
                    FPoseContext WalkPose(this);
                    EvaluateForwardBackwardPose(ECharacterAnimSlot::WalkForward, ECharacterAnimSlot::WalkBackward,
                        ECharacterAnimSlot::WalkForward, ECharacterAnimSlot::Idle, LocomotionCyclePhase, WalkPose);
                    BlendPoseInto(OutPose, WalkPose, WalkBlend);
                }
                else if (RunBlend <= 0.01f)
                {
                    EvaluateForwardBackwardPose(ECharacterAnimSlot::WalkForward, ECharacterAnimSlot::WalkBackward,
                        ECharacterAnimSlot::WalkForward, ECharacterAnimSlot::Idle, LocomotionCyclePhase, OutPose);
                }
                else if (RunBlend >= 0.99f)
                {
                    EvaluateForwardBackwardPose(ECharacterAnimSlot::RunForward, ECharacterAnimSlot::RunBackward,
                        ECharacterAnimSlot::RunForward, ECharacterAnimSlot::WalkForward, LocomotionCyclePhase, OutPose);
                }
                else
                {
                    EvaluateForwardBackwardPose(ECharacterAnimSlot::WalkForward, ECharacterAnimSlot::WalkBackward,
                        ECharacterAnimSlot::WalkForward, ECharacterAnimSlot::Idle, LocomotionCyclePhase, OutPose);
                    FPoseContext RunPose(this);
                    EvaluateForwardBackwardPose(ECharacterAnimSlot::RunForward, ECharacterAnimSlot::RunBackward,
                        ECharacterAnimSlot::RunForward, ECharacterAnimSlot::WalkForward, LocomotionCyclePhase, RunPose);
                    BlendPoseInto(OutPose, RunPose, RunBlend);
                }

                BlendSmoothedTurnOverlay(OutPose, 0.88f, 1.0f, ECharacterAnimSlot::WalkForward, 0.72f, 0.26f);
                break;
            }
            case EHumanoidGraphState::CrouchLocomotion:
            {
                const float CrouchMoveBlend = FMath::SmoothStep(4.0f, Graph.CrouchSpeedRef, SmoothedSpeed);

                if (CrouchMoveBlend <= 0.01f)
                {
                    EvaluateSequencePose(GetClipWithFallback(ECharacterAnimSlot::CrouchIdle, ECharacterAnimSlot::Idle), TimeSec, true, OutPose);
                }
                else if (CrouchMoveBlend >= 0.99f)
                {
                    EvaluateForwardBackwardPose(ECharacterAnimSlot::CrouchWalkForward, ECharacterAnimSlot::CrouchWalkBackward,
                        ECharacterAnimSlot::CrouchWalkForward, ECharacterAnimSlot::CrouchIdle, CrouchCyclePhase, OutPose);
                }
                else
                {
                    EvaluateSequencePose(GetClipWithFallback(ECharacterAnimSlot::CrouchIdle, ECharacterAnimSlot::Idle), TimeSec, true, OutPose);
                    FPoseContext CrouchMovePose(this);
                    EvaluateForwardBackwardPose(ECharacterAnimSlot::CrouchWalkForward, ECharacterAnimSlot::CrouchWalkBackward,
                        ECharacterAnimSlot::CrouchWalkForward, ECharacterAnimSlot::CrouchIdle, CrouchCyclePhase, CrouchMovePose);
                    BlendPoseInto(OutPose, CrouchMovePose, CrouchMoveBlend);
                }

                BlendSmoothedTurnOverlay(OutPose, 0.54f, 0.85f, ECharacterAnimSlot::CrouchWalkForward, 0.65f, 0.24f);
                break;
            }
            case EHumanoidGraphState::Jump:
                EvaluateSequencePose(GetClipWithFallback(ECharacterAnimSlot::Jump, ECharacterAnimSlot::Fall), TimeSec, false, OutPose);
                break;
            case EHumanoidGraphState::Fall:
                EvaluateSequencePose(GetClipWithFallback(ECharacterAnimSlot::Fall, ECharacterAnimSlot::Idle), TimeSec, true, OutPose);
                break;
            case EHumanoidGraphState::Land:
                EvaluateSequencePose(GetClipWithFallback(ECharacterAnimSlot::Land, ECharacterAnimSlot::Idle), TimeSec, false, OutPose);
                break;
            case EHumanoidGraphState::Fly:
            {
                const UAnimSequence* FlyIdleClip = GetClipWithFallback(ECharacterAnimSlot::FlyIdle, ECharacterAnimSlot::Fall);
                const UAnimSequence* FlyFwdClip = GetClipWithFallback(ECharacterAnimSlot::FlyForward, ECharacterAnimSlot::FlyIdle, ECharacterAnimSlot::Fall);
                // Continuous interpolation between stopped/vertical-only (0) and fast-fly max speed (Graph.FlySpeedRef).
                const float FlyAlpha = FMath::Clamp(SmoothedFlySpeed / FMath::Max(Graph.FlySpeedRef, 300.0f), 0.0f, 1.0f);
                if (FlyAlpha <= 0.01f || FlyFwdClip == FlyIdleClip)
                {
                    EvaluateSequencePose(FlyIdleClip, TimeSec, true, OutPose);
                }
                else if (FlyAlpha >= 0.99f)
                {
                    EvaluateSequencePose(FlyFwdClip, TimeSec, true, OutPose);
                }
                else
                {
                    EvaluateSequencePose(FlyIdleClip, TimeSec, true, OutPose);
                    FPoseContext FwdPose(this);
                    EvaluateSequencePose(FlyFwdClip, TimeSec, true, FwdPose);
                    BlendPoseInto(OutPose, FwdPose, FlyAlpha);
                }
                break;
            }
            case EHumanoidGraphState::Swim:
            {
                const UAnimSequence* SwimIdleClip = GetClipWithFallback(ECharacterAnimSlot::SwimIdle, ECharacterAnimSlot::Idle);
                const UAnimSequence* SwimFwdClip = GetClipWithFallback(ECharacterAnimSlot::SwimForward, ECharacterAnimSlot::SwimIdle);
                const UAnimSequence* SwimFastClip = GetClipWithFallback(ECharacterAnimSlot::SwimFast, ECharacterAnimSlot::SwimForward, ECharacterAnimSlot::SwimIdle);
                const UAnimSequence* SwimSurfaceClip = GetClipWithFallback(ECharacterAnimSlot::SwimSurface, ECharacterAnimSlot::SwimForward, ECharacterAnimSlot::SwimIdle);
                const float SwimSpeed = FMath::Max(SmoothedSwimSpeed, 0.0f);
                const float SurfaceSpeedRatio = FMath::Clamp(SwimSpeed / FMath::Max(Graph.SwimSpeedRef, 120.0f), 0.0f, 1.0f);
                const float SubmergedSpeedRatio = FMath::Clamp(SwimSpeed / FMath::Max(Graph.SwimSprintSpeedRef, 240.0f), 0.0f, 1.0f);
                const float SmoothSurface = FMath::SmoothStep(0.0f, 1.0f, FMath::Clamp(SurfaceSwimAlpha, 0.0f, 1.0f));

                // In aim mode, moving backward or strafing blends smoothly toward treading water (SwimIdle)
                // while lower-body travel yaw & upper-body aim lock orient the stroke naturally in all 4 directions.
                const float AimBackDamp = FMath::Lerp(1.0f, 0.18f, FMath::Clamp(SmoothedSwimAimBackAlpha, 0.0f, 1.0f));
                const float AimStrafeDamp = FMath::Lerp(1.0f, 0.56f, FMath::Clamp(SmoothedSwimAimStrafeAlpha, 0.0f, 1.0f));
                const float AimDirectionScale = AimBackDamp * AimStrafeDamp;

                auto EvaluateSurfacePose = [&](FPoseContext& TargetPose)
                {
                    // Weight freestyle strongly by forward movement speed; turning twists/banks the body
                    // instead of suppressing the freestyle stroke.
                    const float MoveBlend = FMath::SmoothStep(0.03f, 0.22f, SurfaceSpeedRatio);
                    const float SpeedFreestyle = FMath::SmoothStep(0.08f, 0.55f, SurfaceSpeedRatio);
                    const float TurnFreestyle = FMath::Lerp(1.0f, 0.86f, FMath::Clamp(SmoothedSwimTurnAlpha, 0.0f, 1.0f));
                    const float FreestyleShare = SpeedFreestyle * TurnFreestyle * AimDirectionScale;

                    if (MoveBlend <= 0.02f)
                    {
                        EvaluateSequencePose(SwimIdleClip, TimeSec, true, TargetPose);
                        return;
                    }

                    FPoseContext ActiveSwimPose(this);
                    if (FreestyleShare <= 0.02f || SwimSurfaceClip == SwimFwdClip)
                    {
                        EvaluateSequencePose(SwimFwdClip, SubmergedSwimCycleTime, true, ActiveSwimPose);
                    }
                    else if (FreestyleShare >= 0.98f)
                    {
                        EvaluateSequencePose(SwimSurfaceClip, SwimCycleTime, true, ActiveSwimPose);
                    }
                    else
                    {
                        EvaluateSequencePose(SwimFwdClip, SubmergedSwimCycleTime, true, ActiveSwimPose);
                        FPoseContext FreestylePose(this);
                        EvaluateSequencePose(SwimSurfaceClip, SwimCycleTime, true, FreestylePose);
                        BlendPoseInto(ActiveSwimPose, FreestylePose, FreestyleShare);
                    }

                    if (MoveBlend >= 0.98f)
                    {
                        TargetPose.Pose.CopyBonesFrom(ActiveSwimPose.Pose);
                        TargetPose.Curve.CopyFrom(ActiveSwimPose.Curve);
                    }
                    else
                    {
                        EvaluateSequencePose(SwimIdleClip, TimeSec, true, TargetPose);
                        BlendPoseInto(TargetPose, ActiveSwimPose, MoveBlend);
                    }
                };

                auto EvaluateSubmergedPose = [&](FPoseContext& TargetPose)
                {
                    const float EffectiveSubRatio = SubmergedSpeedRatio * AimDirectionScale;
                    if (EffectiveSubRatio <= 0.50f)
                    {
                        EvaluateSequencePose(SwimIdleClip, TimeSec, true, TargetPose);
                        if (SwimFwdClip != SwimIdleClip && EffectiveSubRatio > 0.04f)
                        {
                            FPoseContext FwdPose(this);
                            EvaluateSequencePose(SwimFwdClip, SubmergedSwimCycleTime, true, FwdPose);
                            BlendPoseInto(TargetPose, FwdPose, FMath::SmoothStep(0.04f, 0.50f, EffectiveSubRatio));
                        }
                    }
                    else
                    {
                        EvaluateSequencePose(SwimFwdClip, SubmergedSwimCycleTime, true, TargetPose);
                        if (SwimFastClip != SwimFwdClip)
                        {
                            FPoseContext FastPose(this);
                            EvaluateSequencePose(SwimFastClip, SubmergedSwimCycleTime, true, FastPose);
                            BlendPoseInto(TargetPose, FastPose, FMath::SmoothStep(0.50f, 1.0f, EffectiveSubRatio));
                        }
                    }
                };

                if (SmoothSurface >= 0.995f)
                {
                    EvaluateSurfacePose(OutPose);
                }
                else if (SmoothSurface <= 0.005f)
                {
                    EvaluateSubmergedPose(OutPose);
                }
                else
                {
                    EvaluateSubmergedPose(OutPose);
                    FPoseContext SurfacePose(this);
                    EvaluateSurfacePose(SurfacePose);
                    BlendPoseInto(OutPose, SurfacePose, SmoothSurface);
                }

                // Smoothly level out upward ascent pitch as the swimmer transitions into surface freestyle.
                const float PitchAuthority = (Graph.UpSpeed >= 0.0f) ? (1.0f - SmoothSurface) : 1.0f;
                const bool bAllowSwimPitch = PitchAuthority > 0.01f
                    && (FMath::Abs(Graph.UpSpeed) > 0.02f);
                const FCompactPoseBoneIndex RootBoneIdx(0);
                if (bAllowSwimPitch && OutPose.Pose.IsValidIndex(RootBoneIdx))
                {
                    const float ClampedUp = FMath::Clamp(Graph.UpSpeed, -1.0f, 1.0f);
                    const float CurvedUp = FMath::Sign(ClampedUp) * FMath::Pow(FMath::Abs(ClampedUp), 0.72f);
                    const float PitchDeg = CurvedUp * 62.0f * PitchAuthority;
                    // Mesh local forward is +Y and up is +Z, so right axis is +X (FVector::ForwardVector).
                    // Positive rotation around +X pitches +Y nose upward toward +Z.
                    const FQuat SwimPitchQ(FVector::ForwardVector, FMath::DegreesToRadians(PitchDeg));
                    FTransform RootTm = OutPose.Pose[RootBoneIdx];
                    RootTm.SetRotation((SwimPitchQ * RootTm.GetRotation()).GetNormalized());
                    OutPose.Pose[RootBoneIdx] = RootTm;
                }

                // Body twist and bank into turning direction for both freestyle and submerged swimming.
                // In surface freestyle (SmoothSurface -> 1), keep pelvis/root yaw neutral and soften
                // root roll so the kicking legs stay cleanly aligned behind the swimmer's trajectory
                // while the upper torso/spine leads smoothly into the turn.
                if (FMath::Abs(SmoothedSwimTurnSigned) > 0.01f && !Graph.bIsGazeLocked)
                {
                    const float SwimMoveFactor = FMath::Clamp(FMath::Max(SurfaceSpeedRatio, SubmergedSpeedRatio), 0.0f, 1.0f);
                    const float UnderwaterFactor = 1.0f - SmoothSurface;
                    const float RootBankDeg = SmoothedSwimTurnSigned
                        * FMath::Lerp(10.0f, 22.0f, SwimMoveFactor)
                        * FMath::Lerp(1.0f, 0.25f, SmoothSurface);
                    const float RootTwistYawDeg = SmoothedSwimTurnSigned
                        * FMath::Lerp(4.0f, 7.0f, SwimMoveFactor)
                        * UnderwaterFactor;
                    if (OutPose.Pose.IsValidIndex(RootBoneIdx)
                        && (FMath::Abs(RootBankDeg) > 0.05f || FMath::Abs(RootTwistYawDeg) > 0.05f))
                    {
                        // Mesh local forward is +Y (FVector::RightVector) and up is +Z (FVector::UpVector).
                        const FQuat BankQ(FVector::RightVector, FMath::DegreesToRadians(RootBankDeg));
                        const FQuat YawLeadQ(FVector::UpVector, FMath::DegreesToRadians(RootTwistYawDeg));
                        FTransform RootTm = OutPose.Pose[RootBoneIdx];
                        RootTm.SetRotation((YawLeadQ * BankQ * RootTm.GetRotation()).GetNormalized());
                        OutPose.Pose[RootBoneIdx] = RootTm;
                    }
                    if (!SpineLeanBoneIndices.IsEmpty())
                    {
                        const FBoneContainer& Bones = OutPose.Pose.GetBoneContainer();
                        const float TotalSpineTwistDeg = SmoothedSwimTurnSigned * FMath::Lerp(14.0f, 24.0f, SwimMoveFactor);
                        const float TotalSpineBankDeg = SmoothedSwimTurnSigned * FMath::Lerp(6.0f, 14.0f, SwimMoveFactor) * SmoothSurface;
                        const float InvCount = 1.0f / static_cast<float>(SpineLeanBoneIndices.Num());
                        const FQuat SpineTwistQ(FVector::UpVector, FMath::DegreesToRadians(TotalSpineTwistDeg * InvCount));
                        const FQuat SpineBankQ(FVector::RightVector, FMath::DegreesToRadians(TotalSpineBankDeg * InvCount));
                        const FQuat CombinedSpineQ = (SpineTwistQ * SpineBankQ).GetNormalized();
                        for (const int32 MeshBoneIdx : SpineLeanBoneIndices)
                        {
                            const FCompactPoseBoneIndex CompactIdx = Bones.GetCompactPoseIndexFromSkeletonPoseIndex(FSkeletonPoseBoneIndex(MeshBoneIdx));
                            if (OutPose.Pose.IsValidIndex(CompactIdx))
                            {
                                FTransform SpineTm = OutPose.Pose[CompactIdx];
                                SpineTm.SetRotation((CombinedSpineQ * SpineTm.GetRotation()).GetNormalized());
                                OutPose.Pose[CompactIdx] = SpineTm;
                            }
                        }
                    }
                }
                break;
            }
            case EHumanoidGraphState::Dive:
                EvaluateSequencePose(GetClipWithFallback(ECharacterAnimSlot::Dive, ECharacterAnimSlot::Fall), TimeSec, true, OutPose);
                break;
            case EHumanoidGraphState::Ragdoll:
            {
                const UAnimSequence* BaseRagdoll = Graph.bIsSwimming
                    ? GetClipWithFallback(ECharacterAnimSlot::SwimIdle, ECharacterAnimSlot::Fall)
                    : GetClipWithFallback(ECharacterAnimSlot::RagdollFall, ECharacterAnimSlot::Fall, ECharacterAnimSlot::Idle);
                EvaluateSequencePose(BaseRagdoll, TimeSec, true, OutPose);
                break;
            }
            case EHumanoidGraphState::GetUp:
            {
                const UAnimSequence* GetUpClip = Graph.bIsSwimming
                    ? GetClipWithFallback(ECharacterAnimSlot::SwimIdle, ECharacterAnimSlot::Idle)
                    : (Graph.IsLieOnBack > 0.5f
                        ? GetClipWithFallback(ECharacterAnimSlot::GetUpBack, ECharacterAnimSlot::GetUpFront, ECharacterAnimSlot::Idle)
                        : GetClipWithFallback(ECharacterAnimSlot::GetUpFront, ECharacterAnimSlot::GetUpBack, ECharacterAnimSlot::Idle));
                EvaluateSequencePose(GetUpClip, TimeSec, Graph.bIsSwimming, OutPose);
                break;
            }
            default:
                EvaluateSequencePose(GetClip(ECharacterAnimSlot::Idle), TimeSec, true, OutPose);
                break;
            }
        }

        virtual void PreEvaluateEntityGraph(UEntityAnimInstance* EntityInst, USkeletalMeshComponent* Mesh, const float DeltaSeconds) override
        {
            FEntityAnimInstanceProxy::PreEvaluateEntityGraph(EntityInst, Mesh, DeltaSeconds);

            SnapshotWeight = 0.0f;
            bSimHairActive = false;

            AActor* Owner = IsValid(EntityInst) ? EntityInst->GetOwningActor() : nullptr;
            if (Owner != CachedOwnerActor.Get())
            {
                CachedOwnerActor = Owner;
                CachedCharacterComponent = IsValid(Owner) ? Owner->FindComponentByClass<UCharacterComponent>() : nullptr;
                CachedMovementComponent = IsValid(Owner) ? Owner->FindComponentByClass<UCharacterMovementComponent>() : nullptr;
            }
            else if (IsValid(Owner))
            {
                if (!CachedCharacterComponent.IsValid())
                {
                    CachedCharacterComponent = Owner->FindComponentByClass<UCharacterComponent>();
                }
                if (!CachedMovementComponent.IsValid())
                {
                    CachedMovementComponent = Owner->FindComponentByClass<UCharacterMovementComponent>();
                }
            }
            const UCharacterComponent* State = CachedCharacterComponent.Get();
            const float Weight = IsValid(State) ? State->GetRecoveryPoseBlendWeight() : 0.0f;
            const USkeletalMesh* Asset = IsValid(Mesh) ? Mesh->GetSkeletalMeshAsset() : nullptr;
            const UWorld* World = IsValid(Mesh) ? Mesh->GetWorld() : nullptr;
            const double Now = World ? World->GetTimeSeconds() : 0.0;

            // 0. Advance native C++ humanoid animation graph on the game thread.
            if (UCharacterAnimInstance* CharInst = Cast<UCharacterAnimInstance>(EntityInst))
            {
                AdvanceHumanoidGraphGT(CharInst, Mesh, DeltaSeconds, Weight);
            }
            else
            {
                bRunHumanoidGraph = false;
            }

            // 1. Capture ragdoll recovery snapshot if active
            const FPoseSnapshot* Snapshot = IsValid(EntityInst) && Weight > 0.0f
                ? EntityInst->GetPoseSnapshot(FName(TEXT("RagdollPose"))) : nullptr;
            if (IsValid(Asset) && Snapshot && Snapshot->bIsValid)
            {
                LocalPoseByMeshBone.Reset();
                const FReferenceSkeleton& Ref = Asset->GetRefSkeleton();
                const int32 Count = FMath::Min(Snapshot->BoneNames.Num(), Snapshot->LocalTransforms.Num());
                for (int32 I = 0; I < Count; ++I)
                {
                    const int32 Bone = Ref.FindBoneIndex(Snapshot->BoneNames[I]);
                    if (Bone != INDEX_NONE && !Snapshot->LocalTransforms[I].ContainsNaN())
                        LocalPoseByMeshBone.Add(Bone, Snapshot->LocalTransforms[I]);
                }
                SnapshotWeight = FMath::Clamp(Weight, 0.0f, 1.0f);
            }
            else
            {
                LocalPoseByMeshBone.Reset();
            }

            // 1b. Cache upper-body spine bones and detect directional locomotion clip changes (GT).
            if (IsValid(Asset) && IsValid(Mesh))
            {
                if (CachedLeanMeshAsset.Get() != Asset)
                {
                    CacheUpperBodyLeanBones(Asset);
                }
                if (IsValid(Owner))
                {
                    const FVector FwdCS = Mesh->GetComponentTransform().InverseTransformVectorNoScale(Owner->GetActorForwardVector()).GetSafeNormal();
                    if (!FwdCS.ContainsNaN() && !FwdCS.IsNearlyZero())
                    {
                        LeanForwardAxisCS = FwdCS;
                    }
                }

                // Detect skeletal mesh or directional locomotion clip changes to trigger one-time foot-phase alignment.
                bool bClipsChanged = (CachedPhaseMeshAsset.Get() != Asset);
                if (!bClipsChanged)
                {
                    for (int32 i = 0; i < DirectionalClipCount; ++i)
                    {
                        if (CachedPhaseClips[i] != GetClip(DirectionalSlots[i]))
                        {
                            bClipsChanged = true;
                            break;
                        }
                    }
                }
                if (bClipsChanged)
                {
                    CachedPhaseMeshAsset = Asset;
                    for (int32 i = 0; i < DirectionalClipCount; ++i)
                    {
                        CachedPhaseClips[i] = GetClip(DirectionalSlots[i]);
                    }
                    bPhaseOffsetsDirty = true;
                }

            }

            // 2. Prepare detached inputs for the critically damped hair solver.
            if (!IsValid(Asset) || !IsValid(Mesh))
            {
                return;
            }

            const FTransform CurrentMeshTm = Mesh->GetComponentTransform();
            if (CurrentMeshTm.ContainsNaN() || CurrentMeshTm.GetScale3D().GetAbsMin() < UE_SMALL_NUMBER)
            {
                return;
            }

            const UPhysicsAsset* PhysAsset = Mesh->GetPhysicsAsset();
            if (CachedHairMeshAsset.Get() != Asset || CachedHairPhysicsAsset.Get() != PhysAsset)
            {
                RebuildHairTopology(Asset, PhysAsset);
            }

            if (HairNodes.IsEmpty())
            {
                return;
            }

            HairDeltaSeconds = static_cast<float>(V3DHairSimulation::BoundedDelta(DeltaSeconds));
            HairSimTimeSeconds = Now;
            HairMeshWorldTransform = CurrentMeshTm;
            HairGravityDirWS = FVector(0.0, 0.0, -1.0);
            bool bOwnerSwimming = false;
            if (const UCharacterMovementComponent* MoveComp = CachedMovementComponent.Get())
            {
                bOwnerSwimming = MoveComp->IsSwimming();
                const FVector GravDir = MoveComp->GetGravityDirection();
                if (!GravDir.ContainsNaN() && !GravDir.IsNearlyZero())
                {
                    HairGravityDirWS = GravDir.GetSafeNormal();
                }
            }

            bool bHairSubmerged = bOwnerSwimming || (IsValid(State) && State->IsWaterRagdollAnimationState());
            if (UWaterQuerySubsystem* WaterQuery = World ? UWaterQuerySubsystem::Get(World) : nullptr)
            {
                const FBoxSphereBounds MeshBounds = Mesh->Bounds;
                const FVector HeadSampleWS = MeshBounds.Origin + FVector(0.0, 0.0, MeshBounds.BoxExtent.Z * 0.55);
                FWaterQueryResult WaterResult;
                if (WaterQuery->QueryWaterAtLocation(
                    HeadSampleWS, EWaterQueryMode::Relaxed, EWaterQueryPurpose::Interaction, WaterResult))
                {
                    bHairSubmerged = WaterResult.bInWater;
                }
            }
            const float TargetUnderwater = bHairSubmerged ? 1.0f : 0.0f;
            HairUnderwaterAlpha = FMath::FInterpTo(HairUnderwaterAlpha, TargetUnderwater, HairDeltaSeconds, 3.5f);

            const bool bRagdoll = IsValid(State) && State->IsRagdollActive();
            bHairTeleported = !bHasPrevHairMeshPos || !FMath::IsFinite(DeltaSeconds) || DeltaSeconds < 0.0f || DeltaSeconds > 0.1f
                || bRagdoll != bWasRagdoll
                || (CurrentMeshTm.GetLocation() - PrevHairMeshPos).SizeSquared() > FMath::Square(160.0);
            PrevHairMeshPos = CurrentMeshTm.GetLocation();
            bHasPrevHairMeshPos = true;
            bWasRagdoll = bRagdoll;

            bHairRagdollActive = bRagdoll;
            const TArray<FTransform>& CompletedPose = Mesh->GetComponentSpaceTransforms();
            for (FHairAnchor& Anchor : HairAnchors)
            {
                const bool bValidRagdoll = bRagdoll && CompletedPose.IsValidIndex(Anchor.MeshBoneIndex);
                if (bValidRagdoll)
                {
                    const FTransform RawRagdollWS = CompletedPose[Anchor.MeshBoneIndex] * CurrentMeshTm;
                    if (!RawRagdollWS.ContainsNaN())
                    {
                        if (!Anchor.bHasPrevRagdollPose || bHairTeleported
                            || (RawRagdollWS.GetLocation() - Anchor.RagdollWorld.GetLocation()).SizeSquared() > FMath::Square(50.0))
                        {
                            Anchor.RagdollWorld = RawRagdollWS;
                        }
                        else
                        {
                            // Smooth high-frequency Chaos contact micro-jitter on ragdoll anchors.
                            const float FilterAlpha = 1.0f - FMath::Exp(-18.0f * FMath::Clamp(HairDeltaSeconds, 0.0f, 0.05f));
                            const FVector FilteredLoc = FMath::Lerp(Anchor.RagdollWorld.GetLocation(), RawRagdollWS.GetLocation(), FilterAlpha);
                            const FQuat FilteredRot = FQuat::Slerp(Anchor.RagdollWorld.GetRotation(), RawRagdollWS.GetRotation(), FilterAlpha).GetNormalized();
                            Anchor.RagdollWorld = FTransform(FilteredRot, FilteredLoc, RawRagdollWS.GetScale3D());
                        }
                        Anchor.bHasRagdollPose = true;
                        Anchor.bHasPrevRagdollPose = true;
                    }
                    else
                    {
                        Anchor.bHasRagdollPose = false;
                        Anchor.bHasPrevRagdollPose = false;
                    }
                }
                else
                {
                    Anchor.bHasRagdollPose = false;
                    Anchor.bHasPrevRagdollPose = false;
                }
            }
            for (FHairColliderPrimitive& Collider : HairColliders)
            {
                Collider.bHasRagdollPose = bRagdoll && CompletedPose.IsValidIndex(Collider.MeshBoneIndex);
                if (Collider.bHasRagdollPose)
                {
                    Collider.RagdollBoneWS = CompletedPose[Collider.MeshBoneIndex] * CurrentMeshTm;
                    Collider.bHasRagdollPose = !Collider.RagdollBoneWS.ContainsNaN();
                }
            }
            bSimHairActive = true;
        }

        virtual void EvaluateBaseNativePose(FPoseContext& Output) override
        {
            if (!bRunHumanoidGraph)
            {
                Output.ResetToRefPose();
                return;
            }
            if (bPhaseOffsetsDirty)
            {
                RebuildDirectionalPhaseOffsets(Output);
                bPhaseOffsetsDirty = false;
            }
            EvaluateStatePose(CurrentState, StateTime, Output);
            if (TransitionAlpha < 1.0f - KINDA_SMALL_NUMBER && PreviousState != CurrentState)
            {
                FPoseContext PrevPose(this);
                EvaluateStatePose(PreviousState, PrevStateTime, PrevPose);
                const float SmoothAlpha = FMath::SmoothStep(0.0f, 1.0f, TransitionAlpha);
                BlendPoseInto(Output, PrevPose, 1.0f - SmoothAlpha);
            }
            if (bPunchActive && PunchBlendAlpha > 0.005f && !UpperBodyMaskByMeshBone.IsEmpty())
            {
                if (const UAnimSequence* PunchClip = GetClip(ECharacterAnimSlot::Punch))
                {
                    FPoseContext PunchPose(this);
                    EvaluateSequencePose(PunchClip, PunchTime, false, PunchPose);
                    BlendUpperBodyPoseInto(Output, PunchPose, PunchBlendAlpha);
                }
            }
            if ((FMath::Abs(SmoothedTurnLeanDeg) > 0.15f
                || FMath::Abs(SmoothedLowerBodyTravelYawDeg) > 0.15f
                || SmoothedWaistAimAlpha > 0.01f
                || SmoothedUpperBodyAimAlpha > 0.01f
                || FMath::Abs(SmoothedTurnSignedWeight) > 0.01f)
                && (!SpineLeanBoneIndices.IsEmpty() || PelvisBoneIndex != INDEX_NONE))
            {
                ApplyProceduralUpperBodyLean(Output);
            }
            if (SmoothedWeaponHoldAlpha > 0.01f && RightHandBoneIndex != INDEX_NONE)
            {
                ApplyProceduralWeaponHoldIK(Output);
            }
        }

        virtual void PostEvaluateEntityPose(FPoseContext& Output) override
        {
            if (SnapshotWeight > 0.0f)
            {
                BlendRecovery(Output);
            }
            if (bSimHairActive)
            {
                SimulateHairInPose(Output);
            }
        }

        virtual bool HasActivePostEvaluatePass() const override
        {
            return SnapshotWeight > 0.0f || bSimHairActive;
        }

    private:
        static int32 FindFirstMatchingBone(const FReferenceSkeleton& Ref, const TCHAR* const* Candidates, const int32 Count)
        {
            for (int32 i = 0; i < Count; ++i)
            {
                const int32 Idx = Ref.FindBoneIndex(FName(Candidates[i]));
                if (Idx != INDEX_NONE) return Idx;
            }
            return INDEX_NONE;
        }

        // Samples LeftFoot.Z - RightFoot.Z across one full stride cycle to capture direction-invariant foot order.
        bool SampleFootLiftSignal(const UAnimSequence* Clip, const FCompactPoseBoneIndex LeftFootIdx,
            const FCompactPoseBoneIndex RightFootIdx, float OutSignal[PhaseSampleCount])
        {
            if (!Clip || !Clip->GetSkeleton())
            {
                return false;
            }
            FPoseContext SamplePose(this);
            float Mean = 0.0f;
            for (int32 k = 0; k < PhaseSampleCount; ++k)
            {
                const float Phase = static_cast<float>(k) / static_cast<float>(PhaseSampleCount);
                EvaluateNormalizedSequencePose(Clip, Phase, SamplePose);
                FCSPose<FCompactPose> CSPose;
                CSPose.InitPose(SamplePose.Pose);
                const float LeftZ = static_cast<float>(CSPose.GetComponentSpaceTransform(LeftFootIdx).GetLocation().Z);
                const float RightZ = static_cast<float>(CSPose.GetComponentSpaceTransform(RightFootIdx).GetLocation().Z);
                OutSignal[k] = LeftZ - RightZ;
                Mean += OutSignal[k];
            }
            Mean /= static_cast<float>(PhaseSampleCount);
            float Energy = 0.0f;
            for (int32 k = 0; k < PhaseSampleCount; ++k)
            {
                OutSignal[k] -= Mean;
                Energy += OutSignal[k] * OutSignal[k];
            }
            return Energy > 1e-4f;
        }

        // Finds circular phase shift in [0, 1) maximizing correlation between RefSig(p) and CandSig(p + Offset).
        static float ComputeBestPhaseOffset(const float RefSig[PhaseSampleCount], const float CandSig[PhaseSampleCount])
        {
            float Dots[PhaseSampleCount];
            int32 BestD = 0;
            float BestDot = -FLT_MAX;
            for (int32 d = 0; d < PhaseSampleCount; ++d)
            {
                float Dot = 0.0f;
                for (int32 k = 0; k < PhaseSampleCount; ++k)
                {
                    Dot += RefSig[k] * CandSig[(k + d) & (PhaseSampleCount - 1)];
                }
                Dots[d] = Dot;
                if (Dot > BestDot)
                {
                    BestDot = Dot;
                    BestD = d;
                }
            }
            const float DotPrev = Dots[(BestD + PhaseSampleCount - 1) & (PhaseSampleCount - 1)];
            const float DotNext = Dots[(BestD + 1) & (PhaseSampleCount - 1)];
            const float Denom = DotPrev - 2.0f * BestDot + DotNext;
            float Frac = 0.0f;
            if (Denom < -KINDA_SMALL_NUMBER)
            {
                Frac = FMath::Clamp(0.5f * (DotPrev - DotNext) / Denom, -0.5f, 0.5f);
            }
            return WrapUnitPhase((static_cast<float>(BestD) + Frac) / static_cast<float>(PhaseSampleCount));
        }

        // Automatically aligns foot-contact phase across Forward/Backward Walk, Run, and Crouch clips.
        void RebuildDirectionalPhaseOffsets(const FPoseContext& TemplatePose)
        {
            FMemory::Memzero(SlotPhaseOffsets, sizeof(SlotPhaseOffsets));
            const USkeletalMesh* Asset = CachedPhaseMeshAsset.Get();
            if (!IsValid(Asset))
            {
                return;
            }
            const FReferenceSkeleton& Ref = Asset->GetRefSkeleton();
            static constexpr const TCHAR* LeftFootNames[] = {
                TEXT("foot_l"), TEXT("leftfoot"), TEXT("l_foot"), TEXT("ball_l"), TEXT("ankle_l"), TEXT("calf_l"), TEXT("leftleg")
            };
            static constexpr const TCHAR* RightFootNames[] = {
                TEXT("foot_r"), TEXT("rightfoot"), TEXT("r_foot"), TEXT("ball_r"), TEXT("ankle_r"), TEXT("calf_r"), TEXT("rightleg")
            };
            const int32 LeftMeshIdx = FindFirstMatchingBone(Ref, LeftFootNames, UE_ARRAY_COUNT(LeftFootNames));
            const int32 RightMeshIdx = FindFirstMatchingBone(Ref, RightFootNames, UE_ARRAY_COUNT(RightFootNames));
            if (LeftMeshIdx == INDEX_NONE || RightMeshIdx == INDEX_NONE)
            {
                return;
            }
            const FBoneContainer& Bones = TemplatePose.Pose.GetBoneContainer();
            const FCompactPoseBoneIndex LeftFootIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(LeftMeshIdx));
            const FCompactPoseBoneIndex RightFootIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(RightMeshIdx));
            if (LeftFootIdx == INDEX_NONE || RightFootIdx == INDEX_NONE)
            {
                return;
            }

            // Sample canonical foot-lift reference (WalkForward, fallback RunForward or first valid directional clip).
            static constexpr ECharacterAnimSlot StandSlots[4] = {
                ECharacterAnimSlot::WalkForward, ECharacterAnimSlot::WalkBackward,
                ECharacterAnimSlot::RunForward, ECharacterAnimSlot::RunBackward
            };
            float PrimaryRefSig[PhaseSampleCount];
            const UAnimSequence* PrimaryRefClip = GetClipWithFallback(ECharacterAnimSlot::WalkForward, ECharacterAnimSlot::RunForward, ECharacterAnimSlot::Count);
            bool bHasPrimaryRef = SampleFootLiftSignal(PrimaryRefClip, LeftFootIdx, RightFootIdx, PrimaryRefSig);
            if (!bHasPrimaryRef)
            {
                for (const ECharacterAnimSlot Slot : StandSlots)
                {
                    const UAnimSequence* Cand = GetClip(Slot);
                    if (Cand && SampleFootLiftSignal(Cand, LeftFootIdx, RightFootIdx, PrimaryRefSig))
                    {
                        PrimaryRefClip = Cand;
                        bHasPrimaryRef = true;
                        break;
                    }
                }
            }

            auto AlignSlotToSignal = [&](const ECharacterAnimSlot Slot, const float RefSig[PhaseSampleCount], const UAnimSequence* RefClip)
            {
                const UAnimSequence* Clip = GetClip(Slot);
                if (!Clip || Clip == RefClip)
                {
                    SlotPhaseOffsets[static_cast<int32>(Slot)] = 0.0f;
                    return;
                }
                float CandSig[PhaseSampleCount];
                if (SampleFootLiftSignal(Clip, LeftFootIdx, RightFootIdx, CandSig))
                {
                    SlotPhaseOffsets[static_cast<int32>(Slot)] = ComputeBestPhaseOffset(RefSig, CandSig);
                }
            };

            if (bHasPrimaryRef)
            {
                for (const ECharacterAnimSlot Slot : StandSlots)
                {
                    AlignSlotToSignal(Slot, PrimaryRefSig, PrimaryRefClip);
                }
            }

            // Align Crouch Forward/Backward clips to PrimaryRef if available, else CrouchWalkForward.
            const UAnimSequence* CrouchRefClip = GetClip(ECharacterAnimSlot::CrouchWalkForward);
            float CrouchRefSig[PhaseSampleCount];
            const bool bHasCrouchRef = bHasPrimaryRef
                ? true
                : SampleFootLiftSignal(CrouchRefClip, LeftFootIdx, RightFootIdx, CrouchRefSig);
            if (bHasCrouchRef)
            {
                const float* TargetRefSig = bHasPrimaryRef ? PrimaryRefSig : CrouchRefSig;
                const UAnimSequence* TargetRefClip = bHasPrimaryRef ? PrimaryRefClip : CrouchRefClip;
                static constexpr ECharacterAnimSlot CrouchSlots[2] = {
                    ECharacterAnimSlot::CrouchWalkForward, ECharacterAnimSlot::CrouchWalkBackward
                };
                for (const ECharacterAnimSlot Slot : CrouchSlots)
                {
                    AlignSlotToSignal(Slot, TargetRefSig, TargetRefClip);
                }
            }
        }


        void CacheUpperBodyLeanBones(const USkeletalMesh* Asset)
        {
            CachedLeanMeshAsset = Asset;
            SpineLeanBoneIndices.Reset();
            PelvisBoneIndex = INDEX_NONE;
            UpperBodyRootBoneIndex = INDEX_NONE;
            RightUpperArmBoneIndex = INDEX_NONE;
            RightLowerArmBoneIndex = INDEX_NONE;
            RightHandBoneIndex = INDEX_NONE;
            LeftUpperArmBoneIndex = INDEX_NONE;
            LeftLowerArmBoneIndex = INDEX_NONE;
            LeftHandBoneIndex = INDEX_NONE;
            for (int32 F = 0; F < 5; ++F)
            {
                for (int32 P = 0; P < 3; ++P)
                {
                    RightFingerBones[F][P] = INDEX_NONE;
                    LeftFingerBones[F][P] = INDEX_NONE;
                }
            }
            UpperBodyMaskByMeshBone.Empty();
            CachedRefUpperChestRotCS = FQuat::Identity;
            bHasCachedRefUpperChestRot = false;
            if (!IsValid(Asset))
            {
                return;
            }
            const FReferenceSkeleton& Ref = Asset->GetRefSkeleton();
            static constexpr const TCHAR* PelvisNames[] = {
                TEXT("pelvis"), TEXT("hips"), TEXT("hip"), TEXT("mixamorig:Hips"), TEXT("bip01_pelvis")
            };
            PelvisBoneIndex = FindFirstMatchingBone(Ref, PelvisNames, UE_ARRAY_COUNT(PelvisNames));
            static constexpr const TCHAR* PrimaryNames[] = {
                TEXT("spine_01"), TEXT("spine_02"), TEXT("spine_03")
            };
            static constexpr const TCHAR* FallbackNames[] = {
                TEXT("spine"), TEXT("spine1"), TEXT("spine2"), TEXT("chest"), TEXT("upperchest")
            };
            for (const TCHAR* Name : PrimaryNames)
            {
                const int32 Idx = Ref.FindBoneIndex(FName(Name));
                if (Idx != INDEX_NONE && SpineLeanBoneIndices.Num() < 3)
                {
                    SpineLeanBoneIndices.Add(Idx);
                }
            }
            if (SpineLeanBoneIndices.IsEmpty())
            {
                for (const TCHAR* Name : FallbackNames)
                {
                    const int32 Idx = Ref.FindBoneIndex(FName(Name));
                    if (Idx != INDEX_NONE && SpineLeanBoneIndices.Num() < 3)
                    {
                        SpineLeanBoneIndices.Add(Idx);
                    }
                }
            }
            if (!SpineLeanBoneIndices.IsEmpty())
            {
                const int32 TopSpineIdx = SpineLeanBoneIndices.Last();
                const TArray<FTransform>& RefPose = Ref.GetRefBonePose();
                FTransform AccumCS = FTransform::Identity;
                int32 Cur = TopSpineIdx;
                int32 Guard = 0;
                while (Cur != INDEX_NONE && RefPose.IsValidIndex(Cur) && ++Guard <= 64)
                {
                    AccumCS = AccumCS * RefPose[Cur];
                    Cur = Ref.GetParentIndex(Cur);
                }
                CachedRefUpperChestRotCS = AccumCS.GetRotation().GetNormalized();
                bHasCachedRefUpperChestRot = !CachedRefUpperChestRotCS.ContainsNaN();
                UpperBodyRootBoneIndex = SpineLeanBoneIndices[0];
            }

            // Build upper-body bone mask (lowest spine bone and all its descendants) in O(N)
            // so upper-body action overlays (e.g. punch) leave pelvis/legs/feet untouched.
            if (UpperBodyRootBoneIndex != INDEX_NONE && Ref.GetNum() > 0)
            {
                const int32 NumBones = Ref.GetNum();
                UpperBodyMaskByMeshBone.Init(false, NumBones);
                UpperBodyMaskByMeshBone[UpperBodyRootBoneIndex] = true;
                for (int32 BoneIdx = UpperBodyRootBoneIndex + 1; BoneIdx < NumBones; ++BoneIdx)
                {
                    const int32 ParentIdx = Ref.GetParentIndex(BoneIdx);
                    if (ParentIdx != INDEX_NONE && UpperBodyMaskByMeshBone.IsValidIndex(ParentIdx)
                        && UpperBodyMaskByMeshBone[ParentIdx])
                    {
                        UpperBodyMaskByMeshBone[BoneIdx] = true;
                    }
                }
            }

            static constexpr const TCHAR* RUpperNames[] = {
                TEXT("rightUpperArm"), TEXT("upperarm_r"), TEXT("RightArm"), TEXT("mixamorig:RightArm"), TEXT("Bip001RUpperArm")
            };
            static constexpr const TCHAR* RLowerNames[] = {
                TEXT("rightLowerArm"), TEXT("lowerarm_r"), TEXT("RightForeArm"), TEXT("mixamorig:RightForeArm"), TEXT("Bip001RForearm")
            };
            static constexpr const TCHAR* RHandNames[] = {
                TEXT("rightHand"), TEXT("hand_r"), TEXT("RightHand"), TEXT("mixamorig:RightHand"), TEXT("Bip001RHand")
            };
            static constexpr const TCHAR* LUpperNames[] = {
                TEXT("leftUpperArm"), TEXT("upperarm_l"), TEXT("LeftArm"), TEXT("mixamorig:LeftArm"), TEXT("Bip001LUpperArm")
            };
            static constexpr const TCHAR* LLowerNames[] = {
                TEXT("leftLowerArm"), TEXT("lowerarm_l"), TEXT("LeftForeArm"), TEXT("mixamorig:LeftForeArm"), TEXT("Bip001LForearm")
            };
            static constexpr const TCHAR* LHandNames[] = {
                TEXT("leftHand"), TEXT("hand_l"), TEXT("LeftHand"), TEXT("mixamorig:LeftHand"), TEXT("Bip001LHand")
            };
            RightUpperArmBoneIndex = FindFirstMatchingBone(Ref, RUpperNames, UE_ARRAY_COUNT(RUpperNames));
            RightLowerArmBoneIndex = FindFirstMatchingBone(Ref, RLowerNames, UE_ARRAY_COUNT(RLowerNames));
            RightHandBoneIndex = FindFirstMatchingBone(Ref, RHandNames, UE_ARRAY_COUNT(RHandNames));
            LeftUpperArmBoneIndex = FindFirstMatchingBone(Ref, LUpperNames, UE_ARRAY_COUNT(LUpperNames));
            LeftLowerArmBoneIndex = FindFirstMatchingBone(Ref, LLowerNames, UE_ARRAY_COUNT(LLowerNames));
            LeftHandBoneIndex = FindFirstMatchingBone(Ref, LHandNames, UE_ARRAY_COUNT(LHandNames));

            // Cache humanoid finger chains: [Finger 0..4: Thumb, Index, Middle, Ring, Little][Phalanx 0..2: Prox, Inter, Dist]
            static constexpr const TCHAR* RightFingerTable[5][3][4] = {
                {
                    { TEXT("rightThumbProximal"), TEXT("thumb_01_r"), TEXT("RightHandThumb1"), TEXT("mixamorig:RightHandThumb1") },
                    { TEXT("rightThumbIntermediate"), TEXT("thumb_02_r"), TEXT("RightHandThumb2"), TEXT("mixamorig:RightHandThumb2") },
                    { TEXT("rightThumbDistal"), TEXT("thumb_03_r"), TEXT("RightHandThumb3"), TEXT("mixamorig:RightHandThumb3") }
                },
                {
                    { TEXT("rightIndexProximal"), TEXT("index_01_r"), TEXT("RightHandIndex1"), TEXT("mixamorig:RightHandIndex1") },
                    { TEXT("rightIndexIntermediate"), TEXT("index_02_r"), TEXT("RightHandIndex2"), TEXT("mixamorig:RightHandIndex2") },
                    { TEXT("rightIndexDistal"), TEXT("index_03_r"), TEXT("RightHandIndex3"), TEXT("mixamorig:RightHandIndex3") }
                },
                {
                    { TEXT("rightMiddleProximal"), TEXT("middle_01_r"), TEXT("RightHandMiddle1"), TEXT("mixamorig:RightHandMiddle1") },
                    { TEXT("rightMiddleIntermediate"), TEXT("middle_02_r"), TEXT("RightHandMiddle2"), TEXT("mixamorig:RightHandMiddle2") },
                    { TEXT("rightMiddleDistal"), TEXT("middle_03_r"), TEXT("RightHandMiddle3"), TEXT("mixamorig:RightHandMiddle3") }
                },
                {
                    { TEXT("rightRingProximal"), TEXT("ring_01_r"), TEXT("RightHandRing1"), TEXT("mixamorig:RightHandRing1") },
                    { TEXT("rightRingIntermediate"), TEXT("ring_02_r"), TEXT("RightHandRing2"), TEXT("mixamorig:RightHandRing2") },
                    { TEXT("rightRingDistal"), TEXT("ring_03_r"), TEXT("RightHandRing3"), TEXT("mixamorig:RightHandRing3") }
                },
                {
                    { TEXT("rightLittleProximal"), TEXT("pinky_01_r"), TEXT("RightHandPinky1"), TEXT("mixamorig:RightHandPinky1") },
                    { TEXT("rightLittleIntermediate"), TEXT("pinky_02_r"), TEXT("RightHandPinky2"), TEXT("mixamorig:RightHandPinky2") },
                    { TEXT("rightLittleDistal"), TEXT("pinky_03_r"), TEXT("RightHandPinky3"), TEXT("mixamorig:RightHandPinky3") }
                }
            };
            static constexpr const TCHAR* LeftFingerTable[5][3][4] = {
                {
                    { TEXT("leftThumbProximal"), TEXT("thumb_01_l"), TEXT("LeftHandThumb1"), TEXT("mixamorig:LeftHandThumb1") },
                    { TEXT("leftThumbIntermediate"), TEXT("thumb_02_l"), TEXT("LeftHandThumb2"), TEXT("mixamorig:LeftHandThumb2") },
                    { TEXT("leftThumbDistal"), TEXT("thumb_03_l"), TEXT("LeftHandThumb3"), TEXT("mixamorig:LeftHandThumb3") }
                },
                {
                    { TEXT("leftIndexProximal"), TEXT("index_01_l"), TEXT("LeftHandIndex1"), TEXT("mixamorig:LeftHandIndex1") },
                    { TEXT("leftIndexIntermediate"), TEXT("index_02_l"), TEXT("LeftHandIndex2"), TEXT("mixamorig:LeftHandIndex2") },
                    { TEXT("leftIndexDistal"), TEXT("index_03_l"), TEXT("LeftHandIndex3"), TEXT("mixamorig:LeftHandIndex3") }
                },
                {
                    { TEXT("leftMiddleProximal"), TEXT("middle_01_l"), TEXT("LeftHandMiddle1"), TEXT("mixamorig:LeftHandMiddle1") },
                    { TEXT("leftMiddleIntermediate"), TEXT("middle_02_l"), TEXT("LeftHandMiddle2"), TEXT("mixamorig:LeftHandMiddle2") },
                    { TEXT("leftMiddleDistal"), TEXT("middle_03_l"), TEXT("LeftHandMiddle3"), TEXT("mixamorig:LeftHandMiddle3") }
                },
                {
                    { TEXT("leftRingProximal"), TEXT("ring_01_l"), TEXT("LeftHandRing1"), TEXT("mixamorig:LeftHandRing1") },
                    { TEXT("leftRingIntermediate"), TEXT("ring_02_l"), TEXT("LeftHandRing2"), TEXT("mixamorig:LeftHandRing2") },
                    { TEXT("leftRingDistal"), TEXT("ring_03_l"), TEXT("LeftHandRing3"), TEXT("mixamorig:LeftHandRing3") }
                },
                {
                    { TEXT("leftLittleProximal"), TEXT("pinky_01_l"), TEXT("LeftHandPinky1"), TEXT("mixamorig:LeftHandPinky1") },
                    { TEXT("leftLittleIntermediate"), TEXT("pinky_02_l"), TEXT("LeftHandPinky2"), TEXT("mixamorig:LeftHandPinky2") },
                    { TEXT("leftLittleDistal"), TEXT("pinky_03_l"), TEXT("LeftHandPinky3"), TEXT("mixamorig:LeftHandPinky3") }
                }
            };
            for (int32 F = 0; F < 5; ++F)
            {
                for (int32 P = 0; P < 3; ++P)
                {
                    RightFingerBones[F][P] = FindFirstMatchingBone(Ref, RightFingerTable[F][P], 4);
                    LeftFingerBones[F][P] = FindFirstMatchingBone(Ref, LeftFingerTable[F][P], 4);
                }
            }

            // Hierarchy-based fallback for VRM/VRoid/MMD/custom finger bone naming (e.g. J_Bip_L_Index1).
            auto PopulateMissingFingerChains = [&Ref](const int32 HandBoneIdx, int32 OutFingers[5][3])
            {
                if (HandBoneIdx == INDEX_NONE) return;
                bool bAnyMissing = false;
                for (int32 F = 0; F < 5 && !bAnyMissing; ++F)
                {
                    for (int32 P = 0; P < 3; ++P)
                    {
                        if (OutFingers[F][P] == INDEX_NONE) { bAnyMissing = true; break; }
                    }
                }
                if (!bAnyMissing) return;

                TArray<TPair<int32, int32>> Buckets[5]; // (DepthFromHand, BoneIdx)
                const int32 NumBones = Ref.GetNum();
                for (int32 Idx = 0; Idx < NumBones; ++Idx)
                {
                    if (Idx == HandBoneIdx) continue;
                    int32 Depth = 0;
                    int32 Cur = Ref.GetParentIndex(Idx);
                    bool bUnderHand = false;
                    while (Cur != INDEX_NONE && Depth < 8)
                    {
                        ++Depth;
                        if (Cur == HandBoneIdx) { bUnderHand = true; break; }
                        Cur = Ref.GetParentIndex(Cur);
                    }
                    if (!bUnderHand) continue;

                    const FString Lower = Ref.GetBoneName(Idx).ToString().ToLower();
                    if (Lower.Contains(TEXT("tip")) || Lower.Contains(TEXT("end")) || Lower.Contains(TEXT("twist"))) continue;

                    int32 FingerSlot = INDEX_NONE;
                    if (Lower.Contains(TEXT("thumb"))) FingerSlot = 0;
                    else if (Lower.Contains(TEXT("index"))) FingerSlot = 1;
                    else if (Lower.Contains(TEXT("middle")) || Lower.Contains(TEXT("mid"))) FingerSlot = 2;
                    else if (Lower.Contains(TEXT("ring"))) FingerSlot = 3;
                    else if (Lower.Contains(TEXT("little")) || Lower.Contains(TEXT("pinky")) || Lower.Contains(TEXT("small"))) FingerSlot = 4;

                    if (FingerSlot != INDEX_NONE)
                    {
                        Buckets[FingerSlot].Add(TPair<int32, int32>(Depth, Idx));
                    }
                }
                for (int32 F = 0; F < 5; ++F)
                {
                    if (Buckets[F].IsEmpty()) continue;
                    Buckets[F].Sort([](const TPair<int32, int32>& A, const TPair<int32, int32>& B)
                    {
                        return A.Key != B.Key ? (A.Key < B.Key) : (A.Value < B.Value);
                    });
                    // If 4+ bones exist (metacarpal + 3 phalanges), skip the metacarpal.
                    const int32 StartOffset = (Buckets[F].Num() >= 4) ? (Buckets[F].Num() - 3) : 0;
                    for (int32 P = 0; P < 3; ++P)
                    {
                        if (OutFingers[F][P] == INDEX_NONE && (StartOffset + P) < Buckets[F].Num())
                        {
                            OutFingers[F][P] = Buckets[F][StartOffset + P].Value;
                        }
                    }
                }
            };
            PopulateMissingFingerChains(RightHandBoneIndex, RightFingerBones);
            PopulateMissingFingerChains(LeftHandBoneIndex, LeftFingerBones);
        }

        static bool SolveTwoBoneArmIKCS(
            FPoseContext& Output,
            FCSPose<FCompactPose>& CSPose,
            const int32 UpperMeshIdx,
            const int32 LowerMeshIdx,
            const int32 HandMeshIdx,
            const FVector& TargetHandPosCS,
            const FQuat& TargetHandRotCS,
            const FVector& PoleHintDirCS,
            const float Alpha,
            FTransform& OutSolvedHandCS)
        {
            if (Alpha <= KINDA_SMALL_NUMBER || UpperMeshIdx == INDEX_NONE || LowerMeshIdx == INDEX_NONE || HandMeshIdx == INDEX_NONE)
            {
                return false;
            }
            const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
            const FCompactPoseBoneIndex UpperIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(UpperMeshIdx));
            const FCompactPoseBoneIndex LowerIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(LowerMeshIdx));
            const FCompactPoseBoneIndex HandIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(HandMeshIdx));
            if (UpperIdx == INDEX_NONE || LowerIdx == INDEX_NONE || HandIdx == INDEX_NONE)
            {
                return false;
            }

            const FTransform UpperCS = CSPose.GetComponentSpaceTransform(UpperIdx);
            const FTransform LowerCS = CSPose.GetComponentSpaceTransform(LowerIdx);
            const FTransform HandCS = CSPose.GetComponentSpaceTransform(HandIdx);

            const FVector ShoulderPos = UpperCS.GetLocation();
            const FVector ElbowPos = LowerCS.GetLocation();
            const FVector HandPos = HandCS.GetLocation();

            const double LenUpper = (ElbowPos - ShoulderPos).Size();
            const double LenLower = (HandPos - ElbowPos).Size();
            if (LenUpper < 1.0 || LenLower < 1.0)
            {
                return false;
            }

            const FVector BlendedTargetPos = FMath::Lerp(HandPos, TargetHandPosCS, static_cast<double>(Alpha));
            const FVector ToTarget = BlendedTargetPos - ShoulderPos;
            const double RawDist = ToTarget.Size();
            if (RawDist < 1.0)
            {
                return false;
            }

            const double MinDist = FMath::Abs(LenUpper - LenLower) + 0.5;
            const double MaxDist = (LenUpper + LenLower) - 0.5;
            const double ClampedDist = FMath::Clamp(RawDist, MinDist, MaxDist);
            const FVector TargetDir = ToTarget / RawDist;

            const double CosShoulder = FMath::Clamp(
                (LenUpper * LenUpper + ClampedDist * ClampedDist - LenLower * LenLower) / (2.0 * LenUpper * ClampedDist),
                -1.0, 1.0);
            const double SinShoulder = FMath::Sqrt(FMath::Max(0.0, 1.0 - CosShoulder * CosShoulder));

            FVector BendDir = FVector::VectorPlaneProject(PoleHintDirCS, TargetDir).GetSafeNormal();
            if (BendDir.IsNearlyZero())
            {
                BendDir = FVector::VectorPlaneProject(FVector(0.0, 0.0, -1.0), TargetDir).GetSafeNormal();
            }
            if (BendDir.IsNearlyZero())
            {
                return false;
            }

            const FVector DesiredElbowPos = ShoulderPos + TargetDir * (LenUpper * CosShoulder) + BendDir * (LenUpper * SinShoulder);
            const FVector DesiredHandPos = ShoulderPos + TargetDir * ClampedDist;

            // 1. Rotate upper arm in CS
            const FVector OldUpperDir = (ElbowPos - ShoulderPos) / LenUpper;
            const FVector NewUpperDir = (DesiredElbowPos - ShoulderPos).GetSafeNormal();
            const FQuat UpperDeltaCS = FQuat::FindBetweenNormals(OldUpperDir, NewUpperDir);
            const FQuat NewUpperRotCS = (UpperDeltaCS * UpperCS.GetRotation()).GetNormalized();

            FTransform NewUpperCS = UpperCS;
            NewUpperCS.SetRotation(NewUpperRotCS);

            const FCompactPoseBoneIndex UpperParentIdx = Output.Pose.GetParentBoneIndex(UpperIdx);
            const FTransform UpperParentCS = (UpperParentIdx != INDEX_NONE)
                ? CSPose.GetComponentSpaceTransform(UpperParentIdx)
                : FTransform::Identity;
            FTransform NewUpperLocal = NewUpperCS.GetRelativeTransform(UpperParentCS);
            NewUpperLocal.SetScale3D(Output.Pose[UpperIdx].GetScale3D());
            NewUpperLocal.NormalizeRotation();

            // 2. Rotate lower arm in CS to reach DesiredHandPos
            const FTransform LowerAfterUpperCS = Output.Pose[LowerIdx] * NewUpperCS;
            const FTransform HandAfterUpperCS = Output.Pose[HandIdx] * LowerAfterUpperCS;
            const FVector OldLowerDir = (HandAfterUpperCS.GetLocation() - LowerAfterUpperCS.GetLocation()).GetSafeNormal();
            const FVector NewLowerDir = (DesiredHandPos - LowerAfterUpperCS.GetLocation()).GetSafeNormal();
            const FQuat LowerDeltaCS = (!OldLowerDir.IsNearlyZero() && !NewLowerDir.IsNearlyZero())
                ? FQuat::FindBetweenNormals(OldLowerDir, NewLowerDir)
                : FQuat::Identity;
            const FQuat NewLowerRotCS = (LowerDeltaCS * LowerAfterUpperCS.GetRotation()).GetNormalized();

            FTransform NewLowerCS = LowerAfterUpperCS;
            NewLowerCS.SetRotation(NewLowerRotCS);
            FTransform NewLowerLocal = NewLowerCS.GetRelativeTransform(NewUpperCS);
            NewLowerLocal.SetScale3D(Output.Pose[LowerIdx].GetScale3D());
            NewLowerLocal.NormalizeRotation();

            // 3. Orient hand in CS to TargetHandRotCS blended by Alpha
            FTransform NewHandCS = Output.Pose[HandIdx] * NewLowerCS;
            const FQuat BlendedHandRotCS = FQuat::Slerp(NewHandCS.GetRotation().GetNormalized(), TargetHandRotCS.GetNormalized(), Alpha).GetNormalized();
            NewHandCS.SetRotation(BlendedHandRotCS);
            FTransform NewHandLocal = NewHandCS.GetRelativeTransform(NewLowerCS);
            NewHandLocal.SetScale3D(Output.Pose[HandIdx].GetScale3D());
            NewHandLocal.NormalizeRotation();

            if (NewUpperLocal.ContainsNaN() || NewLowerLocal.ContainsNaN() || NewHandLocal.ContainsNaN())
            {
                return false;
            }

            Output.Pose[UpperIdx] = NewUpperLocal;
            Output.Pose[LowerIdx] = NewLowerLocal;
            Output.Pose[HandIdx] = NewHandLocal;
            OutSolvedHandCS = NewHandCS;
            return true;
        }

        void ApplyProceduralWeaponHoldIK(FPoseContext& Output) const
        {
            const float Alpha = FMath::Clamp(SmoothedWeaponHoldAlpha, 0.0f, 1.0f);
            if (Alpha <= KINDA_SMALL_NUMBER)
            {
                return;
            }
            const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
            FCSPose<FCompactPose> CSPose;
            CSPose.InitPose(Output.Pose);

            const FVector UpCS = FVector::UpVector;
            const FVector FwdCS = LeanForwardAxisCS.GetSafeNormal();
            const FVector RightCS = FVector::CrossProduct(UpCS, FwdCS).GetSafeNormal();
            if (FwdCS.IsNearlyZero() || RightCS.IsNearlyZero())
            {
                return;
            }

            FVector ChestAnchorCS = FVector(0.0, 0.0, 125.0);
            if (!SpineLeanBoneIndices.IsEmpty())
            {
                const FCompactPoseBoneIndex ChestIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(SpineLeanBoneIndices.Last()));
                if (ChestIdx != INDEX_NONE)
                {
                    ChestAnchorCS = CSPose.GetComponentSpaceTransform(ChestIdx).GetLocation();
                }
            }

            const float AimAlpha = FMath::Clamp(SmoothedWeaponAimBlendAlpha, 0.0f, 1.0f);
            const float HipFireAlpha = FMath::Clamp(SmoothedWeaponHipFireAlpha, 0.0f, 1.0f);
            const float RaisedAlpha = FMath::Clamp(FMath::Max(AimAlpha, HipFireAlpha), 0.0f, 1.0f);

            // Aim yaw/pitch applies strictly in aim mode; hip-fire stays aligned to character forward.
            const float AimYawRad = FMath::DegreesToRadians(FMath::Clamp(SmoothedAimYawDeg, -60.0f, 60.0f) * AimAlpha);
            const float AimPitchRad = FMath::DegreesToRadians(FMath::Clamp(SmoothedAimPitchDeg, -45.0f, 45.0f) * AimAlpha);

            // Modestly angled low-ready muzzle that keeps the rifle buttstock seated against the right shoulder.
            const float ReadyYawRad = FMath::DegreesToRadians(FMath::Lerp(-18.0f, 0.0f, RaisedAlpha));
            const float ReadyPitchRad = FMath::DegreesToRadians(FMath::Lerp(-16.0f, 0.0f, RaisedAlpha));

            const FQuat BarrelYawQ(UpCS, AimYawRad + ReadyYawRad);
            const FVector YawedFwd = BarrelYawQ.RotateVector(FwdCS).GetSafeNormal();
            const FVector YawedRight = FVector::CrossProduct(UpCS, YawedFwd).GetSafeNormal();
            const FQuat BarrelPitchQ(YawedRight, -(AimPitchRad + ReadyPitchRad));
            const FVector DesiredBarrelDirCS = BarrelPitchQ.RotateVector(YawedFwd).GetSafeNormal();
            const FVector DesiredBarrelUpCS = FVector::VectorPlaneProject(UpCS, DesiredBarrelDirCS).GetSafeNormal();

            // Resolve the actual right shoulder pocket in CS so the rifle buttstock always contacts the shoulder
            // regardless of character height or rig proportions.
            FVector RightShoulderPosCS = ChestAnchorCS + RightCS * 12.5 + UpCS * 7.5;
            if (RightUpperArmBoneIndex != INDEX_NONE)
            {
                const FCompactPoseBoneIndex RightShoulderIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(RightUpperArmBoneIndex));
                if (RightShoulderIdx != INDEX_NONE)
                {
                    RightShoulderPosCS = CSPose.GetComponentSpaceTransform(RightShoulderIdx).GetLocation();
                }
            }
            // Buttstock seats into the anterior deltoid/pectoral pocket; right grip sits ~25.5..26.5 cm forward along the barrel.
            const FVector ShoulderPocketCS = RightShoulderPosCS - RightCS * 1.6 - UpCS * 2.2 + FwdCS * 2.0;
            const FVector LowReadyButtAnchor = ShoulderPocketCS - UpCS * 2.0 + FwdCS * 0.8;
            const FVector HipFireButtAnchor = ShoulderPocketCS - UpCS * 0.6 + FwdCS * 0.5;
            const FVector AimButtAnchor = ShoulderPocketCS + UpCS * 1.4 - YawedRight * 1.4 + YawedFwd * 0.5;

            const FVector LowReadyRightPos = LowReadyButtAnchor + DesiredBarrelDirCS * 24.5 - DesiredBarrelUpCS * 2.0;
            const FVector HipFireRightPos = HipFireButtAnchor + DesiredBarrelDirCS * 25.5 - DesiredBarrelUpCS * 2.0;
            const FVector AimRightPos = AimButtAnchor + DesiredBarrelDirCS * 26.0 - DesiredBarrelUpCS * 1.8;
            const FVector NonAimRightPos = FMath::Lerp(LowReadyRightPos, HipFireRightPos, static_cast<double>(HipFireAlpha));
            const FVector TargetRightHandPosCS = FMath::Lerp(NonAimRightPos, AimRightPos, static_cast<double>(AimAlpha));

            // Weapon HoldTransform maps weapon +Y (barrel) to rightHand +X and weapon +Z (top) to rightHand +Z.
            const FQuat TargetRightHandRotCS = FRotationMatrix::MakeFromXZ(DesiredBarrelDirCS, DesiredBarrelUpCS).ToQuat();
            const FVector RightElbowPoleCS = (RightCS * 0.72 - UpCS * 0.62 - FwdCS * 0.30).GetSafeNormal();

            FTransform SolvedRightHandCS = FTransform::Identity;
            if (!SolveTwoBoneArmIKCS(
                    Output, CSPose,
                    RightUpperArmBoneIndex, RightLowerArmBoneIndex, RightHandBoneIndex,
                    TargetRightHandPosCS, TargetRightHandRotCS, RightElbowPoleCS,
                    Alpha, SolvedRightHandCS))
            {
                return;
            }

            // Lock the support (left) hand onto the rifle's LeftHandIK foregrip directly from the solved right hand
            // using the left hand's true rig-invariant anatomical basis (finger forward + palm normal) so the left
            // palm cradles the bottom of the forend instead of inheriting the mirrored right-hand bone axes.
            bool bSolvedLeftHand = false;
            if (bWeaponHoldHasLeftIK && LeftUpperArmBoneIndex != INDEX_NONE && LeftLowerArmBoneIndex != INDEX_NONE && LeftHandBoneIndex != INDEX_NONE)
            {
                const FTransform LeftOffsetInRightHand = WeaponLeftHandIKLocal * WeaponHoldTransformLocal;
                const FTransform TargetLeftHandCS = LeftOffsetInRightHand * SolvedRightHandCS;
                const FVector LeftElbowPoleCS = (-RightCS * 0.65 - UpCS * 0.72 - FwdCS * 0.22).GetSafeNormal();

                const FVector WeaponRightCS = TargetRightHandRotCS.GetAxisY().GetSafeNormal();
                const FVector WeaponUpCS = TargetRightHandRotCS.GetAxisZ().GetSafeNormal();
                const FVector DesiredLeftPalmCS = (WeaponUpCS * 0.82 + WeaponRightCS * 0.57).GetSafeNormal();
                const FVector DesiredLeftFingerFwdCS = FVector::VectorPlaneProject(
                    DesiredBarrelDirCS * 0.48 + WeaponRightCS * 0.88, DesiredLeftPalmCS).GetSafeNormal();

                FQuat TargetLeftHandRotCS = TargetRightHandRotCS;
                FVector LocalFingerFwd, LocalTruePalm;
                if (!DesiredLeftFingerFwdCS.IsNearlyZero()
                    && ComputeHandAnatomicalLocalBasis(Output, CSPose, LeftHandBoneIndex, LeftFingerBones, false, LocalFingerFwd, LocalTruePalm))
                {
                    const FQuat LeftLocalBasis = FRotationMatrix::MakeFromXZ(LocalFingerFwd, LocalTruePalm).ToQuat();
                    const FQuat LeftDesiredBasisCS = FRotationMatrix::MakeFromXZ(DesiredLeftFingerFwdCS, DesiredLeftPalmCS).ToQuat();
                    TargetLeftHandRotCS = (LeftDesiredBasisCS * LeftLocalBasis.Inverse()).GetNormalized();
                }

                // Offset wrist slightly back from forend center so the palm center cradles underneath the handguard.
                const FVector TargetLeftWristPosCS = TargetLeftHandCS.GetLocation()
                    - DesiredLeftFingerFwdCS * 3.5
                    - DesiredLeftPalmCS * 1.4;

                FTransform SolvedLeftHandCS = FTransform::Identity;
                bSolvedLeftHand = SolveTwoBoneArmIKCS(
                    Output, CSPose,
                    LeftUpperArmBoneIndex, LeftLowerArmBoneIndex, LeftHandBoneIndex,
                    TargetLeftWristPosCS, TargetLeftHandRotCS, LeftElbowPoleCS,
                    Alpha, SolvedLeftHandCS);
            }

            // Refresh CSPose once from the solved arm+hand pose, then apply true-palm analytical finger grip IK.
            CSPose.InitPose(Output.Pose);
            ApplyFingerGripIKCS(
                Output, CSPose, RightHandBoneIndex, RightFingerBones,
                true, Alpha, RaisedAlpha,
                FMath::Clamp(SmoothedWeaponTriggerPullAlpha, 0.0f, 1.0f));
            if (bSolvedLeftHand)
            {
                ApplyFingerGripIKCS(
                    Output, CSPose, LeftHandBoneIndex, LeftFingerBones,
                    false, Alpha, RaisedAlpha, 0.0f);
            }
        }

        // Computes a hand's true anatomical (FingerForward, PalmNormal) vectors in hand-local space directly
        // from its knuckle geometry so both wrist orientation and finger curl are 100% invariant across rigs.
        static bool ComputeHandAnatomicalLocalBasis(
            const FPoseContext& Output,
            FCSPose<FCompactPose>& CSPose,
            const int32 HandMeshIdx,
            const int32 FingerBones[5][3],
            const bool bIsRightHand,
            FVector& OutLocalFingerFwd,
            FVector& OutLocalTruePalm)
        {
            const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
            const FCompactPoseBoneIndex HandIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(HandMeshIdx));
            if (HandIdx == INDEX_NONE) return false;

            const FTransform HandCS = CSPose.GetComponentSpaceTransform(HandIdx);
            const FVector HandPosCS = HandCS.GetLocation();

            FVector FingerFwdAccum = FVector::ZeroVector;
            int32 FingerFwdCount = 0;
            FVector IndexKnuckleCS = FVector::ZeroVector;
            FVector PinkyKnuckleCS = FVector::ZeroVector;
            bool bHasIndex = false;
            bool bHasPinky = false;

            for (int32 F = 1; F <= 4; ++F)
            {
                if (FingerBones[F][0] == INDEX_NONE) continue;
                const FCompactPoseBoneIndex ProxIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(FingerBones[F][0]));
                if (ProxIdx == INDEX_NONE) continue;
                const FVector KnucklePos = CSPose.GetComponentSpaceTransform(ProxIdx).GetLocation();
                const FVector Dir = (KnucklePos - HandPosCS).GetSafeNormal();
                if (!Dir.IsNearlyZero())
                {
                    FingerFwdAccum += Dir;
                    ++FingerFwdCount;
                }
                if (F == 1) { IndexKnuckleCS = KnucklePos; bHasIndex = true; }
                if (F == 4) { PinkyKnuckleCS = KnucklePos; bHasPinky = true; }
            }
            if (!bHasPinky && FingerBones[3][0] != INDEX_NONE)
            {
                const FCompactPoseBoneIndex RingIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(FingerBones[3][0]));
                if (RingIdx != INDEX_NONE)
                {
                    PinkyKnuckleCS = CSPose.GetComponentSpaceTransform(RingIdx).GetLocation();
                    bHasPinky = true;
                }
            }
            if (FingerFwdCount == 0 || !bHasIndex || !bHasPinky) return false;

            const FVector FingerFwdCS = (FingerFwdAccum / static_cast<double>(FingerFwdCount)).GetSafeNormal();
            const FVector IndexToPinkyCS = (PinkyKnuckleCS - IndexKnuckleCS).GetSafeNormal();
            // Right-hand palm normal = Cross(Pinky - Index, FingerFwd); left-hand is mirrored.
            const FVector TruePalmCS = (bIsRightHand
                ? FVector::CrossProduct(IndexToPinkyCS, FingerFwdCS)
                : FVector::CrossProduct(FingerFwdCS, IndexToPinkyCS)).GetSafeNormal();
            if (FingerFwdCS.IsNearlyZero() || TruePalmCS.IsNearlyZero()) return false;

            const FQuat InvHandRot = HandCS.GetRotation().Inverse();
            OutLocalFingerFwd = InvHandRot.RotateVector(FingerFwdCS).GetSafeNormal();
            OutLocalTruePalm = InvHandRot.RotateVector(TruePalmCS).GetSafeNormal();
            return !OutLocalFingerFwd.IsNearlyZero() && !OutLocalTruePalm.IsNearlyZero();
        }

        static void ApplyFingerGripIKCS(
            FPoseContext& Output,
            FCSPose<FCompactPose>& CSPose,
            const int32 HandMeshIdx,
            const int32 FingerBones[5][3],
            const bool bIsRightHand,
            const float HoldAlpha,
            const float RaisedAlpha,
            const float TriggerPullAlpha)
        {
            if (HoldAlpha <= 0.01f || HandMeshIdx == INDEX_NONE)
            {
                return;
            }
            const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
            const FCompactPoseBoneIndex HandIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(HandMeshIdx));
            if (HandIdx == INDEX_NONE)
            {
                return;
            }

            const FTransform HandCS = CSPose.GetComponentSpaceTransform(HandIdx);
            const FVector HandPosCS = HandCS.GetLocation();

            const TArray<FTransform>& RefBonePose = Bones.GetReferenceSkeleton().GetRefBonePose();
            auto GetRefLocalForCompact = [&](const FCompactPoseBoneIndex CompactIdx) -> FTransform
            {
                const int32 MeshIdx = Bones.MakeMeshPoseIndex(CompactIdx).GetInt();
                return RefBonePose.IsValidIndex(MeshIdx) ? RefBonePose[MeshIdx] : Output.Pose[CompactIdx];
            };
            // Helper: reconstruct a bone's reference-pose transform relative to HandIdx (walks metacarpals if present).
            auto GetRefTransformRelativeToHand = [&](const FCompactPoseBoneIndex TargetIdx) -> FTransform
            {
                FTransform Accum = FTransform::Identity;
                FCompactPoseBoneIndex Cur = TargetIdx;
                int32 Guard = 0;
                while (Cur != INDEX_NONE && Cur != HandIdx && Guard++ < 8)
                {
                    Accum = Accum * GetRefLocalForCompact(Cur);
                    Cur = Output.Pose.GetParentBoneIndex(Cur);
                }
                return Accum;
            };

            // Compute anatomical FingerFwd, IndexToPinky, and TruePalm from the STRAIGHT reference pose
            // transformed into the solved HandCS so animated finger curls never distort or twist the curl axis.
            FVector FingerFwdAccum = FVector::ZeroVector;
            int32 FingerFwdCount = 0;
            FVector IndexKnuckleCS = FVector::ZeroVector;
            FVector PinkyKnuckleCS = FVector::ZeroVector;
            bool bHasIndex = false;
            bool bHasPinky = false;

            for (int32 F = 1; F <= 4; ++F)
            {
                if (FingerBones[F][0] == INDEX_NONE) continue;
                const FCompactPoseBoneIndex ProxIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(FingerBones[F][0]));
                if (ProxIdx == INDEX_NONE) continue;
                const FTransform RefProxCS = GetRefTransformRelativeToHand(ProxIdx) * HandCS;
                const FVector KnucklePos = RefProxCS.GetLocation();
                const FVector Dir = (KnucklePos - HandPosCS).GetSafeNormal();
                if (!Dir.IsNearlyZero())
                {
                    FingerFwdAccum += Dir;
                    ++FingerFwdCount;
                }
                if (F == 1) { IndexKnuckleCS = KnucklePos; bHasIndex = true; }
                if (F == 4) { PinkyKnuckleCS = KnucklePos; bHasPinky = true; }
            }
            if (!bHasPinky && FingerBones[3][0] != INDEX_NONE)
            {
                const FCompactPoseBoneIndex RingIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(FingerBones[3][0]));
                if (RingIdx != INDEX_NONE)
                {
                    PinkyKnuckleCS = (GetRefTransformRelativeToHand(RingIdx) * HandCS).GetLocation();
                    bHasPinky = true;
                }
            }
            if (FingerFwdCount == 0 || !bHasIndex || !bHasPinky)
            {
                return;
            }

            const FVector FingerFwdCS = (FingerFwdAccum / static_cast<double>(FingerFwdCount)).GetSafeNormal();
            const FVector IndexToPinkyCS = (PinkyKnuckleCS - IndexKnuckleCS).GetSafeNormal();
            const FVector TruePalmCS = (bIsRightHand
                ? FVector::CrossProduct(IndexToPinkyCS, FingerFwdCS)
                : FVector::CrossProduct(FingerFwdCS, IndexToPinkyCS)).GetSafeNormal();
            FVector CurlAxisCS = FVector::VectorPlaneProject(IndexToPinkyCS, FingerFwdCS).GetSafeNormal();
            if (TruePalmCS.IsNearlyZero() || CurlAxisCS.IsNearlyZero())
            {
                return;
            }
            const FVector TestCurled = FQuat(CurlAxisCS, FMath::DegreesToRadians(18.0f)).RotateVector(FingerFwdCS);
            if (FVector::DotProduct(TestCurled - FingerFwdCS, TruePalmCS) < 0.0)
            {
                CurlAxisCS = -CurlAxisCS;
            }

            // Anatomically bounded per-phalanx curl angles (degrees) from the straight reference pose.
            // Total curl stays in ~95..135 deg so fingers wrap cleanly around the grip without self-intersection.
            float FingerAnglesDeg[5][3];
            if (bIsRightHand)
            {
                FingerAnglesDeg[0][0] = 18.0f; FingerAnglesDeg[0][1] = 14.0f; FingerAnglesDeg[0][2] = 10.0f;

                const float ReadyTrigger = FMath::Max(RaisedAlpha * 0.55f, TriggerPullAlpha);
                FingerAnglesDeg[1][0] = FMath::Lerp(12.0f, 36.0f, ReadyTrigger);
                FingerAnglesDeg[1][1] = FMath::Lerp(16.0f, 46.0f, ReadyTrigger);
                FingerAnglesDeg[1][2] = FMath::Lerp(10.0f, 24.0f, ReadyTrigger);

                FingerAnglesDeg[2][0] = 42.0f; FingerAnglesDeg[2][1] = 48.0f; FingerAnglesDeg[2][2] = 28.0f;
                FingerAnglesDeg[3][0] = 46.0f; FingerAnglesDeg[3][1] = 52.0f; FingerAnglesDeg[3][2] = 30.0f;
                FingerAnglesDeg[4][0] = 48.0f; FingerAnglesDeg[4][1] = 54.0f; FingerAnglesDeg[4][2] = 32.0f;
            }
            else
            {
                FingerAnglesDeg[0][0] = 16.0f; FingerAnglesDeg[0][1] = 12.0f; FingerAnglesDeg[0][2] = 8.0f;
                FingerAnglesDeg[1][0] = 32.0f; FingerAnglesDeg[1][1] = 38.0f; FingerAnglesDeg[1][2] = 22.0f;
                FingerAnglesDeg[2][0] = 36.0f; FingerAnglesDeg[2][1] = 42.0f; FingerAnglesDeg[2][2] = 24.0f;
                FingerAnglesDeg[3][0] = 38.0f; FingerAnglesDeg[3][1] = 44.0f; FingerAnglesDeg[3][2] = 26.0f;
                FingerAnglesDeg[4][0] = 40.0f; FingerAnglesDeg[4][1] = 46.0f; FingerAnglesDeg[4][2] = 28.0f;
            }

            // Compute a single consistent thumb opposition axis once from the reference thumb proximal bone
            // so all 3 thumb phalanges bend cleanly in the same plane without per-joint sign flips.
            FVector ThumbCurlAxisCS = FVector::CrossProduct(FingerFwdCS, TruePalmCS).GetSafeNormal();
            if (ThumbCurlAxisCS.IsNearlyZero())
            {
                ThumbCurlAxisCS = CurlAxisCS;
            }
            if (FingerBones[0][0] != INDEX_NONE)
            {
                const FCompactPoseBoneIndex ThumbProxIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(FingerBones[0][0]));
                if (ThumbProxIdx != INDEX_NONE)
                {
                    const FVector ThumbProxPosCS = (GetRefTransformRelativeToHand(ThumbProxIdx) * HandCS).GetLocation();
                    const FVector ThumbDir = (ThumbProxPosCS - HandPosCS).GetSafeNormal();
                    const FVector ToPalm = (IndexKnuckleCS - ThumbProxPosCS).GetSafeNormal() + TruePalmCS * 0.75;
                    const FVector TestThumb = FQuat(ThumbCurlAxisCS, FMath::DegreesToRadians(15.0f)).RotateVector(ThumbDir);
                    if (FVector::DotProduct(TestThumb - ThumbDir, ToPalm) < 0.0)
                    {
                        ThumbCurlAxisCS = -ThumbCurlAxisCS;
                    }
                }
            }

            for (int32 F = 0; F < 5; ++F)
            {
                const bool bIsThumb = (F == 0);
                const FVector ActiveAxisCS = bIsThumb ? ThumbCurlAxisCS : CurlAxisCS;
                FCompactPoseBoneIndex PrevBoneIdx(INDEX_NONE);
                FTransform PrevRefCS = FTransform::Identity;
                for (int32 P = 0; P < 3; ++P)
                {
                    const int32 BoneMeshIdx = FingerBones[F][P];
                    if (BoneMeshIdx == INDEX_NONE) continue;
                    const FCompactPoseBoneIndex BoneIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(BoneMeshIdx));
                    if (BoneIdx == INDEX_NONE) continue;
                    const FCompactPoseBoneIndex ParentIdx = Output.Pose.GetParentBoneIndex(BoneIdx);
                    if (ParentIdx == INDEX_NONE) continue;

                    const FTransform RefLocal = GetRefLocalForCompact(BoneIdx);
                    const FTransform ParentRefCS = (PrevBoneIdx != INDEX_NONE && ParentIdx == PrevBoneIdx)
                        ? PrevRefCS
                        : (GetRefTransformRelativeToHand(ParentIdx) * HandCS);
                    const FTransform BoneRefCS = RefLocal * ParentRefCS;

                    const float AngleRad = FMath::DegreesToRadians(FingerAnglesDeg[F][P]);
                    const FQuat DeltaCS(ActiveAxisCS, AngleRad);
                    const FQuat TargetBoneRotCS = (DeltaCS * BoneRefCS.GetRotation()).GetNormalized();
                    const FQuat TargetLocalRot = (ParentRefCS.GetRotation().Inverse() * TargetBoneRotCS).GetNormalized();
                    if (!TargetLocalRot.ContainsNaN())
                    {
                        const FQuat BlendedLocalRot = FQuat::Slerp(
                            Output.Pose[BoneIdx].GetRotation(), TargetLocalRot, FMath::Clamp(HoldAlpha, 0.0f, 1.0f)).GetNormalized();
                        Output.Pose[BoneIdx].SetRotation(BlendedLocalRot);
                    }
                    PrevBoneIdx = BoneIdx;
                    PrevRefCS = FTransform(TargetBoneRotCS, BoneRefCS.GetLocation(), BoneRefCS.GetScale3D());
                }
            }
        }

        void BlendUpperBodyPoseInto(FPoseContext& BasePose, const FPoseContext& UpperPose, const float Alpha) const
        {
            const float ClampedAlpha = FMath::Clamp(Alpha, 0.0f, 1.0f);
            if (ClampedAlpha <= KINDA_SMALL_NUMBER || UpperBodyMaskByMeshBone.IsEmpty())
            {
                return;
            }
            const FBoneContainer& Bones = BasePose.Pose.GetBoneContainer();
            for (const FCompactPoseBoneIndex CompactIdx : BasePose.Pose.ForEachBoneIndex())
            {
                const int32 MeshIdx = Bones.MakeMeshPoseIndex(CompactIdx).GetInt();
                if (!UpperBodyMaskByMeshBone.IsValidIndex(MeshIdx) || !UpperBodyMaskByMeshBone[MeshIdx])
                {
                    continue;
                }
                const float BoneAlpha = (MeshIdx == UpperBodyRootBoneIndex) ? (ClampedAlpha * 0.75f) : ClampedAlpha;
                FTransform Blended;
                Blended.Blend(BasePose.Pose[CompactIdx], UpperPose.Pose[CompactIdx], BoneAlpha);
                Blended.NormalizeRotation();
                BasePose.Pose[CompactIdx] = Blended;
            }
        }

        void ApplyProceduralUpperBodyLean(FPoseContext& Output) const
        {
            const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
            FCSPose<FCompactPose> CSPose;
            CSPose.InitPose(Output.Pose);

            const FVector UpAxisCS = FVector::UpVector;
            const FVector RightAxisCS = FVector::CrossProduct(UpAxisCS, LeanForwardAxisCS).GetSafeNormal();

            // 1. Rotate lower body (pelvis) along travel/jump direction plus procedural turn-in-place hip lag.
            const float ProceduralTurnPelvisLagDeg = -SmoothedTurnSignedWeight * 10.0f;
            const float CombinedPelvisYawDeg = FMath::Clamp(SmoothedLowerBodyTravelYawDeg + ProceduralTurnPelvisLagDeg, -85.0f, 85.0f);
            float AppliedPelvisYawRad = 0.0f;
            if (FMath::Abs(CombinedPelvisYawDeg) > 0.15f && PelvisBoneIndex != INDEX_NONE)
            {
                const FCompactPoseBoneIndex PelvisCompact = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(PelvisBoneIndex));
                if (PelvisCompact != INDEX_NONE)
                {
                    const FCompactPoseBoneIndex PelvisParent = Output.Pose.GetParentBoneIndex(PelvisCompact);
                    const FTransform PelvisParentCS = (PelvisParent != INDEX_NONE)
                        ? CSPose.GetComponentSpaceTransform(PelvisParent)
                        : FTransform::Identity;
                    const FVector LocalPelvisUp = PelvisParentCS.InverseTransformVectorNoScale(UpAxisCS).GetSafeNormal();
                    if (!LocalPelvisUp.ContainsNaN() && !LocalPelvisUp.IsNearlyZero())
                    {
                        const float PelvisYawRad = FMath::DegreesToRadians(CombinedPelvisYawDeg);
                        const FQuat PelvisDelta(LocalPelvisUp, PelvisYawRad);
                        const FQuat NewPelvisRot = (PelvisDelta * Output.Pose[PelvisCompact].GetRotation()).GetNormalized();
                        if (!NewPelvisRot.ContainsNaN())
                        {
                            Output.Pose[PelvisCompact].SetRotation(NewPelvisRot);
                            AppliedPelvisYawRad = PelvisYawRad;
                        }
                    }
                }
            }

            const int32 NumSpine = SpineLeanBoneIndices.Num();
            if (NumSpine <= 0)
            {
                return;
            }

            // 2. Compute waist/upper-body aim yaw & pitch rotation:
            //    - UpperBodyAimAlpha (backward locomotion or aiming with an aim-requiring weapon):
            //      neutralizes baked clip torso twist and locks upper body squarely to the aim direction.
            //    - WaistAimAlpha (general aiming / gaze-lock):
            //      rotates waist/spine smoothly toward the aim look direction (yaw + pitch).
            const float EffectiveAimAlpha = FMath::Max(SmoothedUpperBodyAimAlpha, SmoothedWaistAimAlpha);
            float AimYawCorrectionRad = 0.0f;
            float AimPitchCorrectionRad = 0.0f;
            if (EffectiveAimAlpha > 0.01f || FMath::Abs(AppliedPelvisYawRad) > 1e-4f)
            {
                // Only neutralize baked chest yaw when actively aiming a weapon that overrides upper-body pose.
                // Both forward and backward (standing/crouch) locomotion clips counter-rotate neck/head against
                // their baked spine twist; subtracting BakedChestYawRad when unarmed pulls the head off-center left.
                const float TwistNeutralizeAlpha = bWeaponAimActive ? SmoothedUpperBodyAimAlpha : 0.0f;
                float BakedChestYawRad = 0.0f;
                if (TwistNeutralizeAlpha > 0.01f && bHasCachedRefUpperChestRot)
                {
                    const FCompactPoseBoneIndex TopSpineCompact = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(SpineLeanBoneIndices.Last()));
                    if (TopSpineCompact != INDEX_NONE)
                    {
                        const FQuat CurrChestRotCS = CSPose.GetComponentSpaceTransform(TopSpineCompact).GetRotation().GetNormalized();
                        const FQuat RelFromRef = (CurrChestRotCS * CachedRefUpperChestRotCS.Inverse()).GetNormalized();
                        const FVector CurrentChestFwdCS = FVector::VectorPlaneProject(
                            RelFromRef.RotateVector(LeanForwardAxisCS), UpAxisCS).GetSafeNormal();
                        if (!CurrentChestFwdCS.IsNearlyZero() && !RightAxisCS.IsNearlyZero())
                        {
                            const double CosY = FVector::DotProduct(CurrentChestFwdCS, LeanForwardAxisCS);
                            const double SinY = FVector::DotProduct(CurrentChestFwdCS, RightAxisCS);
                            BakedChestYawRad = static_cast<float>(FMath::Atan2(SinY, CosY));
                        }
                    }
                }

                const float TargetAimYawRad = FMath::DegreesToRadians(FMath::Clamp(SmoothedAimYawDeg, -75.0f, 75.0f));
                const float NeutralizeTwistRad = BakedChestYawRad * TwistNeutralizeAlpha;
                const float DesiredYawRad = TargetAimYawRad * EffectiveAimAlpha - NeutralizeTwistRad - AppliedPelvisYawRad;
                AimYawCorrectionRad = FMath::Clamp(
                    FMath::UnwindRadians(DesiredYawRad),
                    -FMath::DegreesToRadians(110.0f),
                    FMath::DegreesToRadians(110.0f));

                const float PitchAuthority = FMath::Lerp(0.72f, 0.88f, SmoothedUpperBodyAimAlpha);
                AimPitchCorrectionRad = FMath::DegreesToRadians(FMath::Clamp(SmoothedAimPitchDeg, -55.0f, 55.0f))
                    * (EffectiveAimAlpha * PitchAuthority);
            }
            // Procedural turn-in-place upper-body lead and subtle weight-shift roll.
            const float AbsTurnSigned = FMath::Abs(SmoothedTurnSignedWeight);
            if (AbsTurnSigned > 0.01f)
            {
                AimYawCorrectionRad += FMath::DegreesToRadians(SmoothedTurnSignedWeight * 12.0f);
            }
            const float ActiveTurnPhaseTime = (SmoothedTurnLeftWeight >= SmoothedTurnRightWeight)
                ? TurnLeftCycleTime
                : TurnRightCycleTime;
            const float TurnWeightShiftDeg = (AbsTurnSigned > 0.01f)
                ? (FMath::Sin(ActiveTurnPhaseTime * TWO_PI * 1.15f) * 2.2f * AbsTurnSigned) : 0.0f;

            const float PerBoneLeanRad = FMath::DegreesToRadians((SmoothedTurnLeanDeg + TurnWeightShiftDeg) / static_cast<float>(NumSpine));
            const float PerBoneYawRad = AimYawCorrectionRad / static_cast<float>(NumSpine);
            const float PerBonePitchRad = AimPitchCorrectionRad / static_cast<float>(NumSpine);
            const bool bApplyLean = FMath::Abs(SmoothedTurnLeanDeg + TurnWeightShiftDeg) > 0.15f;
            const bool bApplyAim = (FMath::Abs(PerBoneYawRad) > 1e-4f || FMath::Abs(PerBonePitchRad) > 1e-4f);

            // Spine parents inherit AppliedPelvisYawRad around UpAxisCS; account for it in ParentCS with zero extra CSPose rebuild.
            const FQuat PelvisRotCS = (FMath::Abs(AppliedPelvisYawRad) > 1e-4f)
                ? FQuat(UpAxisCS, AppliedPelvisYawRad)
                : FQuat::Identity;

            for (const int32 MeshBoneIdx : SpineLeanBoneIndices)
            {
                const FCompactPoseBoneIndex BoneIndex = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(MeshBoneIdx));
                if (BoneIndex == INDEX_NONE)
                {
                    continue;
                }
                const FCompactPoseBoneIndex ParentIndex = Output.Pose.GetParentBoneIndex(BoneIndex);
                FTransform ParentCS = (ParentIndex != INDEX_NONE)
                    ? CSPose.GetComponentSpaceTransform(ParentIndex)
                    : FTransform::Identity;
                if (FMath::Abs(AppliedPelvisYawRad) > 1e-4f)
                {
                    ParentCS.SetRotation((PelvisRotCS * ParentCS.GetRotation()).GetNormalized());
                }

                FQuat CombinedLocalDelta = FQuat::Identity;
                if (bApplyLean)
                {
                    const FVector LocalFwdAxis = ParentCS.InverseTransformVectorNoScale(LeanForwardAxisCS).GetSafeNormal();
                    if (!LocalFwdAxis.ContainsNaN() && !LocalFwdAxis.IsNearlyZero())
                    {
                        CombinedLocalDelta = FQuat(LocalFwdAxis, -PerBoneLeanRad) * CombinedLocalDelta;
                    }
                }
                if (bApplyAim)
                {
                    if (FMath::Abs(PerBoneYawRad) > 1e-4f)
                    {
                        const FVector LocalUpAxis = ParentCS.InverseTransformVectorNoScale(UpAxisCS).GetSafeNormal();
                        if (!LocalUpAxis.ContainsNaN() && !LocalUpAxis.IsNearlyZero())
                        {
                            CombinedLocalDelta = FQuat(LocalUpAxis, PerBoneYawRad) * CombinedLocalDelta;
                        }
                    }
                    if (FMath::Abs(PerBonePitchRad) > 1e-4f && !RightAxisCS.IsNearlyZero())
                    {
                        const FVector LocalRightAxis = ParentCS.InverseTransformVectorNoScale(RightAxisCS).GetSafeNormal();
                        if (!LocalRightAxis.ContainsNaN() && !LocalRightAxis.IsNearlyZero())
                        {
                            CombinedLocalDelta = FQuat(LocalRightAxis, -PerBonePitchRad) * CombinedLocalDelta;
                        }
                    }
                }
                const FQuat NewLocalRot = (CombinedLocalDelta * Output.Pose[BoneIndex].GetRotation()).GetNormalized();
                if (!NewLocalRot.ContainsNaN())
                {
                    Output.Pose[BoneIndex].SetRotation(NewLocalRot);
                }
            }
        }

        void RebuildHairTopology(const USkeletalMesh* Asset, const UPhysicsAsset* PhysAsset)
        {
            CachedHairMeshAsset = Asset;
            CachedHairPhysicsAsset = PhysAsset;
            HairNodes.Reset();
            HairAnchors.Reset();
            HairPinnedPivots.Reset();
            HairColliders.Reset();
            bHasPrevHairMeshPos = false;
            bHasPreviousEvaluationTime = false;
            if (!IsValid(Asset)) return;

            const FReferenceSkeleton& Ref = Asset->GetRefSkeleton();
            const int32 NumBones = Ref.GetNum();
            // A non-hair bone, an unsimulated hair anchor, and a simulated node have distinct IDs.
            // After collider selection this table also carries the nearest simulated ancestor.
            constexpr int32 NonHairBone = -2;
            TArray<int32> HairNodeByBone;
            HairNodeByBone.Init(NonHairBone, NumBones);

            for (int32 BoneIdx = 0; BoneIdx < NumBones; ++BoneIdx)
            {
                const FName BoneName = Ref.GetBoneName(BoneIdx);
                const int32 ParentIdx = Ref.GetParentIndex(BoneIdx);
                const bool bParentIsAnimPhysics = ParentIdx >= 0 && ParentIdx < BoneIdx && HairNodeByBone[ParentIdx] != NonHairBone;
                if (bParentIsAnimPhysics || HairBonePolicy::IsAnimationPhysicsRoot(BoneName)) HairNodeByBone[BoneIdx] = INDEX_NONE;
            }

            // Populate real body/head colliders from the character's PhysicsAsset (Spheres, Capsules, Boxes).
            if (IsValid(PhysAsset))
            {
                for (const TObjectPtr<USkeletalBodySetup>& BodySetupPtr : PhysAsset->SkeletalBodySetups)
                {
                    const USkeletalBodySetup* BodySetup = BodySetupPtr.Get();
                    if (!IsValid(BodySetup)) continue;
                    const int32 BoneIdx = Ref.FindBoneIndex(BodySetup->BoneName);
                    if (!HairNodeByBone.IsValidIndex(BoneIdx) || HairNodeByBone[BoneIdx] != NonHairBone) continue;

                    const FKAggregateGeom& Agg = BodySetup->AggGeom;
                    for (const FKSphereElem& Elem : Agg.SphereElems)
                    {
                        if (!FMath::IsFinite(Elem.Radius) || Elem.Radius <= 0.25f) continue;
                        FHairColliderPrimitive Prim;
                        Prim.MeshBoneIndex = BoneIdx;
                        Prim.Shape = EHairColliderShape::Sphere;
                        Prim.LocalOffset = Elem.Center;
                        Prim.Radius = Elem.Radius;
                        HairColliders.Add(Prim);
                    }
                    for (const FKSphylElem& Elem : Agg.SphylElems)
                    {
                        if (!FMath::IsFinite(Elem.Radius) || Elem.Radius <= 0.25f) continue;
                        FHairColliderPrimitive Prim;
                        Prim.MeshBoneIndex = BoneIdx;
                        Prim.Shape = EHairColliderShape::Capsule;
                        Prim.LocalOffset = Elem.Center;
                        Prim.LocalRotation = Elem.Rotation.Quaternion();
                        Prim.LocalHalfExtents = FVector(0.0, 0.0, FMath::Max(0.0f, Elem.Length * 0.5f));
                        Prim.Radius = Elem.Radius;
                        HairColliders.Add(Prim);
                    }
                    for (const FKBoxElem& Elem : Agg.BoxElems)
                    {
                        const FVector Half(Elem.X * 0.5f, Elem.Y * 0.5f, Elem.Z * 0.5f);
                        if (Half.ContainsNaN() || Half.GetMin() <= 0.25) continue;
                        FHairColliderPrimitive Prim;
                        Prim.MeshBoneIndex = BoneIdx;
                        Prim.Shape = EHairColliderShape::Box;
                        Prim.LocalOffset = Elem.Center;
                        Prim.LocalRotation = Elem.Rotation.Quaternion();
                        Prim.LocalHalfExtents = Half;
                        Prim.Radius = 0.0f;
                        HairColliders.Add(Prim);
                    }
                }
            }

            // Fallback approximate body spheres only when the mesh has no PhysicsAsset primitives.
            if (HairColliders.IsEmpty())
            {
                for (int32 BoneIdx = 0; BoneIdx < NumBones; ++BoneIdx)
                {
                    if (HairNodeByBone[BoneIdx] != NonHairBone) continue;
                    const FString Lower = Ref.GetBoneName(BoneIdx).ToString().ToLower();
                    FHairColliderPrimitive Prim;
                    Prim.MeshBoneIndex = BoneIdx;
                    Prim.Shape = EHairColliderShape::Sphere;
                    if (Lower == TEXT("head") || Lower.EndsWith(TEXT(":head")) || Lower.EndsWith(TEXT("_head")))
                    {
                        Prim.LocalOffset = FVector(0.0, 0.0, 6.0);
                        Prim.Radius = 11.0f;
                        HairColliders.Add(Prim);
                    }
                    else if (Lower == TEXT("neck") || Lower.EndsWith(TEXT(":neck")) || Lower.EndsWith(TEXT("_neck")))
                    {
                        Prim.Radius = 7.0f;
                        HairColliders.Add(Prim);
                    }
                    else if (Lower.Contains(TEXT("spine2")) || Lower.Contains(TEXT("spine_03")) || Lower.Contains(TEXT("chest")) || Lower.Contains(TEXT("upperchest")))
                    {
                        Prim.LocalOffset = FVector(0.0, 0.0, 4.0);
                        Prim.Radius = 13.5f;
                        HairColliders.Add(Prim);
                    }
                    else if (Lower.Contains(TEXT("clavicle")) || Lower.Contains(TEXT("shoulder")))
                    {
                        Prim.Radius = 8.0f;
                        HairColliders.Add(Prim);
                    }
                }
            }

            // Build topological hair simulation chain (parents always appear before children in RefSkeleton).
            for (int32 BoneIdx = 0; BoneIdx < NumBones; ++BoneIdx)
            {
                if (HairNodeByBone[BoneIdx] == NonHairBone) continue;
                const int32 ParentIdx = Ref.GetParentIndex(BoneIdx);
                if (ParentIdx < 0 || ParentIdx >= BoneIdx) continue;
                // Propagate through zero-length helpers and holder bones. Descendants can obtain
                // their nearest simulated ancestor in constant time even for deeply nested rigs.
                const int32 SimulatedParent = FMath::Max<int32>(HairNodeByBone[ParentIdx], INDEX_NONE);
                HairNodeByBone[BoneIdx] = SimulatedParent;
                // Holder bones (e.g. hairRoot, dynRoot, rig:Hair_Root) AND the direct first child
                // under each dynamic root stay pinned at their exact authored attachment position.
                // Descendants (ChainDepth >= 0 below the pinned first child) swing from that fixed pivot,
                // while the pinned first child rotates smoothly in place without translating off its anchor.
                if (HairBonePolicy::IsHolderRoot(Ref.GetBoneName(BoneIdx))
                    || HairBonePolicy::IsHolderRoot(Ref.GetBoneName(ParentIdx)))
                {
                    continue;
                }
                const FTransform& RefLocal = Ref.GetRefBonePose()[BoneIdx];
                const float BoneLen = static_cast<float>(RefLocal.GetLocation().Size());
                if (!FMath::IsFinite(BoneLen) || BoneLen < 0.25f) continue;

                FHairAnimNode Node;
                Node.MeshBoneIndex = BoneIdx;
                Node.ParentMeshBoneIndex = ParentIdx;
                Node.ParentNodeIndex = SimulatedParent;
                Node.ChainDepth = SimulatedParent != INDEX_NONE ? HairNodes[SimulatedParent].ChainDepth + 1 : 0;
                if (SimulatedParent == INDEX_NONE)
                {
                    // Multiple strands often share a single hairRoot/scalp anchor.
                    Node.AnchorIndex = HairAnchors.IndexOfByPredicate([ParentIdx](const FHairAnchor& Anchor)
                        { return Anchor.MeshBoneIndex == ParentIdx; });
                    if (Node.AnchorIndex == INDEX_NONE)
                    {
                        FHairAnchor Anchor;
                        Anchor.MeshBoneIndex = ParentIdx;
                        Node.AnchorIndex = HairAnchors.Add(Anchor);
                    }
                }
                const int32 NewNodeIdx = HairNodes.Add(Node);
                HairNodeByBone[BoneIdx] = NewNodeIdx;
                if (SimulatedParent == INDEX_NONE && ParentIdx >= 0)
                {
                    const int32 GrandParentIdx = Ref.GetParentIndex(ParentIdx);
                    if (GrandParentIdx >= 0 && HairBonePolicy::IsHolderRoot(Ref.GetBoneName(GrandParentIdx)))
                    {
                        const bool bAlreadyPinned = HairPinnedPivots.ContainsByPredicate([ParentIdx](const FHairPinnedRootPivot& P)
                            { return P.MeshBoneIndex == ParentIdx; });
                        if (!bAlreadyPinned)
                        {
                            FHairPinnedRootPivot Pivot;
                            Pivot.MeshBoneIndex = ParentIdx;
                            Pivot.FirstChildNodeIndex = NewNodeIdx;
                            HairPinnedPivots.Add(Pivot);
                        }
                    }
                }
            }
        }

        void SimulateHairInPose(FPoseContext& Output)
        {
            if (HairNodes.IsEmpty()) return;
            const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
            FCSPose<FCompactPose> AnimatedPose;
            AnimatedPose.InitPose(Output.Pose);

            struct FWorldCollider
            {
                EHairColliderShape Shape = EHairColliderShape::Sphere;
                FVector PointA = FVector::ZeroVector;
                FVector PointB = FVector::ZeroVector;
                FQuat WorldRot = FQuat::Identity;
                FVector HalfExtents = FVector::ZeroVector;
                double Radius = 0.0;
            };
            TArray<FWorldCollider, TInlineAllocator<24>> WorldColliders;
            for (const FHairColliderPrimitive& Col : HairColliders)
            {
                const FCompactPoseBoneIndex Index = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Col.MeshBoneIndex));
                if (Index == INDEX_NONE) continue;
                const FTransform BoneWS = Col.bHasRagdollPose ? Col.RagdollBoneWS
                    : AnimatedPose.GetComponentSpaceTransform(Index) * HairMeshWorldTransform;
                if (BoneWS.ContainsNaN()) continue;
                const double UniformScale = BoneWS.GetScale3D().GetAbsMax();
                if (UniformScale < UE_SMALL_NUMBER) continue;

                FWorldCollider WC;
                WC.Shape = Col.Shape;
                if (Col.Shape == EHairColliderShape::Sphere)
                {
                    WC.PointA = BoneWS.TransformPosition(Col.LocalOffset);
                    WC.Radius = static_cast<double>(Col.Radius) * UniformScale;
                }
                else if (Col.Shape == EHairColliderShape::Capsule)
                {
                    const FVector LocalAxis = Col.LocalRotation.RotateVector(FVector(0.0, 0.0, Col.LocalHalfExtents.Z));
                    WC.PointA = BoneWS.TransformPosition(Col.LocalOffset - LocalAxis);
                    WC.PointB = BoneWS.TransformPosition(Col.LocalOffset + LocalAxis);
                    WC.Radius = static_cast<double>(Col.Radius) * UniformScale;
                }
                else
                {
                    WC.PointA = BoneWS.TransformPosition(Col.LocalOffset);
                    WC.WorldRot = (BoneWS.GetRotation() * Col.LocalRotation).GetNormalized();
                    WC.HalfExtents = Col.LocalHalfExtents * BoneWS.GetScale3D().GetAbs();
                }
                WorldColliders.Add(WC);
            }

            const int32 Substeps = V3DHairSimulation::SubstepCount(HairDeltaSeconds);
            const double Dt = Substeps > 0 ? static_cast<double>(HairDeltaSeconds) / Substeps : 0.0;
            const double Underwater = FMath::Clamp(static_cast<double>(HairUnderwaterAlpha), 0.0, 1.0);
            // Underwater physics: strong buoyancy reduces effective gravity, high viscous drag
            // lowers spring frequency and caps angular/linear flutter while swimming or turning.
            const double EffectiveGravity = FMath::Lerp(680.0, 45.0, Underwater);
            const FVector BaseAccelerationWS = HairGravityDirWS * EffectiveGravity;
            V3DHairSimulation::FCriticalStep IntegrationByDepth[5];
            double MaxConeByDepth[5];
            double MaxStepAngleByDepth[5];
            double CosMaxStepAngleByDepth[5];
            for (int32 Depth = 0; Depth < 5; ++Depth)
            {
                const double Alpha = static_cast<double>(Depth) / 4.0;
                const double AirFreq = FMath::Lerp(5.4, 3.0, Alpha);
                const double WaterFreq = FMath::Lerp(2.2, 1.25, Alpha);
                const double AirConeDeg = FMath::Lerp(38.0, 62.0, Alpha);
                const double WaterConeDeg = FMath::Lerp(40.0, 64.0, Alpha);
                IntegrationByDepth[Depth] = V3DHairSimulation::MakeCriticalStep(
                    FMath::Lerp(AirFreq, WaterFreq, Underwater), Dt);
                MaxConeByDepth[Depth] = FMath::DegreesToRadians(FMath::Lerp(AirConeDeg, WaterConeDeg, Underwater));
                // Cap underwater angular slew rate (~75..125 deg/s) so swim strokes never whip strands.
                const double WaterMaxAngSpeedRad = FMath::Lerp(2.15, 1.30, Alpha);
                const double StepAngle = Underwater > KINDA_SMALL_NUMBER
                    ? FMath::Lerp(PI, WaterMaxAngSpeedRad * Dt, Underwater) : PI;
                MaxStepAngleByDepth[Depth] = StepAngle;
                CosMaxStepAngleByDepth[Depth] = FMath::Cos(StepAngle);
            }
            for (FHairAnimNode& Node : HairNodes) Node.bSolvedThisEvaluation = false;

            // Reference-skeleton order is parent-first. Write only local hair transforms,
            // preserving every animated body bone and authored local scale.
            for (FHairAnimNode& Node : HairNodes)
            {
                const FCompactPoseBoneIndex BoneIndex = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Node.MeshBoneIndex));
                const FCompactPoseBoneIndex ParentIndex = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Node.ParentMeshBoneIndex));
                if (BoneIndex == INDEX_NONE || ParentIndex == INDEX_NONE)
                {
                    Node.bInitialized = false; // LOD return must not resurrect stale inertia.
                    continue;
                }
                const FHairAnimNode* ParentNode = HairNodes.IsValidIndex(Node.ParentNodeIndex)
                    ? &HairNodes[Node.ParentNodeIndex] : nullptr;
                const FHairAnchor* AnchorSnapshot = HairAnchors.IsValidIndex(Node.AnchorIndex) ? &HairAnchors[Node.AnchorIndex] : nullptr;
                FTransform ParentWS = AnchorSnapshot && AnchorSnapshot->bHasRagdollPose ? AnchorSnapshot->RagdollWorld
                    : AnimatedPose.GetComponentSpaceTransform(ParentIndex) * HairMeshWorldTransform;
                if (ParentNode && ParentNode->bSolvedThisEvaluation)
                {
                    const FCompactPoseBoneIndex AncestorIndex = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(ParentNode->MeshBoneIndex));
                    FCompactPoseBoneIndex Current = ParentIndex;
                    FTransform Intermediate = FTransform::Identity;
                    while (Current != INDEX_NONE && Current != AncestorIndex)
                    {
                        Intermediate = Intermediate * Output.Pose[Current];
                        const FCompactPoseBoneIndex Next = Output.Pose.GetParentBoneIndex(Current);
                        if (Next.GetInt() >= Current.GetInt()) break;
                        Current = Next;
                    }
                    if (Current == AncestorIndex && AncestorIndex != INDEX_NONE)
                        ParentWS = Intermediate * ParentNode->SolvedBoneWS;
                }
                const FTransform Local = Output.Pose[BoneIndex];
                Node.AuthoredLocal = Local;
                const FTransform AuthoredBoneWS = Local * ParentWS;
                const FVector RestOffset = AuthoredBoneWS.GetLocation() - ParentWS.GetLocation();
                const double Length = RestOffset.Size();
                if (ParentWS.ContainsNaN() || AuthoredBoneWS.ContainsNaN() || !FMath::IsFinite(Length)
                    || Length < 0.25 || ParentWS.GetScale3D().GetAbsMin() < UE_SMALL_NUMBER)
                {
                    Node.bInitialized = false;
                    continue;
                }

                const bool bReset = !Node.bInitialized || bHairTeleported || Node.SimPosWS.ContainsNaN()
                    || Node.VelocityWS.ContainsNaN()
                    || (ParentWS.GetLocation() - Node.PreviousParentWS.GetLocation()).SizeSquared() > FMath::Square(160.0)
                    || FMath::Abs(ParentWS.GetRotation() | Node.PreviousParentWS.GetRotation()) < 0.5;
                if (bReset)
                {
                    Node.SimPosWS = AuthoredBoneWS.GetLocation();
                    Node.VelocityWS = FVector::ZeroVector;
                    Node.PreviousParentWS = ParentWS;
                    Node.bInitialized = true;
                }

                const int32 Depth = FMath::Clamp(Node.ChainDepth, 0, 4);
                const double DepthAlpha = static_cast<double>(Depth) / 4.0;
                const FVector FrameParentDelta = ParentWS.GetLocation() - Node.PreviousParentWS.GetLocation();
                const FVector RawParentVelocity = HairDeltaSeconds > UE_SMALL_NUMBER
                    ? (FrameParentDelta / HairDeltaSeconds)
                    : FVector::ZeroVector;
                const double ParentSpeed = RawParentVelocity.Size();
                // Translational-lockstep simulation: carry 100% of parent translation into SimPosWS
                // and treat Node.VelocityWS strictly as relative velocity to the anchor. As speed
                // increases, smoothly attenuate hair sway amplitude so low/medium speeds stay silky
                // and bouncy while high speeds remain calm and completely jitter-free.
                if (!bReset)
                {
                    Node.SimPosWS += FrameParentDelta;
                }
                const FVector ParentVelocity = FVector::ZeroVector;
                FVector SegmentDir = RestOffset / Length;
                const bool bNodeRagdoll = bHairRagdollActive || (AnchorSnapshot && AnchorSnapshot->bHasRagdollPose);
                const double ParentMoveAtten = bNodeRagdoll ? 0.0 : (1.0 / (1.0 + ParentSpeed * 0.008));
                const double HighSpeedRatio = bNodeRagdoll ? 0.0 : FMath::SmoothStep(180.0, 720.0, ParentSpeed);
                const double SpeedSwayAtten = bNodeRagdoll ? 0.0 : FMath::Lerp(1.0, 0.24, HighSpeedRatio);
                const double MaxCone = MaxConeByDepth[Depth] * FMath::Lerp(1.0, 0.36, HighSpeedRatio * (1.0 - Underwater));
                const double EffectiveCosCone = FMath::Cos(MaxCone);
                const double AirBaseFreq = bNodeRagdoll
                    ? FMath::Lerp(3.2, 2.0, DepthAlpha)
                    : FMath::Lerp(5.4, 3.0, DepthAlpha);
                const double SpeedAdjustedAirFreq = AirBaseFreq * FMath::Lerp(1.0, 1.30, HighSpeedRatio);
                const V3DHairSimulation::FCriticalStep NodeIntegration = (Underwater > KINDA_SMALL_NUMBER)
                    ? IntegrationByDepth[Depth]
                    : V3DHairSimulation::MakeCriticalStep(SpeedAdjustedAirFreq, Dt);
                const FVector ClampedAirWakeVel = bNodeRagdoll
                    ? FVector::ZeroVector
                    : (RawParentVelocity.GetClampedToMaxSize(360.0) * SpeedSwayAtten);
                const FVector ClampedWaterWakeVel = bNodeRagdoll
                    ? FVector::ZeroVector
                    : RawParentVelocity.GetClampedToMaxSize(140.0);
                const double AirMaxStepAngle = bNodeRagdoll
                    ? 0.045
                    : FMath::Lerp(0.30, 0.09, HighSpeedRatio);
                const double CosAirMaxStepAngle = FMath::Cos(AirMaxStepAngle);
                const FVector CurrentAnchor = ParentWS.GetLocation();
                const FQuat PrevParentRot = Node.PreviousParentWS.GetRotation();
                const FQuat CurrParentRot = ParentWS.GetRotation();
                const FVector CurrParentScale = ParentWS.GetScale3D();
                const double AirDragRate = bNodeRagdoll
                    ? 9.5
                    : FMath::Lerp(0.75, 3.2, HighSpeedRatio);
                const double RelDragDecay = FMath::Exp(-FMath::Lerp(AirDragRate, 7.5, Underwater) * Dt);
                const double MaxRelSpeed = bNodeRagdoll
                    ? 90.0
                    : FMath::Lerp(FMath::Lerp(520.0, 150.0, HighSpeedRatio), 65.0, Underwater);
                const double MaxRelSpeedSq = MaxRelSpeed * MaxRelSpeed;
                for (int32 Step = 0; !bReset && Step < Substeps; ++Step)
                {
                    FVector PrevStepDir = (Node.SimPosWS - CurrentAnchor).GetSafeNormal();
                    const float StepAlpha = static_cast<float>(Step + 1) / static_cast<float>(Substeps);
                    const FQuat StepRot = FQuat::Slerp(PrevParentRot, CurrParentRot, StepAlpha).GetNormalized();
                    const FTransform StepParent(StepRot, CurrentAnchor, CurrParentScale);
                    const FVector Anchor = CurrentAnchor;
                    const FVector Target = StepParent.TransformPosition(Local.GetLocation());
                    const FVector RestDir = (Target - Anchor).GetSafeNormal();
                    if (PrevStepDir.IsNearlyZero()) PrevStepDir = RestDir;
                    FVector StepAccelWS = BaseAccelerationWS;
                    if (Underwater > KINDA_SMALL_NUMBER)
                    {
                        const double Phase = HairSimTimeSeconds * 0.72
                            + static_cast<double>(Node.MeshBoneIndex) * 0.47
                            + static_cast<double>(Depth) * 0.65;
                        const double SwayAmp = FMath::Lerp(14.0, 30.0, DepthAlpha)
                            * Underwater * ParentMoveAtten;
                        StepAccelWS += FVector(
                            FMath::Sin(Phase) * SwayAmp,
                            FMath::Cos(Phase * 0.83) * SwayAmp,
                            FMath::Sin(Phase * 0.57 + 1.1) * (SwayAmp * 0.5));
                        StepAccelWS -= ClampedWaterWakeVel * (0.35 * Underwater);
                    }
                    else
                    {
                        // Smooth aerodynamic trail scaled by speed-attenuated sway so walking flows freely
                        // while high-speed movement settles calmly without jitter.
                        StepAccelWS -= ClampedAirWakeVel * FMath::Lerp(3.0, 4.8, DepthAlpha);
                    }
                    V3DHairSimulation::IntegrateCriticallyDamped(Node.SimPosWS, Node.VelocityWS,
                        Target, StepAccelWS, NodeIntegration);
                    Node.VelocityWS *= RelDragDecay;
                    if (Node.VelocityWS.SizeSquared() > MaxRelSpeedSq)
                    {
                        Node.VelocityWS = Node.VelocityWS.GetSafeNormal() * MaxRelSpeed;
                    }
                    SegmentDir = (Node.SimPosWS - Anchor).GetSafeNormal();
                    if (SegmentDir.IsNearlyZero()) SegmentDir = RestDir;
                    const double EffectiveMaxStepAngle = (Underwater > KINDA_SMALL_NUMBER && MaxStepAngleByDepth[Depth] > 0.0)
                        ? FMath::Min(AirMaxStepAngle, MaxStepAngleByDepth[Depth])
                        : AirMaxStepAngle;
                    const double EffectiveCosMaxStep = (Underwater > KINDA_SMALL_NUMBER && MaxStepAngleByDepth[Depth] > 0.0)
                        ? FMath::Max(CosAirMaxStepAngle, CosMaxStepAngleByDepth[Depth])
                        : CosAirMaxStepAngle;
                    {
                        const double DotPrev = FVector::DotProduct(PrevStepDir, SegmentDir);
                        if (DotPrev < EffectiveCosMaxStep)
                        {
                            const FVector SlewAxis = FVector::CrossProduct(PrevStepDir, SegmentDir).GetSafeNormal();
                            if (!SlewAxis.IsNearlyZero())
                            {
                                SegmentDir = FQuat(SlewAxis, EffectiveMaxStepAngle).RotateVector(PrevStepDir);
                            }
                        }
                    }

                    // A cone is a hard bend limit, not an elastic spring. The exponential
                    // critical-damping update carries velocity in cm/s, independent of FPS.
                    // Compare cosines instead of evaluating acos for every particle.
                    if (FVector::DotProduct(RestDir, SegmentDir) < EffectiveCosCone)
                    {
                        const FVector Axis = FVector::CrossProduct(RestDir, SegmentDir).GetSafeNormal();
                        SegmentDir = Axis.IsNearlyZero() ? RestDir : FQuat(Axis, MaxCone).RotateVector(RestDir);
                    }
                    Node.SimPosWS = Anchor + SegmentDir * Length;
                    const auto ResolveSphereHit = [&](const FVector& SphereCenter, double EffRadius)
                    {
                        if (EffRadius <= 0.1) return;
                        if ((Node.SimPosWS - SphereCenter).SizeSquared() >= FMath::Square(EffRadius)) return;
                        const FVector ToCenter = SphereCenter - Anchor;
                        const double Distance = ToCenter.Size();
                        if (Distance <= UE_SMALL_NUMBER) return;
                        const FVector CenterDir = ToCenter / Distance;
                        const double MaxDot = (Length * Length + Distance * Distance - EffRadius * EffRadius)
                            / (2.0 * Length * Distance);
                        const double Dot = FVector::DotProduct(SegmentDir, CenterDir);
                        if (MaxDot >= 1.0 || MaxDot <= -1.0 || Dot <= MaxDot)
                        {
                            // Anchor is inside the sphere: slide tangentially to EffRadius without puffing beyond Target.
                            const FVector OutDir = (Node.SimPosWS - SphereCenter).GetSafeNormal();
                            if (!OutDir.IsNearlyZero())
                            {
                                const FVector Pushed = SphereCenter + OutDir * EffRadius;
                                const FVector NewDir = (Pushed - Anchor).GetSafeNormal();
                                if (!NewDir.IsNearlyZero())
                                {
                                    SegmentDir = NewDir;
                                    Node.SimPosWS = Anchor + SegmentDir * Length;
                                    const double InwardSpeed = FVector::DotProduct(Node.VelocityWS - ParentVelocity, OutDir);
                                    if (InwardSpeed < 0.0) Node.VelocityWS -= OutDir * InwardSpeed;
                                }
                            }
                            return;
                        }
                        FVector Tangent = (SegmentDir - CenterDir * Dot).GetSafeNormal();
                        if (Tangent.IsNearlyZero()) Tangent = FVector::VectorPlaneProject(RestDir, CenterDir).GetSafeNormal();
                        if (Tangent.IsNearlyZero()) return;
                        // Intersection of the segment-length sphere and body sphere preserves exact length.
                        SegmentDir = CenterDir * MaxDot + Tangent * FMath::Sqrt(FMath::Max(0.0, 1.0 - MaxDot * MaxDot));
                        Node.SimPosWS = Anchor + SegmentDir * Length;
                        const FVector SurfaceNormal = (Node.SimPosWS - SphereCenter).GetSafeNormal();
                        const double InwardSpeed = FVector::DotProduct(Node.VelocityWS - ParentVelocity, SurfaceNormal);
                        if (InwardSpeed < 0.0) Node.VelocityWS -= SurfaceNormal * InwardSpeed;
                    };

                    for (const FWorldCollider& Col : WorldColliders)
                    {
                        if (Col.Shape == EHairColliderShape::Sphere)
                        {
                            // Clamp effective radius to authored Target distance so rest-pose bangs never puff outward,
                            // while still blocking any deeper penetration into the head/body collider.
                            const double TargetDist = (Target - Col.PointA).Size();
                            const double EffRadius = FMath::Min(Col.Radius, TargetDist);
                            ResolveSphereHit(Col.PointA, EffRadius);
                        }
                        else if (Col.Shape == EHairColliderShape::Capsule)
                        {
                            const FVector TargetClosest = FMath::ClosestPointOnSegment(Target, Col.PointA, Col.PointB);
                            const double TargetDist = (Target - TargetClosest).Size();
                            const double EffRadius = FMath::Min(Col.Radius, TargetDist);
                            const FVector Closest = FMath::ClosestPointOnSegment(Node.SimPosWS, Col.PointA, Col.PointB);
                            ResolveSphereHit(Closest, EffRadius);
                        }
                        else
                        {
                            const FVector LocalTarget = Col.WorldRot.UnrotateVector(Target - Col.PointA);
                            FVector EffHalf = Col.HalfExtents;
                            // Shrink box along axes only if Target already rests inside so hair never puffs outward.
                            if (FMath::Abs(LocalTarget.X) < EffHalf.X && FMath::Abs(LocalTarget.Y) < EffHalf.Y && FMath::Abs(LocalTarget.Z) < EffHalf.Z)
                            {
                                const double DX = EffHalf.X - FMath::Abs(LocalTarget.X);
                                const double DY = EffHalf.Y - FMath::Abs(LocalTarget.Y);
                                const double DZ = EffHalf.Z - FMath::Abs(LocalTarget.Z);
                                if (DX <= DY && DX <= DZ) EffHalf.X = FMath::Abs(LocalTarget.X);
                                else if (DY <= DZ) EffHalf.Y = FMath::Abs(LocalTarget.Y);
                                else EffHalf.Z = FMath::Abs(LocalTarget.Z);
                            }
                            const FVector LocalPos = Col.WorldRot.UnrotateVector(Node.SimPosWS - Col.PointA);
                            if (FMath::Abs(LocalPos.X) < EffHalf.X && FMath::Abs(LocalPos.Y) < EffHalf.Y && FMath::Abs(LocalPos.Z) < EffHalf.Z)
                            {
                                const double PenX = EffHalf.X - FMath::Abs(LocalPos.X);
                                const double PenY = EffHalf.Y - FMath::Abs(LocalPos.Y);
                                const double PenZ = EffHalf.Z - FMath::Abs(LocalPos.Z);
                                FVector LocalPushed = LocalPos;
                                FVector LocalNormal = FVector::ZeroVector;
                                if (PenX <= PenY && PenX <= PenZ)
                                {
                                    const double S = LocalPos.X >= 0.0 ? 1.0 : -1.0;
                                    LocalPushed.X = S * EffHalf.X;
                                    LocalNormal.X = S;
                                }
                                else if (PenY <= PenZ)
                                {
                                    const double S = LocalPos.Y >= 0.0 ? 1.0 : -1.0;
                                    LocalPushed.Y = S * EffHalf.Y;
                                    LocalNormal.Y = S;
                                }
                                else
                                {
                                    const double S = LocalPos.Z >= 0.0 ? 1.0 : -1.0;
                                    LocalPushed.Z = S * EffHalf.Z;
                                    LocalNormal.Z = S;
                                }
                                const FVector WorldPushed = Col.PointA + Col.WorldRot.RotateVector(LocalPushed);
                                const FVector NewDir = (WorldPushed - Anchor).GetSafeNormal();
                                if (!NewDir.IsNearlyZero())
                                {
                                    SegmentDir = NewDir;
                                    Node.SimPosWS = Anchor + SegmentDir * Length;
                                    const FVector WorldNormal = Col.WorldRot.RotateVector(LocalNormal);
                                    const double InwardSpeed = FVector::DotProduct(Node.VelocityWS - ParentVelocity, WorldNormal);
                                    if (InwardSpeed < 0.0) Node.VelocityWS -= WorldNormal * InwardSpeed;
                                }
                            }
                        }
                    }
                    // Positional projection is NOT converted back into velocity. Remove
                    // radial energy and bound only relative motion, retaining parent travel.
                    FVector RelativeVelocity = FVector::VectorPlaneProject(Node.VelocityWS - ParentVelocity, SegmentDir);
                    RelativeVelocity = RelativeVelocity.GetClampedToMaxSize(FMath::Max(120.0, Length * 12.0));
                    Node.VelocityWS = ParentVelocity + RelativeVelocity;
                }

                if (Node.SimPosWS.ContainsNaN() || Node.VelocityWS.ContainsNaN())
                {
                    Node.bInitialized = false;
                    continue;
                }
                // Pause (dt == 0) still follows a moved anchor but creates no new energy.
                SegmentDir = (Node.SimPosWS - ParentWS.GetLocation()).GetSafeNormal();
                if (SegmentDir.IsNearlyZero()) SegmentDir = RestOffset / Length;
                Node.SimPosWS = ParentWS.GetLocation() + SegmentDir * Length;
                FTransform Solved = AuthoredBoneWS;
                Solved.SetLocation(Node.SimPosWS);
                Solved.SetRotation((FQuat::FindBetweenNormals(RestOffset / Length, SegmentDir)
                    * AuthoredBoneWS.GetRotation()).GetNormalized());
                FTransform SolvedLocal = Solved.GetRelativeTransform(ParentWS);
                const double AuthoredLocalLen = Local.GetLocation().Size();
                const FVector SolvedLocalLoc = SolvedLocal.GetLocation();
                const double SolvedLocalLen = SolvedLocalLoc.Size();
                if (AuthoredLocalLen > KINDA_SMALL_NUMBER && SolvedLocalLen > KINDA_SMALL_NUMBER)
                {
                    SolvedLocal.SetLocation(SolvedLocalLoc * (AuthoredLocalLen / SolvedLocalLen));
                }
                else
                {
                    SolvedLocal.SetLocation(Local.GetLocation());
                }
                SolvedLocal.SetScale3D(Local.GetScale3D());
                SolvedLocal.NormalizeRotation();
                if (!SolvedLocal.ContainsNaN())
                {
                    Output.Pose[BoneIndex] = SolvedLocal;
                    Node.SolvedBoneWS = SolvedLocal * ParentWS;
                    Node.bSolvedThisEvaluation = true;
                }
                Node.PreviousParentWS = ParentWS;
            }

            // Rotate each pinned first-child bone (direct child of hairRoot / dynRoot) smoothly in place
            // around its fixed authored position so it follows the dynamic chain without ever detaching.
            for (const FHairPinnedRootPivot& Pivot : HairPinnedPivots)
            {
                if (!HairNodes.IsValidIndex(Pivot.FirstChildNodeIndex)) continue;
                const FHairAnimNode& ChildNode = HairNodes[Pivot.FirstChildNodeIndex];
                if (!ChildNode.bSolvedThisEvaluation) continue;

                const FCompactPoseBoneIndex PivotIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Pivot.MeshBoneIndex));
                const FCompactPoseBoneIndex ChildIdx = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(ChildNode.MeshBoneIndex));
                if (PivotIdx == INDEX_NONE || ChildIdx == INDEX_NONE) continue;

                const FCompactPoseBoneIndex PivotParentIdx = Output.Pose.GetParentBoneIndex(PivotIdx);
                const FTransform PivotLocal = Output.Pose[PivotIdx];
                const FHairAnchor* AnchorSnapshot = HairAnchors.IsValidIndex(ChildNode.AnchorIndex)
                    ? &HairAnchors[ChildNode.AnchorIndex]
                    : nullptr;
                const bool bUseRagdollPivot = AnchorSnapshot && AnchorSnapshot->bHasRagdollPose;

                FTransform PivotAuthoredWS = FTransform::Identity;
                FTransform PivotParentWS = HairMeshWorldTransform;
                if (bUseRagdollPivot)
                {
                    PivotAuthoredWS = AnchorSnapshot->RagdollWorld;
                }
                else
                {
                    PivotParentWS = (PivotParentIdx != INDEX_NONE)
                        ? (AnimatedPose.GetComponentSpaceTransform(PivotParentIdx) * HairMeshWorldTransform)
                        : HairMeshWorldTransform;
                    PivotAuthoredWS = PivotLocal * PivotParentWS;
                }
                const FTransform ChildAuthoredWS = ChildNode.AuthoredLocal * PivotAuthoredWS;

                const FVector RestDirWS = (ChildAuthoredWS.GetLocation() - PivotAuthoredWS.GetLocation()).GetSafeNormal();
                const FVector SolvedDirWS = (ChildNode.SolvedBoneWS.GetLocation() - PivotAuthoredWS.GetLocation()).GetSafeNormal();
                if (RestDirWS.IsNearlyZero() || SolvedDirWS.IsNearlyZero()) continue;

                const FQuat PivotDeltaWS = FQuat::FindBetweenNormals(RestDirWS, SolvedDirWS);
                FTransform PivotRotatedWS = PivotAuthoredWS;
                PivotRotatedWS.SetRotation((PivotDeltaWS * PivotAuthoredWS.GetRotation()).GetNormalized());

                // Compute the local rotation delta in Pivot's frame without ever mixing ragdoll WS with animated WS.
                const FQuat LocalDeltaRot = (PivotAuthoredWS.GetRotation().Inverse() * PivotRotatedWS.GetRotation()).GetNormalized();
                FTransform PivotRotatedLocal = PivotLocal;
                PivotRotatedLocal.SetRotation((PivotLocal.GetRotation() * LocalDeltaRot).GetNormalized());
                PivotRotatedLocal.SetLocation(PivotLocal.GetLocation());
                PivotRotatedLocal.SetScale3D(PivotLocal.GetScale3D());
                PivotRotatedLocal.NormalizeRotation();
                if (PivotRotatedLocal.ContainsNaN()) continue;

                Output.Pose[PivotIdx] = PivotRotatedLocal;
                FTransform RebasedChildLocal = ChildNode.SolvedBoneWS.GetRelativeTransform(PivotRotatedWS);
                // Strictly lock the child's authored local translation so hair can never stretch in ragdoll or motion.
                RebasedChildLocal.SetLocation(ChildNode.AuthoredLocal.GetLocation());
                RebasedChildLocal.SetScale3D(ChildNode.AuthoredLocal.GetScale3D());
                RebasedChildLocal.NormalizeRotation();
                if (!RebasedChildLocal.ContainsNaN())
                {
                    Output.Pose[ChildIdx] = RebasedChildLocal;
                }
            }
        }

        void BlendRecovery(FPoseContext& Output) const
        {
            const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
            for (FCompactPoseBoneIndex Index : Output.Pose.ForEachBoneIndex())
            {
                const int32 MeshIndex = Bones.MakeMeshPoseIndex(Index).GetInt();
                if (const FTransform* Saved = LocalPoseByMeshBone.Find(MeshIndex))
                {
                    FTransform Blended;
                    Blended.Blend(Output.Pose[Index], *Saved, SnapshotWeight);
                    Blended.NormalizeRotation();
                    Output.Pose[Index] = Blended;
                }
            }
        }

        // Native C++ humanoid graph detached state (written on GT, read on worker thread).
        const UAnimSequence* ResolvedClips[GAnimSlotCount];
        FNativeGraphSnapshot Graph;
        EHumanoidGraphState CurrentState = EHumanoidGraphState::GroundLocomotion;
        EHumanoidGraphState PreviousState = EHumanoidGraphState::GroundLocomotion;
        float StateTime = 0.0f;
        float PrevStateTime = 0.0f;
        float TransitionAlpha = 1.0f;
        float TransitionDuration = 0.26f;
        float SmoothedSpeed = 0.0f;
        float SmoothedFlySpeed = 0.0f;
        float SmoothedBackwardWeight = 0.0f;
        float SmoothedTurnLeanDeg = 0.0f;
        float SmoothedLowerBodyTravelYawDeg = 0.0f;
        float SmoothedWaistAimAlpha = 0.0f;
        float SmoothedUpperBodyAimAlpha = 0.0f;
        float SmoothedAimYawDeg = 0.0f;
        float SmoothedAimPitchDeg = 0.0f;
        FVector LeanForwardAxisCS = FVector(0.0, 1.0, 0.0);
        FQuat CachedRefUpperChestRotCS = FQuat::Identity;
        bool bHasCachedRefUpperChestRot = false;
        int32 PelvisBoneIndex = INDEX_NONE;
        int32 UpperBodyRootBoneIndex = INDEX_NONE;
        TBitArray<> UpperBodyMaskByMeshBone;
        uint32 LastConsumedPunchSerial = 0;
        bool bPunchActive = false;
        float PunchTime = 0.0f;
        float PunchDuration = 0.0f;
        float PunchBlendAlpha = 0.0f;
        bool bWeaponAimActive = false;
        bool bWeaponHoldHasLeftIK = false;
        float SmoothedWeaponHoldAlpha = 0.0f;
        float SmoothedWeaponAimBlendAlpha = 0.0f;
        float SmoothedWeaponHipFireAlpha = 0.0f;
        float SmoothedWeaponTriggerPullAlpha = 0.0f;
        float SmoothedSwimTurnAlpha = 0.0f;
        float SmoothedSwimTurnSigned = 0.0f;
        FTransform WeaponHoldTransformLocal = FTransform::Identity;
        FTransform WeaponLeftHandIKLocal = FTransform::Identity;
        int32 RightUpperArmBoneIndex = INDEX_NONE;
        int32 RightLowerArmBoneIndex = INDEX_NONE;
        int32 RightHandBoneIndex = INDEX_NONE;
        int32 LeftUpperArmBoneIndex = INDEX_NONE;
        int32 LeftLowerArmBoneIndex = INDEX_NONE;
        int32 LeftHandBoneIndex = INDEX_NONE;
        int32 RightFingerBones[5][3] = {
            { INDEX_NONE, INDEX_NONE, INDEX_NONE },
            { INDEX_NONE, INDEX_NONE, INDEX_NONE },
            { INDEX_NONE, INDEX_NONE, INDEX_NONE },
            { INDEX_NONE, INDEX_NONE, INDEX_NONE },
            { INDEX_NONE, INDEX_NONE, INDEX_NONE }
        };
        int32 LeftFingerBones[5][3] = {
            { INDEX_NONE, INDEX_NONE, INDEX_NONE },
            { INDEX_NONE, INDEX_NONE, INDEX_NONE },
            { INDEX_NONE, INDEX_NONE, INDEX_NONE },
            { INDEX_NONE, INDEX_NONE, INDEX_NONE },
            { INDEX_NONE, INDEX_NONE, INDEX_NONE }
        };
        TWeakObjectPtr<const USkeletalMesh> CachedLeanMeshAsset;
        TArray<int32, TInlineAllocator<3>> SpineLeanBoneIndices;
        float SlotPhaseOffsets[GAnimSlotCount];
        const UAnimSequence* CachedPhaseClips[DirectionalClipCount];
        TWeakObjectPtr<const USkeletalMesh> CachedPhaseMeshAsset;
        bool bPhaseOffsetsDirty = true;

        float LocomotionCyclePhase = 0.0f;
        float CrouchCyclePhase = 0.0f;
        float SmoothedSwimSpeed = 0.0f;
        float SwimCycleTime = 0.0f;
        float SubmergedSwimCycleTime = 0.0f;
        float SmoothedSwimAimBackAlpha = 0.0f;
        float SmoothedSwimAimStrafeAlpha = 0.0f;
        float SurfaceSwimAlpha = 0.0f;
        float SmoothedTurnLeftWeight = 0.0f;
        float SmoothedTurnRightWeight = 0.0f;
        float SmoothedTurnSignedWeight = 0.0f;
        float TurnLeftCycleTime = 0.0f;
        float TurnRightCycleTime = 0.0f;
        bool bWasGroundedLastFrame = true;
        bool bWasAirborneLastFrame = false;
        bool bHasAnyNativeClip = false;
        bool bRunHumanoidGraph = false;

        float SnapshotWeight = 0.0f;
        TMap<int32, FTransform> LocalPoseByMeshBone;

        TWeakObjectPtr<const AActor> CachedOwnerActor;
        TWeakObjectPtr<const UCharacterComponent> CachedCharacterComponent;
        TWeakObjectPtr<const UCharacterMovementComponent> CachedMovementComponent;
        TWeakObjectPtr<const USkeletalMesh> CachedHairMeshAsset;
        TWeakObjectPtr<const UPhysicsAsset> CachedHairPhysicsAsset;
        TArray<FHairAnimNode> HairNodes;
        struct FHairPinnedRootPivot
        {
            int32 MeshBoneIndex = INDEX_NONE;
            int32 FirstChildNodeIndex = INDEX_NONE;
        };
        TArray<FHairAnchor> HairAnchors;
        TArray<FHairPinnedRootPivot> HairPinnedPivots;
        TArray<FHairColliderPrimitive> HairColliders;
        FTransform HairMeshWorldTransform = FTransform::Identity;
        FVector HairGravityDirWS = FVector(0.0, 0.0, -1.0);
        FVector PrevHairMeshPos = FVector::ZeroVector;
        float HairDeltaSeconds = 1.0f / 60.0f;
        float HairUnderwaterAlpha = 0.0f;
        double HairSimTimeSeconds = 0.0;
        double PreviousEvaluationTime = 0.0;
        bool bHasPreviousEvaluationTime = false;
        bool bWasRagdoll = false;
        bool bHairRagdollActive = false;
        bool bHasPrevHairMeshPos = false;
        bool bHairTeleported = false;
        bool bSimHairActive = false;
    };
}

FAnimInstanceProxy* UCharacterAnimInstance::CreateAnimInstanceProxy()
{
    return new FCharacterAnimInstanceProxy(this);
}

void UCharacterAnimInstance::DestroyAnimInstanceProxy(FAnimInstanceProxy* InProxy)
{
    delete InProxy;
}

const TCHAR* UCharacterAnimInstance::GetReservedAnimationKey(const ECharacterAnimSlot Slot)
{
    static constexpr const TCHAR* ReservedKeys[AnimSlotCount] = {
        TEXT("idle"),
        TEXT("turn.left"),
        TEXT("turn.right"),
        TEXT("walk.forward"),
        TEXT("walk.backward"),
        TEXT("run.forward"),
        TEXT("run.backward"),
        TEXT("crouch.idle"),
        TEXT("crouch.walk.forward"),
        TEXT("crouch.walk.backward"),
        TEXT("jump"),
        TEXT("fall"),
        TEXT("land"),
        TEXT("fly.idle"),
        TEXT("fly.forward"),
        TEXT("swim.idle"),
        TEXT("swim.forward"),
        TEXT("swim.fast"),
        TEXT("swim.surface"),
        TEXT("dive"),
        TEXT("ragdoll.fall"),
        TEXT("getup.back"),
        TEXT("getup.front"),
        TEXT("punch")
    };
    const int32 Idx = static_cast<int32>(Slot);
    return (Idx >= 0 && Idx < AnimSlotCount) ? ReservedKeys[Idx] : TEXT("");
}

void UCharacterAnimInstance::EnsureSlotArraysInitialized()
{
    if (DefaultSlotSequences.Num() != AnimSlotCount)
    {
        DefaultSlotSequences.SetNum(AnimSlotCount);
    }
    if (ActiveSlotSequences.Num() != AnimSlotCount)
    {
        ActiveSlotSequences.SetNum(AnimSlotCount);
    }
}

UAnimSequence* UCharacterAnimInstance::GetActiveSlotSequence(const ECharacterAnimSlot Slot) const
{
    const int32 Idx = static_cast<int32>(Slot);
    return ActiveSlotSequences.IsValidIndex(Idx) ? ActiveSlotSequences[Idx].Get() : nullptr;
}

void UCharacterAnimInstance::InstallDefaultAnimationsFromRegistry()
{
    check(IsInGameThread());
    EnsureSlotArraysInitialized();

    const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry))
    {
        return;
    }

    const FV3DSimulatorCharacterAnimations& AnimSet = Registry->DefaultCharacterAnimations;
    auto LoadSlot = [&](const ECharacterAnimSlot Slot, const TSoftObjectPtr<UAnimSequence>& SoftRef)
    {
        UAnimSequence* Seq = nullptr;
        if (!SoftRef.IsNull())
        {
            Seq = SoftRef.Get();
            if (!IsValid(Seq))
            {
                Seq = SoftRef.LoadSynchronous();
            }
        }
        const int32 Idx = static_cast<int32>(Slot);
        DefaultSlotSequences[Idx] = IsValid(Seq) ? Seq : nullptr;
        ActiveSlotSequences[Idx] = DefaultSlotSequences[Idx];
    };

    LoadSlot(ECharacterAnimSlot::Idle,               AnimSet.Idle);
    LoadSlot(ECharacterAnimSlot::TurnLeft,           AnimSet.TurnLeft);
    LoadSlot(ECharacterAnimSlot::TurnRight,          AnimSet.TurnRight);
    LoadSlot(ECharacterAnimSlot::WalkForward,        AnimSet.WalkForward);
    LoadSlot(ECharacterAnimSlot::WalkBackward,       AnimSet.WalkBackward);
    LoadSlot(ECharacterAnimSlot::RunForward,         AnimSet.RunForward);
    LoadSlot(ECharacterAnimSlot::RunBackward,        AnimSet.RunBackward);
    LoadSlot(ECharacterAnimSlot::CrouchIdle,         AnimSet.CrouchIdle);
    LoadSlot(ECharacterAnimSlot::CrouchWalkForward,  AnimSet.CrouchWalkForward);
    LoadSlot(ECharacterAnimSlot::CrouchWalkBackward, AnimSet.CrouchWalkBackward);
    LoadSlot(ECharacterAnimSlot::Jump,               AnimSet.Jump);
    LoadSlot(ECharacterAnimSlot::Fall,               AnimSet.Fall);
    LoadSlot(ECharacterAnimSlot::Land,               AnimSet.Land);
    LoadSlot(ECharacterAnimSlot::FlyIdle,            AnimSet.FlyIdle);
    LoadSlot(ECharacterAnimSlot::FlyForward,         AnimSet.FlyForward);
    LoadSlot(ECharacterAnimSlot::SwimIdle,           AnimSet.SwimIdle);
    LoadSlot(ECharacterAnimSlot::SwimForward,        AnimSet.SwimForward);
    LoadSlot(ECharacterAnimSlot::SwimFast,           AnimSet.SwimFast);
    LoadSlot(ECharacterAnimSlot::SwimSurface,        AnimSet.SwimSurface);
    LoadSlot(ECharacterAnimSlot::Dive,               AnimSet.Dive);
    LoadSlot(ECharacterAnimSlot::RagdollFall,        AnimSet.RagdollFall);
    LoadSlot(ECharacterAnimSlot::GetUpBack,          AnimSet.GetUpBack);
    LoadSlot(ECharacterAnimSlot::GetUpFront,         AnimSet.GetUpFront);
    LoadSlot(ECharacterAnimSlot::Punch,              AnimSet.Punch);

    // Register loaded defaults in the base UEntityAnimInstance clip library by reserved key.
    for (int32 i = 0; i < AnimSlotCount; ++i)
    {
        if (UAnimSequence* Seq = ActiveSlotSequences[i].Get(); IsValid(Seq))
        {
            RegisterClip(FName(GetReservedAnimationKey(static_cast<ECharacterAnimSlot>(i))), Seq);
        }
    }

}

namespace CharacterAnimTuning
{
    constexpr float MinDivingVelocity = 1000.0f;
    constexpr float GetUpDelay = 0.2f;
    constexpr float SwimVerticalSpeedInterpRate = 7.0f;
    constexpr float SwimVerticalSpeedReturnInterpRate = 9.0f;
    constexpr float SwimVerticalSpeedDeadZone = 0.01f;
    constexpr float TurnInPlaceStartYawDegPerSec = 14.0f;
    constexpr float TurnInPlaceStopYawDegPerSec = 7.0f;
}

void UCharacterAnimInstance::ResetRuntimeAnimationState()
{
    Velocity = FVector::ZeroVector;
    Speed = 0.0f;
    MoveSpeed = 0.0f;
    UpSpeed = 0.0f;
    RotationSpeed = 0.0f;
    bIsGazeLocked = false;
    MoveDirectionAngle = 0.0f;
    LocalMoveForward = 0.0f;
    LocalMoveRight = 0.0f;
    bIsTurningInPlace = false;
    TurnInPlaceDirection = 0.0f;
    TurnInPlaceWeight = 0.0f;
    TurnLeanAngle = 0.0f;
    bIsAiming = false;
    bEquippedWeaponRequiresAim = false;
    LowerBodyTravelYawDeg = 0.0f;
    WaistAimAlpha = 0.0f;
    UpperBodyAimAlpha = 0.0f;
    AimYawOffsetDeg = 0.0f;
    AimPitchOffsetDeg = 0.0f;
    bEnableFootIK = false;
    FootIKAlpha = 0.0f;
    YawAngularVelocity = 0.0f;
    PreviousActorForward = FVector::ForwardVector;
    PreviousGravityUp = FVector::UpVector;
    bHasPreviousActorFrame = false;
    bShouldMove = false;
    bIsFlying = false;
    bIsSwimming = false;
    bIsSwimmingSurface = false;
    bIsFalling = false;
    bIsGrounded = false;
    bIsCrouch = false;
    bIsDiving = false;
    bIsRagdoll = false;
    bIsGettingUp = false;
    bIsWaterRagdollRecovery = false;
    bRagdollEnvironmentOnGround = false;
    bRagdollEnvironmentInWater = false;
    bTreatRagdollWaterAsGround = false;
    bShouldRecoverRagdollInWater = false;
    RagdollEnvironmentWaterLevel = 0.0f;
    bRagdollMeaningfullySubmerged = false;
    RagdollMaxSubmersionDepth = 0.0f;
    RagdollAverageSubmersionDepth = 0.0f;
    bGetUpTrigger = false;
    IsLieOnBack = 0.0f;
    CapturedMeshLocation = FVector::ZeroVector;
    CapturedMeshRotation = FRotator::ZeroRotator;
    bHasWeaponIK = false;
    WeaponRightHandIKLocationCS = FVector::ZeroVector;
    WeaponRightHandIKRotationCS = FRotator::ZeroRotator;
    WeaponLeftHandIKLocationCS = FVector::ZeroVector;
    WeaponLeftHandIKRotationCS = FRotator::ZeroRotator;
    WeaponMuzzleLocationWS = FVector::ZeroVector;
}

void UCharacterAnimInstance::RefreshWeaponIKState()
{
    bHasWeaponIK = false;
    bEquippedWeaponRequiresAim = false;
    bWeaponHasLeftHandIK = false;
    bWeaponRecentlyFired = false;
    WeaponTriggerPullTarget = 0.0f;
    WeaponHoldTransformLocal = FTransform::Identity;
    WeaponLeftHandIKLocal = FTransform::Identity;
    WeaponRightHandIKLocationCS = FVector::ZeroVector;
    WeaponRightHandIKRotationCS = FRotator::ZeroRotator;
    WeaponLeftHandIKLocationCS = FVector::ZeroVector;
    WeaponLeftHandIKRotationCS = FRotator::ZeroRotator;
    WeaponMuzzleLocationWS = FVector::ZeroVector;

    USkeletalMeshComponent* MeshComponent = GetSkelMeshComponent();
    UWorld* World = GetWorld();
    if (!IsValid(MeshComponent) || !IsValid(World))
    {
        return;
    }

    if (const ACharacterController* OwnerChar = Cast<ACharacterController>(GetOwningActor());
        IsValid(OwnerChar) && !OwnerChar->CanUseEquippedWeapon())
    {
        return;
    }

    UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(World);
    AWeaponActor* Weapon = Manager ? Manager->GetEquippedWeaponActor() : nullptr;
    if (!IsValid(Weapon) || Weapon->GetOwner() != GetOwningActor() || Weapon->IsTemporarilyStowed())
    {
        return;
    }

    const FTransform MeshToWorld = MeshComponent->GetComponentTransform();
    const FTransform RightHandCS = Weapon->GetRightHandIKWorldTransform().GetRelativeTransform(MeshToWorld);
    const FTransform LeftHandCS = Weapon->GetLeftHandIKWorldTransform().GetRelativeTransform(MeshToWorld);

    const auto& WeaponCfg = Weapon->GetWeaponConfig();
    const double NowSec = World->GetTimeSeconds();
    bHasWeaponIK = true;
    bEquippedWeaponRequiresAim = WeaponCfg.bRequiresAim;
    bWeaponRecentlyFired = Weapon->IsRecentlyFiring(NowSec, 0.65);
    const bool bTriggerSqueezed = Weapon->IsRecentlyFiring(NowSec, 0.16);
    WeaponTriggerPullTarget = bTriggerSqueezed ? 1.0f : (bIsAiming ? 0.55f : 0.0f);
    WeaponHoldTransformLocal = WeaponCfg.HoldTransform;
    WeaponLeftHandIKLocal = WeaponCfg.LeftHandIK;
    bWeaponHasLeftHandIK = !WeaponCfg.LeftHandIK.GetLocation().IsNearlyZero();
    WeaponRightHandIKLocationCS = RightHandCS.GetLocation();
    WeaponRightHandIKRotationCS = RightHandCS.Rotator();
    WeaponLeftHandIKLocationCS = LeftHandCS.GetLocation();
    WeaponLeftHandIKRotationCS = LeftHandCS.Rotator();
    WeaponMuzzleLocationWS = Weapon->GetMuzzleWorldLocation();
}

void UCharacterAnimInstance::RefreshCachedReferences()
{
    AActor* Owner = GetOwningActor();
    ACharacterController* Character = IsValid(Owner) ? Cast<ACharacterController>(Owner) : nullptr;
    if (!IsValid(Character))
    {
        Component = nullptr;
        Movement = nullptr;
        return;
    }

    Component = Character->GetCharacterComponent();
    Movement = Character->GetCharacterMovement();
}

bool UCharacterAnimInstance::TriggerPunch()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("TriggerPunch must run on the game thread")))
    {
        return false;
    }
    if (bIsRagdoll || bIsGettingUp || bIsDiving)
    {
        return false;
    }
    if (!IsValid(GetActiveSlotSequence(ECharacterAnimSlot::Punch)))
    {
        return false;
    }
    ++PunchTriggerSerial;
    return true;
}

void UCharacterAnimInstance::RefreshCharacterAnimationState(float DeltaSeconds)
{
    RefreshCachedReferences();

    if (!IsValid(Movement.Get()) || !IsValid(Component.Get()))
    {
        ResetRuntimeAnimationState();
        return;
    }

    const float SafeDeltaSeconds = FMath::IsFinite(DeltaSeconds)
        ? FMath::Max(0.0f, DeltaSeconds) : 0.0f;

    const AActor* AnimationOwner = GetOwningActor();
    const ACharacterController* CharacterOwner = Cast<ACharacterController>(AnimationOwner);
    const FVector GravityUp = -Movement->GetGravityDirection();
    FVector PlanarForward = FVector::ForwardVector;
    if (IsValid(AnimationOwner) && !AnimationOwner->GetActorQuat().ContainsNaN())
    {
        PlanarForward = V3DGravityMath::PlanarForward(AnimationOwner->GetActorQuat(), GravityUp);
        if (!bHasPreviousActorFrame || Component->IsRagdollTransitionInProgress())
        {
            PreviousActorForward = PlanarForward;
            PreviousGravityUp = GravityUp;
            bHasPreviousActorFrame = true;
            YawAngularVelocity = 0.0f;
        }
        else if (SafeDeltaSeconds > SMALL_NUMBER)
        {
            const FVector Transported = FQuat::FindBetweenNormals(PreviousGravityUp, GravityUp).RotateVector(PreviousActorForward);
            const double SinAngle = FVector::DotProduct(FVector::CrossProduct(Transported, PlanarForward), GravityUp);
            const double CosAngle = FMath::Clamp(FVector::DotProduct(Transported, PlanarForward), -1.0, 1.0);
            YawAngularVelocity = FMath::RadiansToDegrees(FMath::Atan2(SinAngle, CosAngle)) / SafeDeltaSeconds;
            PreviousActorForward = PlanarForward;
            PreviousGravityUp = GravityUp;
        }
    }
    else
    {
        YawAngularVelocity = 0.0f;
        bHasPreviousActorFrame = false;
    }
    RotationSpeed = FMath::Clamp(YawAngularVelocity / 180.0f, -1.0f, 1.0f);

    Component->RefreshRagdollWaterStateForAnimation();

    const FVector CurrentVelocity = Movement->Velocity;
    const FVector CurrentAccel = Movement->GetCurrentAcceleration();

    Velocity = CurrentVelocity.ContainsNaN() ? FVector::ZeroVector : CurrentVelocity;
    const FVector PlanarVelocity = FVector::VectorPlaneProject(Velocity, GravityUp);
    Speed = static_cast<float>(PlanarVelocity.Size());
    MoveSpeed = static_cast<float>(Velocity.Size());

    // Gaze-locked directional locomotion metrics (relative to character planar forward & right under arbitrary gravity).
    bIsGazeLocked = IsValid(CharacterOwner) ? CharacterOwner->IsGazeLocked() : !Movement->bOrientRotationToMovement;
    const FVector PlanarRight = FVector::CrossProduct(GravityUp, PlanarForward).GetSafeNormal();
    const float MaxRefSpeed = FMath::Max(Movement->IsCrouching() ? Movement->MaxWalkSpeedCrouched : Movement->MaxWalkSpeed, 100.0f);
    if (Speed > 3.0f && !PlanarRight.IsNearlyZero())
    {
        const double FwdDot = FVector::DotProduct(PlanarVelocity, PlanarForward);
        const double RightDot = FVector::DotProduct(PlanarVelocity, PlanarRight);
        MoveDirectionAngle = static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(RightDot, FwdDot)));
        LocalMoveForward = FMath::Clamp(static_cast<float>(FwdDot) / MaxRefSpeed, -1.0f, 1.0f);
        LocalMoveRight = FMath::Clamp(static_cast<float>(RightDot) / MaxRefSpeed, -1.0f, 1.0f);
    }
    else
    {
        MoveDirectionAngle = 0.0f;
        LocalMoveForward = 0.0f;
        LocalMoveRight = 0.0f;
    }

    bIsRagdoll = Component->IsRagdollActive();
    const bool bRagdollLikeState = bIsRagdoll || Component->IsGettingUp() || Component->GetRagdollWeight() > KINDA_SMALL_NUMBER;
    const FCharacterRagdollEnvironmentState RagdollEnvironmentState = Component->GetRagdollEnvironmentState();
    bRagdollEnvironmentOnGround = RagdollEnvironmentState.bIsOnGround;
    bRagdollEnvironmentInWater = RagdollEnvironmentState.bIsInWater;
    bTreatRagdollWaterAsGround = RagdollEnvironmentState.bTreatWaterAsGround;
    bShouldRecoverRagdollInWater = RagdollEnvironmentState.bShouldRecoverInWater;
    RagdollEnvironmentWaterLevel = RagdollEnvironmentState.WaterLevel;
    bRagdollMeaningfullySubmerged = RagdollEnvironmentState.bRagdollMeaningfullySubmerged;
    RagdollMaxSubmersionDepth = RagdollEnvironmentState.RagdollMaxSubmersionDepth;
    RagdollAverageSubmersionDepth = RagdollEnvironmentState.RagdollAverageSubmersionDepth;

    float DetectedRagdollWaterLevel = RagdollEnvironmentState.WaterLevel;
    const bool bRagdollWaterTreatedAsGround = bRagdollLikeState && RagdollEnvironmentState.bTreatWaterAsGround;
    const bool bRagdollBodyDetectedInWater = bRagdollLikeState && !bRagdollWaterTreatedAsGround && Component->FindRagdollWaterLevel(DetectedRagdollWaterLevel);
    const bool bMovementCurrentlyFlying = Movement->IsFlying();
    const bool bMovementCurrentlySwimming = Movement->IsSwimming();
    const bool bCurrentWaterAnimationAllowed = !bMovementCurrentlyFlying
        && !bRagdollWaterTreatedAsGround
        && (bRagdollBodyDetectedInWater || (bMovementCurrentlySwimming && !Movement->IsMovingOnGround()));
    const bool bComponentWaterRagdollState = Component->IsWaterRagdollAnimationState() && bCurrentWaterAnimationAllowed;
    const bool bKeepSwimmingAfterWaterRagdoll = Component->ShouldKeepSwimmingAfterWaterRagdoll() && bCurrentWaterAnimationAllowed;
    const bool bMovementSwimming = !bMovementCurrentlyFlying
        && bMovementCurrentlySwimming
        && (!bRagdollLikeState || bComponentWaterRagdollState || bRagdollBodyDetectedInWater || bKeepSwimmingAfterWaterRagdoll);
    const bool bWaterRagdollState = bComponentWaterRagdollState
        || bRagdollBodyDetectedInWater
        || (bRagdollLikeState && bMovementSwimming)
        || bKeepSwimmingAfterWaterRagdoll;
    const bool bWaterRagdollRecovery = (Component->IsRecoveringRagdollInWater() && bCurrentWaterAnimationAllowed) || (Component->IsGettingUp() && bWaterRagdollState);
    bIsWaterRagdollRecovery = bWaterRagdollRecovery;
    bIsSwimming = !bMovementCurrentlyFlying && (bMovementSwimming || bWaterRagdollState || bKeepSwimmingAfterWaterRagdoll);
    bIsSwimmingSurface = bIsSwimming && !bWaterRagdollState && IsValid(Component) && Component->IsSwimmingSurfaceHeld();
    if (bIsSwimming)
    {
        // Underwater vertical swimming speed counts toward movement speed for locomotion & HUD/anim checks.
        Speed = MoveSpeed;
    }
    bIsFlying = bMovementCurrentlyFlying;
    bIsGrounded = Movement->IsMovingOnGround() || (bRagdollLikeState && RagdollEnvironmentState.bIsOnGround && !RagdollEnvironmentState.bShouldRecoverInWater);
    bIsFalling = Movement->IsFalling() && !bIsSwimming && !bIsFlying && !bIsGrounded;
    bIsCrouch = !bRagdollLikeState && Movement->IsCrouching();
    bIsGettingUp = Component->IsGettingUp();
    bGetUpTrigger = bIsGettingUp && (bWaterRagdollRecovery
        || Component->GetRagdollWeight()
            < (CharacterConstants::MaxRagdollWeight - CharacterAnimTuning::GetUpDelay));
    IsLieOnBack = Component->IsLieOnBack() ? 1.0f : 0.0f;
    CapturedMeshLocation = Component->GetCapturedMeshLocation();
    CapturedMeshRotation = Component->GetCapturedMeshRotation();
    RefreshWeaponIKState();

    bShouldMove = !bRagdollLikeState && !CurrentAccel.ContainsNaN() && !CurrentAccel.IsNearlyZero() && Speed > 3.0f;

    // Turn-In-Place detection with hysteresis while grounded and stationary.
    const float AbsYawRate = FMath::Abs(YawAngularVelocity);
    const bool bCanTurnInPlace = bIsGrounded && !bRagdollLikeState && !bShouldMove;
    const float TurnThreshold = bIsTurningInPlace
        ? CharacterAnimTuning::TurnInPlaceStopYawDegPerSec
        : CharacterAnimTuning::TurnInPlaceStartYawDegPerSec;
    bIsTurningInPlace = bCanTurnInPlace && (AbsYawRate >= TurnThreshold);
    if (bIsTurningInPlace)
    {
        TurnInPlaceDirection = (YawAngularVelocity >= 0.0f) ? 1.0f : -1.0f;
    }
    const float TargetTurnWeight = bIsTurningInPlace
        ? FMath::SmoothStep(TurnThreshold * 0.5f, 70.0f, AbsYawRate)
        : 0.0f;
    TurnInPlaceWeight = FMath::FInterpTo(TurnInPlaceWeight, TargetTurnWeight, SafeDeltaSeconds, bIsTurningInPlace ? 5.5f : 4.2f);
    if (TurnInPlaceWeight < 0.002f && !bIsTurningInPlace)
    {
        TurnInPlaceWeight = 0.0f;
    }

    // Upper-body banking/lean when curving left or right while moving (disabled during ragdoll/dive/gaze-locked aim).
    float TargetLeanDeg = 0.0f;
    if (!bRagdollLikeState && !bIsDiving && !bIsGazeLocked)
    {
        float MoveRatio = 0.0f;
        if (bIsFlying)
        {
            const float MaxFly = FMath::Max(CharacterConstants::FlyingSprintMaxSpeed, Movement->MaxFlySpeed);
            MoveRatio = FMath::Clamp((Speed - 80.0f) / FMath::Max(MaxFly * 0.5f, 300.0f), 0.0f, 1.0f);
        }
        else if (bIsGrounded || bIsSwimming)
        {
            MoveRatio = FMath::Clamp((Speed - 30.0f) / 503.3f, 0.0f, 1.0f);
        }
        if (MoveRatio > 0.02f)
        {
            // Balanced athletic banking lean scaled by both movement speed and turn sharpness (+/-14 deg).
            const float SignedYawNorm = FMath::Clamp(YawAngularVelocity / 320.0f, -1.2f, 1.2f);
            TargetLeanDeg = FMath::Clamp(SignedYawNorm * 14.0f * FMath::Lerp(0.40f, 1.0f, MoveRatio), -14.0f, 14.0f);
        }
    }
    else if (!bRagdollLikeState && !bIsDiving && bIsSwimming && bIsGazeLocked && Speed > 8.0f)
    {
        // Subtle lateral roll banking when strafing left/right in aim-mode swimming.
        const float StrafeRatio = FMath::Sin(FMath::DegreesToRadians(MoveDirectionAngle));
        const float SwimMoveNorm = FMath::Clamp(Speed / 180.0f, 0.0f, 1.0f);
        TargetLeanDeg = FMath::Clamp(StrafeRatio * 10.0f * SwimMoveNorm, -10.0f, 10.0f);
    }
    const float LeanInterpSpeed = (FMath::Abs(TargetLeanDeg) > FMath::Abs(TurnLeanAngle)) ? 8.0f : 6.0f;
    TurnLeanAngle = FMath::FInterpTo(TurnLeanAngle, TargetLeanDeg, SafeDeltaSeconds, LeanInterpSpeed);
    if (FMath::Abs(TurnLeanAngle) < 0.05f && FMath::Abs(TargetLeanDeg) < 0.05f)
    {
        TurnLeanAngle = 0.0f;
    }

    // Aiming state & procedural lower-body / waist / upper-body orientation:
    // - Gaze-locked grounded movement (all directions via Forward/Backward clips) and airborne aiming jumps:
    //   rotate lower body smoothly along the travel/jump direction while locking upper body/gaze to the aim point.
    // - Aiming: rotate waist toward the look/aim direction.
    // - Aiming with an aim-requiring weapon: rotate full upper body squarely toward the aim direction.
    bIsAiming = IsValid(CharacterOwner) && CharacterOwner->IsAiming();
    const bool bAllowProceduralAim = !bRagdollLikeState && !bIsDiving;
    const bool bGroundedGazeTravel = bAllowProceduralAim && bIsGrounded && bIsGazeLocked && Speed > 3.0f;
    const bool bAirborneAimJump = bAllowProceduralAim && !bIsGrounded && !bIsFlying && !bIsSwimming && (bIsAiming || bIsGazeLocked) && Speed > 15.0f;
    const bool bSwimmingGazeTravel = bAllowProceduralAim && bIsSwimming && (bIsAiming || bIsGazeLocked) && Speed > 5.0f;
    const bool bGazeTravelActive = bGroundedGazeTravel || bAirborneAimJump || bSwimmingGazeTravel;
    const bool bWeaponUpperBodyAim = bAllowProceduralAim && bIsAiming && bHasWeaponIK && bEquippedWeaponRequiresAim;
    const bool bWaistAimActive = bAllowProceduralAim && (bIsAiming || bIsGazeLocked);

    float TargetLowerBodyYawDeg = 0.0f;
    if (bGazeTravelActive)
    {
        const float RawTravelYaw = (LocalMoveForward < -0.20f)
            ? FMath::UnwindDegrees(MoveDirectionAngle - 180.0f)
            : MoveDirectionAngle;
        TargetLowerBodyYawDeg = FMath::Clamp(RawTravelYaw, -85.0f, 85.0f);
    }
    LowerBodyTravelYawDeg = FMath::FInterpTo(
        LowerBodyTravelYawDeg, TargetLowerBodyYawDeg, SafeDeltaSeconds, bGazeTravelActive ? 8.5f : 6.5f);
    if (FMath::Abs(LowerBodyTravelYawDeg) < 0.05f && !bGazeTravelActive)
    {
        LowerBodyTravelYawDeg = 0.0f;
    }

    const float TargetWaistAlpha = bWaistAimActive ? 1.0f : 0.0f;
    WaistAimAlpha = FMath::FInterpTo(WaistAimAlpha, TargetWaistAlpha, SafeDeltaSeconds, bWaistAimActive ? 9.0f : 7.0f);
    if (WaistAimAlpha < 0.005f && !bWaistAimActive)
    {
        WaistAimAlpha = 0.0f;
    }

    const bool bFullUpperBodyAim = bGazeTravelActive || bWeaponUpperBodyAim;
    const float TargetUpperBodyAlpha = bFullUpperBodyAim ? 1.0f : 0.0f;
    UpperBodyAimAlpha = FMath::FInterpTo(
        UpperBodyAimAlpha, TargetUpperBodyAlpha, SafeDeltaSeconds, bFullUpperBodyAim ? 9.5f : 7.5f);
    if (UpperBodyAimAlpha < 0.005f && !bFullUpperBodyAim)
    {
        UpperBodyAimAlpha = 0.0f;
    }

    float TargetAimYawDeg = 0.0f;
    float TargetAimPitchDeg = 0.0f;
    if ((bWaistAimActive || bFullUpperBodyAim) && IsValid(CharacterOwner) && !PlanarRight.IsNearlyZero())
    {
        const FVector AimDirWS = CharacterOwner->GetBaseAimRotation().Vector().GetSafeNormal();
        const FVector PlanarAim = FVector::VectorPlaneProject(AimDirWS, GravityUp).GetSafeNormal();
        if (!PlanarAim.IsNearlyZero())
        {
            const double AimFwdDot = FVector::DotProduct(PlanarAim, PlanarForward);
            const double AimRightDot = FVector::DotProduct(PlanarAim, PlanarRight);
            TargetAimYawDeg = FMath::Clamp(static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(AimRightDot, AimFwdDot))), -75.0f, 75.0f);
        }
        const double AimUpDot = FMath::Clamp(FVector::DotProduct(AimDirWS, GravityUp), -1.0, 1.0);
        TargetAimPitchDeg = FMath::Clamp(static_cast<float>(FMath::RadiansToDegrees(FMath::Asin(AimUpDot))), -55.0f, 55.0f);
    }
    AimYawOffsetDeg = FMath::FInterpTo(AimYawOffsetDeg, TargetAimYawDeg, SafeDeltaSeconds, 12.0f);
    AimPitchOffsetDeg = FMath::FInterpTo(AimPitchOffsetDeg, TargetAimPitchDeg, SafeDeltaSeconds, 12.0f);

    // Foot IK is enabled for grounded locomotion AND ground ragdoll GetUp recovery (never airborne, flying, swimming, diving, or active ragdoll).
    const bool bGroundGetUpRecovery = bIsGettingUp && !bIsRagdoll && !bIsWaterRagdollRecovery;
    bEnableFootIK = bIsGrounded && !bIsFalling && !bIsFlying && !bIsSwimming && !bIsDiving
        && (!bRagdollLikeState || bGroundGetUpRecovery);
    const float TargetFootIKAlpha = bEnableFootIK ? 1.0f : 0.0f;
    FootIKAlpha = FMath::FInterpTo(FootIKAlpha, TargetFootIKAlpha, SafeDeltaSeconds, bEnableFootIK ? 10.0f : 16.0f);
    if (FootIKAlpha < 0.005f && !bEnableFootIK)
    {
        FootIKAlpha = 0.0f;
    }

    const float MaxSwim = Movement->MaxSwimSpeed;
    const float TargetUpSpeed = (bIsSwimming && MaxSwim > KINDA_SMALL_NUMBER)
        ? FMath::Clamp(FVector::DotProduct(Velocity, GravityUp) / MaxSwim, -0.9f, 0.9f)
        : 0.0f;
    const float UpSpeedInterpRate = bIsSwimming
        ? CharacterAnimTuning::SwimVerticalSpeedInterpRate
        : CharacterAnimTuning::SwimVerticalSpeedReturnInterpRate;
    UpSpeed = FMath::FInterpTo(UpSpeed, TargetUpSpeed, SafeDeltaSeconds, UpSpeedInterpRate);
    if (FMath::Abs(UpSpeed) < CharacterAnimTuning::SwimVerticalSpeedDeadZone
        && FMath::Abs(TargetUpSpeed) < CharacterAnimTuning::SwimVerticalSpeedDeadZone)
    {
        UpSpeed = 0.0f;
    }

    if (!bWaterRagdollState && bIsSwimming && FVector::DotProduct(Velocity, GravityUp) < -CharacterAnimTuning::MinDivingVelocity)
    {
        const FVector Start = Movement->GetActorLocation();
        const float TraceDistance = CharacterAnimTuning::MinDivingVelocity
            + FMath::Abs(FVector::DotProduct(Velocity, GravityUp)) * FMath::Min(SafeDeltaSeconds, 1.0f);
        const FVector End = Start - GravityUp * TraceDistance;

        if (ACharacter* Owner = Movement->GetCharacterOwner())
        {
            bIsDiving = !FPhysicsHelper::Raycast(Owner, Start, End);
        }
        else
        {
            bIsDiving = false;
        }
    }
    else
    {
        bIsDiving = false;
    }
}

void UCharacterAnimInstance::PlayFootstep(EControllerHand FootSide)
{
    if (!IsInGameThread()) return;
    auto* Character = Cast<ACharacterController>(GetOwningActor());
    USkeletalMeshComponent* Mesh = GetSkelMeshComponent();
    if (!IsValid(Character) || !IsValid(Mesh) || Character->GetMesh() != Mesh) return;
    Character->TriggerFootstepTrace(FootSide);
}

void UCharacterAnimInstance::AnimNotify_FootstepLeft() { PlayFootstep(EControllerHand::Left); }
void UCharacterAnimInstance::AnimNotify_FootstepRight() { PlayFootstep(EControllerHand::Right); }

void UCharacterAnimInstance::NativeUpdateAnimation(float DeltaSeconds)
{
    Super::NativeUpdateAnimation(DeltaSeconds);
    RefreshCharacterAnimationState(DeltaSeconds);
}

void UCharacterAnimInstance::NativeInitializeAnimation()
{
    Super::NativeInitializeAnimation();
    ResetRuntimeAnimationState();
    EnsureSlotArraysInitialized();
    InstallDefaultAnimationsFromRegistry();
    RefreshCachedReferences();
    RefreshCharacterAnimationState(0.0f);
    if (auto* Character = Cast<ACharacterController>(GetOwningActor()))
    {
        InstallModelAnimations(Character->GetModelAnimations());
    }
}


UAnimSequence* UCharacterAnimInstance::ResolveModelAnimation(UAnimSequence* DefaultSequence) const
{
    const auto* Replacement = ModelSequenceOverrides.Find(DefaultSequence);
    return Replacement ? Replacement->Get() : DefaultSequence;
}

UBlendSpace* UCharacterAnimInstance::ResolveModelBlendSpace(UBlendSpace* DefaultBlendSpace) const
{
    const auto* Replacement = ModelBlendSpaceOverrides.Find(DefaultBlendSpace);
    return Replacement ? Replacement->Get() : DefaultBlendSpace;
}

void UCharacterAnimInstance::InstallModelAnimations(const TMap<FName, TObjectPtr<UAnimSequence>>& Clips)
{
    check(IsInGameThread());
    if (auto* Mesh = GetSkelMeshComponent()) Mesh->HandleExistingParallelEvaluationTask(true, true);
    EnsureSlotArraysInitialized();
    ModelSequenceOverrides.Reset();
    ModelBlendSpaceOverrides.Reset();

    // Sync generic entity clip library with incoming .v3d clips and restore default humanoid slots.
    RegisterClips(Clips);
    for (int32 i = 0; i < AnimSlotCount; ++i)
    {
        ActiveSlotSequences[i] = DefaultSlotSequences[i];
        if (UAnimSequence* DefaultSeq = DefaultSlotSequences[i].Get(); IsValid(DefaultSeq))
        {
            const FName KeyName(GetReservedAnimationKey(static_cast<ECharacterAnimSlot>(i)));
            if (!RegisteredClips.Contains(KeyName))
            {
                RegisteredClips.Add(KeyName, DefaultSeq);
            }
        }
    }

    if (Clips.IsEmpty()) return;

    TArray<FName> Names;
    Clips.GetKeys(Names);
    Names.Sort(FNameLexicalLess());
    TMap<FString, UAnimSequence*> Named;
    for (const FName Name : Names)
    {
        const FString Canonical = V3DModelAnimation::ResolveAnimationKey(Name.ToString());
        if (Canonical.IsEmpty()) continue;
        if (Named.Contains(Canonical))
        {
            if (!Name.ToString().Equals(Canonical, ESearchCase::IgnoreCase)) continue;
        }
        if (const TObjectPtr<UAnimSequence>* FoundClip = Clips.Find(Name); FoundClip && IsValid(*FoundClip))
        {
            Named.Add(Canonical, *FoundClip);
        }
    }

    auto FindByCandidates = [&](const FString& QueryName) -> UAnimSequence*
    {
        for (const FString& Key : V3DModelAnimation::GetAnimationCandidates(QueryName))
        {
            if (UAnimSequence** Clip = Named.Find(Key))
            {
                return *Clip;
            }
        }
        return nullptr;
    };

    // 1. Override native C++ humanoid animation graph slots by reserved V3D key (walk.forward, run.backward, turn.left, jump, mantle, ...).
    for (int32 i = 0; i < AnimSlotCount; ++i)
    {
        const ECharacterAnimSlot Slot = static_cast<ECharacterAnimSlot>(i);
        const FString ReservedKey(GetReservedAnimationKey(Slot));
        if (UAnimSequence* Replacement = FindByCandidates(ReservedKey))
        {
            ActiveSlotSequences[i] = Replacement;
        }
    }

    // 2. Override explicit sequence/BlendSpace lookup tables for custom AnimBP subclasses and tests.
    auto FindReplacement = [&](UAnimSequence* Default) -> UAnimSequence*
    {
        return Default ? FindByCandidates(Default->GetName()) : nullptr;
    };
    for (UAnimSequence* Default : DefaultModelSequences)
    {
        if (UAnimSequence* Replacement = FindReplacement(Default))
        {
            ModelSequenceOverrides.Add(Default, Replacement);
        }
    }
    for (UBlendSpace* Default : DefaultModelBlendSpaces)
    {
        if (!Default) continue;
        TMap<UObject*, UObject*> Replacements;
        for (const FBlendSample& Sample : Default->GetBlendSamples())
        {
            if (UAnimSequence* Replacement = FindReplacement(Sample.Animation))
            {
                Replacements.Add(Sample.Animation, Replacement);
            }
        }
        if (Replacements.IsEmpty()) continue;
        UBlendSpace* Instance = DuplicateObject<UBlendSpace>(Default, this);
        if (!Instance) continue;
        Instance->SetFlags(RF_Transient);
        Instance->ClearFlags(RF_Public | RF_Standalone);
        FArchiveReplaceObjectRef<UObject> Replace(Instance, Replacements,
            EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
        UAnimationAsset* RuntimeAnimation = Instance;
        if (TArray<FName>* MarkerNames = RuntimeAnimation->GetUniqueMarkerNames())
        {
            MarkerNames->Reset();
        }
        Instance->bAllowMarkerBasedSync = false;
        ModelBlendSpaceOverrides.Add(Default, Instance);
    }
}
