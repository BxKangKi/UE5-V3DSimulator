// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "Widgets/SLeafWidget.h"
#include "Dom/JsonObject.h"
#include "Format/v3d.h"
#include "System/WorldArchive.h"
#include "Types/WidgetActiveTimerDelegate.h"
#include "Styling/SlateBrush.h"
#include "UObject/StrongObjectPtr.h"
#include "Engine/Texture2D.h"

/**
 * Interactive read-only 3D wireframe + live JSON overlay + skeletal animation preview
 * (colliders, lights, transform, hand grips, muzzle, and animated skinned mesh / skeleton bones).
 */
class SV3DModelPreview : public SLeafWidget
{
public:
    SLATE_BEGIN_ARGS(SV3DModelPreview) {} SLATE_END_ARGS()
    void Construct(const FArguments&) { SetClipping(EWidgetClipping::ClipToBounds); }
    virtual ~SV3DModelPreview() override;

    struct FMaterialPreviewData
    {
        FString MaterialName;
        FLinearColor BaseColorFactor = FLinearColor::White;
        FLinearColor EmissiveFactor = FLinearColor::Black;
        float MetallicFactor = 0.0f;
        float RoughnessFactor = 1.0f;
        float AlphaCutoff = 0.5f;
        FString AlphaMode = TEXT("Opaque");
        bool bDoubleSided = false;
        bool bHasBaseColorTexture = false;
        bool bHasMetallicRoughnessTexture = false;
        bool bHasNormalTexture = false;
        bool bHasEmissiveTexture = false;
        FString PhysicalMaterial;
        int32 SphereWidth = 0;
        int32 SphereHeight = 0;
        TArray<uint8> SphereBGRA;
        int32 AlbedoWidth = 0;
        int32 AlbedoHeight = 0;
        TArray<uint8> AlbedoBGRA;
    };

    void SetModel(const FGWorldBuildModel& Model);
    void SetSingleNodeGeometry(const FString& NodeName, TArray<TPair<FVector, FVector>>&& InEdges, const FBox& InBounds);
    void SetMaterialPreview(const FMaterialPreviewData& InData);
    void ClearMaterialPreview();
    bool IsShowingMaterialPreview() const { return bShowingMaterialPreview; }
    const FString& GetFocusedNodeName() const { return FocusedNodeName; }
    void ClearModel();
    void SetOverlaysFromJson(const TSharedPtr<FJsonObject>& Json);
    void ClearOverlays();
    void ResetCamera();

    // Animation playback controls
    bool HasAnimations() const { return !Animations.IsEmpty(); }
    int32 GetAnimationCount() const { return Animations.Num(); }
    int32 GetActiveAnimationIndex() const { return ActiveAnimationIndex; }
    FString GetActiveAnimationName() const;
    float GetAnimationTime() const { return AnimationTime; }
    float GetAnimationDuration() const;
    bool IsAnimationPlaying() const { return bAnimationPlaying && !Animations.IsEmpty(); }
    float GetAnimationPlayRate() const { return AnimationPlayRate; }
    void SetAnimationPlaying(bool bPlay);
    void ToggleAnimationPlaying();
    void SelectAnimation(int32 Index);
    void StepAnimation(int32 Delta);
    void SetAnimationPlayRate(float Rate);
    void SetShowSkeleton(bool bShow);
    bool IsShowingSkeleton() const { return bShowSkeleton; }

    // Morph target (blend shape / expression) live preview controls
    bool HasMorphTargets() const { return !MorphTargetNames.IsEmpty(); }
    const TArray<FString>& GetMorphTargetNames() const { return MorphTargetNames; }
    void SetMorphTargetWeight(const FString& Name, float Weight);
    void SetMorphTargetWeights(const TMap<FString, float>& Weights);
    void ClearMorphTargetWeights();
    float GetMorphTargetWeight(const FString& Name) const;

    virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(320, 320); }
    virtual int32 OnPaint(const FPaintArgs&, const FGeometry&, const FSlateRect&, FSlateWindowElementList&, int32,
        const FWidgetStyle&, bool) const override;
    virtual FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent& Event) override;
    virtual FReply OnMouseButtonUp(const FGeometry&, const FPointerEvent& Event) override;
    virtual FReply OnMouseButtonDoubleClick(const FGeometry&, const FPointerEvent& Event) override;
    virtual FReply OnMouseMove(const FGeometry&, const FPointerEvent& Event) override;
    virtual FReply OnMouseWheel(const FGeometry&, const FPointerEvent& Event) override;

private:
    struct FOverlayLine
    {
        FVector A = FVector::ZeroVector;
        FVector B = FVector::ZeroVector;
        FLinearColor Color = FLinearColor::White;
        float Thickness = 1.5f;
    };

    struct FOverlayLabel
    {
        FVector Position = FVector::ZeroVector;
        FString Text;
        FLinearColor Color = FLinearColor::White;
    };

    struct FPreviewBone
    {
        FName Name;
        int32 ParentIndex = INDEX_NONE;
        FTransform LocalBindTransform = FTransform::Identity;
        FTransform InvBindWorldTransform = FTransform::Identity;
    };

    struct FPreviewSkin
    {
        int32 SkinIndex = INDEX_NONE;
        FTransform NodeWorldTransform = FTransform::Identity;
        TArray<FPreviewBone> Bones;
        TMap<FName, int32> BoneNameToIndex;
    };

    struct FPreviewMorphDelta
    {
        int32 MorphIndex = INDEX_NONE;
        FVector3f Delta = FVector3f::ZeroVector;
    };

    struct FPreviewSkinnedVertex
    {
        FVector BindPos = FVector::ZeroVector;
        int32 BoneIdx[4] = { INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE };
        float Weight[4] = { 0.f, 0.f, 0.f, 0.f };
        TArray<FPreviewMorphDelta> MorphDeltas;
    };

    struct FPreviewMorphTriangle
    {
        int32 EdgeStartIndex = 0;
        FTransform NodeWorldTransform = FTransform::Identity;
        FVector BasePos[3] = { FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector };
        TArray<FPreviewMorphDelta> Deltas[3];
    };

    struct FPreviewSkinnedTriangle
    {
        int32 SkinArrayIndex = INDEX_NONE;
        int32 EdgeStartIndex = 0; // Index into Edges (3 consecutive edges per triangle)
        FPreviewSkinnedVertex Verts[3];
    };

    void UpdateEffectiveBounds();
    void StopAnimationTimer();
    void EnsureAnimationTimer();
    EActiveTimerReturnType HandleAnimationTick(double InCurrentTime, float InDeltaTime);
    void EvaluateAnimationPose();
    void ApplyMorphPreview();
    void AddBoxLines(const FVector& LocalCenter, const FVector& HalfExtents, const FTransform& Xform,
        const FLinearColor& Color, float Thickness, FBox& OutBounds);
    void AddSphereLines(const FVector& LocalCenter, float SphereRadius, const FTransform& Xform,
        const FLinearColor& Color, float Thickness, FBox& OutBounds, int32 Segments = 20);
    void AddCapsuleLines(const FVector& LocalCenter, float CapsuleRadius, float HalfHeight, const FTransform& Xform,
        const FLinearColor& Color, float Thickness, FBox& OutBounds);
    void AddAxisGizmo(const FTransform& Xform, float AxisLength, const FLinearColor& HighlightColor, FBox& OutBounds);
    void AddCrossMarker(const FVector& Pos, float Size, const FLinearColor& Color, FBox& OutBounds);

    TArray<TPair<FVector, FVector>> Edges;
    TMap<FString, FTransform> NodeWorldTransforms;
    FString FocusedNodeName;
    TArray<FOverlayLine> OverlayLines;
    TArray<FOverlayLabel> OverlayLabels;

    // Animation & skinning state (zero per-frame heap allocations during playback)
    TArray<v3d::animation> Animations;
    TArray<FPreviewSkin> Skins;
    TArray<FPreviewSkinnedTriangle> SkinnedTriangles;
    TArray<TPair<FVector, FVector>> SkeletonBoneLines;
    TArray<FTransform> ScratchAnimCS;
    TArray<FTransform> ScratchSkinDelta;
    TWeakPtr<FActiveTimerHandle> AnimationTimerHandle;
    int32 ActiveAnimationIndex = INDEX_NONE;
    float AnimationTime = 0.f;
    float AnimationPlayRate = 1.f;
    bool bAnimationPlaying = false;
    bool bShowSkeleton = true;

    // Morph target (blend shape) preview data
    TArray<FString> MorphTargetNames;
    TMap<FString, int32> MorphTargetNameToIndex;
    TArray<float> MorphTargetWeightArray;
    TArray<FPreviewMorphTriangle> MorphTriangles;

    FVector ModelCenter = FVector::ZeroVector;
    float ModelRadius = 1.f;
    bool bHasModel = false;

    FVector OverlayCenter = FVector::ZeroVector;
    float OverlayRadius = 1.f;
    bool bHasOverlays = false;

    bool bShowingMaterialPreview = false;
    FMaterialPreviewData MaterialPreviewInfo;
    TStrongObjectPtr<UTexture2D> MaterialSphereTexture;
    TStrongObjectPtr<UTexture2D> MaterialAlbedoTexture;
    FSlateBrush MaterialSphereBrush;
    FSlateBrush MaterialAlbedoBrush;

    FVector Center = FVector::ZeroVector;
    FVector PanOffset = FVector::ZeroVector;
    float Radius = 100.f;
    float Yaw = 30.f;
    float Pitch = -20.f;
    float Zoom = 1.f;
    bool bOrbiting = false;
    bool bPanning = false;
};
