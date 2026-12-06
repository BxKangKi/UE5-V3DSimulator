// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "SV3DModelPreview.h"
#include "Rendering/DrawElements.h"
#include "Framework/Application/SlateApplication.h"
#include "Styling/CoreStyle.h"
#include "InputCoreTypes.h"
#include "Simulator/NodeTokenLibrary.h"
#include "Model/ModelData.h"
#include "System/ItemIconGenerator.h"
#include "UObject/Package.h"

namespace
{
    double ReadJsonNum(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key, double DefaultValue = 0.0)
    {
        if (!Obj.IsValid()) return DefaultValue;
        double Out = DefaultValue;
        return Obj->TryGetNumberField(Key, Out) && FMath::IsFinite(Out) ? Out : DefaultValue;
    }

    FVector ReadJsonVec(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Prefix = TEXT(""), double DefaultVal = 0.0)
    {
        const FString P(Prefix);
        return FVector(
            ReadJsonNum(Obj, *(P + TEXT("X")), DefaultVal),
            ReadJsonNum(Obj, *(P + TEXT("Y")), DefaultVal),
            ReadJsonNum(Obj, *(P + TEXT("Z")), DefaultVal));
    }

    FTransform ReadJsonTransform(const TSharedPtr<FJsonObject>& Obj)
    {
        if (!Obj.IsValid()) return FTransform::Identity;
        const FVector Loc = ReadJsonVec(Obj, TEXT(""), 0.0);
        const FRotator Rot(
            ReadJsonNum(Obj, TEXT("Pitch"), 0.0),
            ReadJsonNum(Obj, TEXT("Yaw"), 0.0),
            ReadJsonNum(Obj, TEXT("Roll"), 0.0));
        const FVector Scale(
            FMath::Clamp(ReadJsonNum(Obj, TEXT("ScaleX"), 1.0), 0.01, 1000.0),
            FMath::Clamp(ReadJsonNum(Obj, TEXT("ScaleY"), 1.0), 0.01, 1000.0),
            FMath::Clamp(ReadJsonNum(Obj, TEXT("ScaleZ"), 1.0), 0.01, 1000.0));
        return FTransform(Rot, Loc, Scale);
    }

    FORCEINLINE FVector SampleTrackVec3(const std::vector<v3d::vec3>& Keys, const int32 F0, const int32 F1, const float Alpha, const FVector& Fallback)
    {
        if (Keys.empty()) return Fallback;
        const std::size_t I0 = static_cast<std::size_t>(FMath::Clamp(F0, 0, static_cast<int32>(Keys.size()) - 1));
        const std::size_t I1 = static_cast<std::size_t>(FMath::Clamp(F1, 0, static_cast<int32>(Keys.size()) - 1));
        const FVector A(Keys[I0].x, Keys[I0].y, Keys[I0].z);
        const FVector B(Keys[I1].x, Keys[I1].y, Keys[I1].z);
        return FMath::Lerp(A, B, static_cast<FVector::FReal>(Alpha));
    }

    FORCEINLINE FQuat SampleTrackQuat(const std::vector<v3d::vec4>& Keys, const int32 F0, const int32 F1, const float Alpha, const FQuat& Fallback)
    {
        if (Keys.empty()) return Fallback;
        const std::size_t I0 = static_cast<std::size_t>(FMath::Clamp(F0, 0, static_cast<int32>(Keys.size()) - 1));
        const std::size_t I1 = static_cast<std::size_t>(FMath::Clamp(F1, 0, static_cast<int32>(Keys.size()) - 1));
        const FQuat A = FQuat(Keys[I0].x, Keys[I0].y, Keys[I0].z, Keys[I0].w).GetNormalized();
        const FQuat B = FQuat(Keys[I1].x, Keys[I1].y, Keys[I1].z, Keys[I1].w).GetNormalized();
        return FQuat::Slerp(A, B, Alpha).GetNormalized();
    }
}

SV3DModelPreview::~SV3DModelPreview()
{
    StopAnimationTimer();
    ClearMaterialPreview();
}

void SV3DModelPreview::StopAnimationTimer()
{
    if (TSharedPtr<FActiveTimerHandle> Handle = AnimationTimerHandle.Pin())
    {
        UnRegisterActiveTimer(Handle.ToSharedRef());
    }
    AnimationTimerHandle.Reset();
}

void SV3DModelPreview::EnsureAnimationTimer()
{
    if (!bAnimationPlaying || Animations.IsEmpty())
    {
        StopAnimationTimer();
        return;
    }
    if (!AnimationTimerHandle.IsValid())
    {
        AnimationTimerHandle = RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateSP(this, &SV3DModelPreview::HandleAnimationTick));
    }
}

EActiveTimerReturnType SV3DModelPreview::HandleAnimationTick(double /*InCurrentTime*/, float InDeltaTime)
{
    if (!bAnimationPlaying || Animations.IsEmpty() || !Animations.IsValidIndex(ActiveAnimationIndex))
    {
        AnimationTimerHandle.Reset();
        return EActiveTimerReturnType::Stop;
    }

    const float Duration = GetAnimationDuration();
    if (Duration > KINDA_SMALL_NUMBER)
    {
        const float SafeDt = FMath::Clamp(InDeltaTime, 0.0f, 0.1f);
        AnimationTime += SafeDt * AnimationPlayRate;
        AnimationTime = FMath::Fmod(AnimationTime, Duration);
        if (AnimationTime < 0.0f) AnimationTime += Duration;
    }

    EvaluateAnimationPose();
    Invalidate(EInvalidateWidgetReason::Paint);
    return EActiveTimerReturnType::Continue;
}

FString SV3DModelPreview::GetActiveAnimationName() const
{
    if (!Animations.IsValidIndex(ActiveAnimationIndex)) return FString();
    const std::string& RawName = Animations[ActiveAnimationIndex].name;
    return RawName.empty()
        ? FString::Printf(TEXT("Animation_%d"), ActiveAnimationIndex)
        : UTF8_TO_TCHAR(RawName.c_str());
}

float SV3DModelPreview::GetAnimationDuration() const
{
    if (!Animations.IsValidIndex(ActiveAnimationIndex)) return 0.f;
    const float D = Animations[ActiveAnimationIndex].duration;
    return (FMath::IsFinite(D) && D > 0.f) ? D : 0.f;
}

void SV3DModelPreview::SetAnimationPlaying(bool bPlay)
{
    bAnimationPlaying = bPlay && !Animations.IsEmpty();
    if (bAnimationPlaying)
    {
        EnsureAnimationTimer();
    }
    else
    {
        StopAnimationTimer();
    }
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::ToggleAnimationPlaying()
{
    SetAnimationPlaying(!bAnimationPlaying);
}

void SV3DModelPreview::SelectAnimation(int32 Index)
{
    if (Animations.IsEmpty())
    {
        ActiveAnimationIndex = INDEX_NONE;
        AnimationTime = 0.f;
        StopAnimationTimer();
        return;
    }
    const int32 Count = Animations.Num();
    ActiveAnimationIndex = ((Index % Count) + Count) % Count;
    AnimationTime = 0.f;
    EvaluateAnimationPose();
    EnsureAnimationTimer();
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::StepAnimation(int32 Delta)
{
    if (Animations.IsEmpty()) return;
    SelectAnimation((ActiveAnimationIndex == INDEX_NONE ? 0 : ActiveAnimationIndex) + Delta);
}

void SV3DModelPreview::SetAnimationPlayRate(float Rate)
{
    if (!FMath::IsFinite(Rate)) return;
    AnimationPlayRate = FMath::Clamp(Rate, 0.1f, 4.0f);
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::SetShowSkeleton(bool bShow)
{
    bShowSkeleton = bShow;
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::EvaluateAnimationPose()
{
    SkeletonBoneLines.Reset();
    if (!Animations.IsValidIndex(ActiveAnimationIndex) || Skins.IsEmpty()) return;

    const v3d::animation& Clip = Animations[ActiveAnimationIndex];
    const int32 FrameCount = static_cast<int32>(Clip.frame_count);
    const float Fps = (FMath::IsFinite(Clip.frames_per_second) && Clip.frames_per_second > 0.f) ? Clip.frames_per_second : 30.f;
    const float Duration = GetAnimationDuration();
    const float ClampedTime = Duration > KINDA_SMALL_NUMBER ? FMath::Fmod(FMath::Max(0.f, AnimationTime), Duration) : 0.f;

    int32 F0 = 0;
    int32 F1 = 0;
    float Alpha = 0.f;
    if (FrameCount > 1)
    {
        const float ExactFrame = ClampedTime * Fps;
        F0 = FMath::FloorToInt(ExactFrame) % FrameCount;
        F1 = (F0 + 1) % FrameCount;
        Alpha = FMath::Frac(ExactFrame);
    }

    // Find matching skin (by Clip.skin_index, or fallback to first skin).
    int32 TargetSkinArrIdx = INDEX_NONE;
    for (int32 S = 0; S < Skins.Num(); ++S)
    {
        if (Skins[S].SkinIndex == Clip.skin_index)
        {
            TargetSkinArrIdx = S;
            break;
        }
    }
    if (TargetSkinArrIdx == INDEX_NONE) TargetSkinArrIdx = 0;

    const FPreviewSkin& Skin = Skins[TargetSkinArrIdx];
    const int32 BoneCount = Skin.Bones.Num();
    if (BoneCount <= 0) return;

    ScratchAnimCS.SetNum(BoneCount, EAllowShrinking::No);
    ScratchSkinDelta.SetNum(BoneCount, EAllowShrinking::No);

    // Map animation tracks to bone indices (fast path: tracks are stored in bone order by V3DModelAnimation::Capture).
    for (int32 B = 0; B < BoneCount; ++B)
    {
        const FPreviewBone& Bone = Skin.Bones[B];
        const v3d::animation_track* Track = nullptr;
        if (B < static_cast<int32>(Clip.tracks.size())
            && FName(UTF8_TO_TCHAR(Clip.tracks[static_cast<std::size_t>(B)].bone_name.c_str())) == Bone.Name)
        {
            Track = &Clip.tracks[static_cast<std::size_t>(B)];
        }
        else
        {
            for (const v3d::animation_track& Candidate : Clip.tracks)
            {
                if (FName(UTF8_TO_TCHAR(Candidate.bone_name.c_str())) == Bone.Name)
                {
                    Track = &Candidate;
                    break;
                }
            }
        }

        FTransform Local = Bone.LocalBindTransform;
        if (Track)
        {
            Local.SetTranslation(SampleTrackVec3(Track->positions, F0, F1, Alpha, Local.GetTranslation()));
            Local.SetRotation(SampleTrackQuat(Track->rotations, F0, F1, Alpha, Local.GetRotation()));
            Local.SetScale3D(SampleTrackVec3(Track->scales, F0, F1, Alpha, Local.GetScale3D()));
        }

        const int32 P = Bone.ParentIndex;
        ScratchAnimCS[B] = (P >= 0 && P < B) ? (Local * ScratchAnimCS[P]) : Local;
        ScratchSkinDelta[B] = Bone.InvBindWorldTransform * ScratchAnimCS[B];
    }

    // Build skeleton bone visualization lines in model world space.
    SkeletonBoneLines.Reserve(BoneCount);
    for (int32 B = 0; B < BoneCount; ++B)
    {
        const int32 P = Skin.Bones[B].ParentIndex;
        if (P >= 0 && P < BoneCount)
        {
            const FVector ChildPos = Skin.NodeWorldTransform.TransformPosition(ScratchAnimCS[B].GetLocation());
            const FVector ParentPos = Skin.NodeWorldTransform.TransformPosition(ScratchAnimCS[P].GetLocation());
            if (!ChildPos.ContainsNaN() && !ParentPos.ContainsNaN())
            {
                SkeletonBoneLines.Emplace(ParentPos, ChildPos);
            }
        }
    }

    // Apply Linear Blend Skinning (LBS) to sampled preview triangles belonging to this skin.
    for (const FPreviewSkinnedTriangle& Tri : SkinnedTriangles)
    {
        if (Tri.SkinArrayIndex != TargetSkinArrIdx) continue;
        if (Tri.EdgeStartIndex < 0 || Tri.EdgeStartIndex + 2 >= Edges.Num()) continue;

        FVector OutPts[3];
        for (int32 V = 0; V < 3; ++V)
        {
            const FPreviewSkinnedVertex& Vert = Tri.Verts[V];
            FVector MorphedBindPos = Vert.BindPos;
            for (const FPreviewMorphDelta& MD : Vert.MorphDeltas)
            {
                if (MorphTargetWeightArray.IsValidIndex(MD.MorphIndex))
                {
                    const float MW = MorphTargetWeightArray[MD.MorphIndex];
                    if (FMath::Abs(MW) > KINDA_SMALL_NUMBER)
                    {
                        MorphedBindPos += FVector(MD.Delta) * static_cast<FVector::FReal>(MW);
                    }
                }
            }
            FVector Blended = FVector::ZeroVector;
            float TotalWeight = 0.f;
            for (int32 K = 0; K < 4; ++K)
            {
                const float W = Vert.Weight[K];
                const int32 BIdx = Vert.BoneIdx[K];
                if (W > KINDA_SMALL_NUMBER && BIdx >= 0 && BIdx < BoneCount)
                {
                    Blended += ScratchSkinDelta[BIdx].TransformPosition(MorphedBindPos) * static_cast<FVector::FReal>(W);
                    TotalWeight += W;
                }
            }
            const FVector LocalPos = (TotalWeight > KINDA_SMALL_NUMBER)
                ? (Blended / static_cast<FVector::FReal>(TotalWeight))
                : MorphedBindPos;
            OutPts[V] = Skin.NodeWorldTransform.TransformPosition(LocalPos);
        }

        if (!OutPts[0].ContainsNaN() && !OutPts[1].ContainsNaN() && !OutPts[2].ContainsNaN())
        {
            Edges[Tri.EdgeStartIndex]     = TPair<FVector, FVector>(OutPts[0], OutPts[1]);
            Edges[Tri.EdgeStartIndex + 1] = TPair<FVector, FVector>(OutPts[1], OutPts[2]);
            Edges[Tri.EdgeStartIndex + 2] = TPair<FVector, FVector>(OutPts[2], OutPts[0]);
        }
    }
}

void SV3DModelPreview::ApplyMorphPreview()
{
    if (!Animations.IsEmpty() && Animations.IsValidIndex(ActiveAnimationIndex) && !Skins.IsEmpty())
    {
        EvaluateAnimationPose();
    }
    for (const FPreviewMorphTriangle& Tri : MorphTriangles)
    {
        if (Tri.EdgeStartIndex < 0 || Tri.EdgeStartIndex + 2 >= Edges.Num()) continue;
        FVector OutPts[3];
        for (int32 V = 0; V < 3; ++V)
        {
            FVector Pos = Tri.BasePos[V];
            for (const FPreviewMorphDelta& MD : Tri.Deltas[V])
            {
                if (MorphTargetWeightArray.IsValidIndex(MD.MorphIndex))
                {
                    const float MW = MorphTargetWeightArray[MD.MorphIndex];
                    if (FMath::Abs(MW) > KINDA_SMALL_NUMBER)
                    {
                        Pos += FVector(MD.Delta) * static_cast<FVector::FReal>(MW);
                    }
                }
            }
            OutPts[V] = Tri.NodeWorldTransform.TransformPosition(Pos);
        }
        if (!OutPts[0].ContainsNaN() && !OutPts[1].ContainsNaN() && !OutPts[2].ContainsNaN())
        {
            Edges[Tri.EdgeStartIndex]     = TPair<FVector, FVector>(OutPts[0], OutPts[1]);
            Edges[Tri.EdgeStartIndex + 1] = TPair<FVector, FVector>(OutPts[1], OutPts[2]);
            Edges[Tri.EdgeStartIndex + 2] = TPair<FVector, FVector>(OutPts[2], OutPts[0]);
        }
    }
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::SetMorphTargetWeight(const FString& Name, const float Weight)
{
    if (const int32* Idx = MorphTargetNameToIndex.Find(Name))
    {
        if (MorphTargetWeightArray.IsValidIndex(*Idx))
        {
            MorphTargetWeightArray[*Idx] = FMath::Clamp(Weight, 0.f, 1.f);
            ApplyMorphPreview();
        }
    }
}

void SV3DModelPreview::SetMorphTargetWeights(const TMap<FString, float>& Weights)
{
    for (float& W : MorphTargetWeightArray) W = 0.f;
    for (const TPair<FString, float>& Pair : Weights)
    {
        if (const int32* Idx = MorphTargetNameToIndex.Find(Pair.Key))
        {
            if (MorphTargetWeightArray.IsValidIndex(*Idx))
            {
                MorphTargetWeightArray[*Idx] = FMath::Clamp(Pair.Value, 0.f, 1.f);
            }
        }
    }
    ApplyMorphPreview();
}

void SV3DModelPreview::ClearMorphTargetWeights()
{
    for (float& W : MorphTargetWeightArray) W = 0.f;
    ApplyMorphPreview();
}

float SV3DModelPreview::GetMorphTargetWeight(const FString& Name) const
{
    if (const int32* Idx = MorphTargetNameToIndex.Find(Name))
    {
        if (MorphTargetWeightArray.IsValidIndex(*Idx))
        {
            return MorphTargetWeightArray[*Idx];
        }
    }
    return 0.f;
}

void SV3DModelPreview::ResetCamera()
{
    Yaw = 30.f;
    Pitch = -20.f;
    Zoom = 1.f;
    PanOffset = FVector::ZeroVector;
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::ClearMaterialPreview()
{
    bShowingMaterialPreview = false;
    MaterialPreviewInfo = FMaterialPreviewData();
    MaterialSphereBrush.SetResourceObject(nullptr);
    MaterialAlbedoBrush.SetResourceObject(nullptr);
    MaterialSphereTexture.Reset();
    MaterialAlbedoTexture.Reset();
}

void SV3DModelPreview::SetMaterialPreview(const FMaterialPreviewData& InData)
{
    StopAnimationTimer();
    ClearMaterialPreview();

    MaterialPreviewInfo = InData;
    // Release raw pixel arrays after uploading to GPU textures to keep memory footprint minimal.
    MaterialPreviewInfo.SphereBGRA.Empty();
    MaterialPreviewInfo.AlbedoBGRA.Empty();

    if (InData.SphereWidth > 0 && InData.SphereHeight > 0
        && InData.SphereBGRA.Num() == InData.SphereWidth * InData.SphereHeight * 4)
    {
        if (UTexture2D* SphereTex = FV3DItemIconGenerator::CreateTextureFromBGRA(
            InData.SphereBGRA, InData.SphereWidth, InData.SphereHeight, GetTransientPackage()))
        {
            MaterialSphereTexture.Reset(SphereTex);
            MaterialSphereBrush.SetResourceObject(SphereTex);
            MaterialSphereBrush.ImageSize = FVector2D(InData.SphereWidth, InData.SphereHeight);
            MaterialSphereBrush.DrawAs = ESlateBrushDrawType::Image;
            MaterialSphereBrush.Tiling = ESlateBrushTileType::NoTile;
        }
    }

    if (InData.AlbedoWidth > 0 && InData.AlbedoHeight > 0
        && InData.AlbedoBGRA.Num() == InData.AlbedoWidth * InData.AlbedoHeight * 4)
    {
        if (UTexture2D* AlbedoTex = FV3DItemIconGenerator::CreateTextureFromBGRA(
            InData.AlbedoBGRA, InData.AlbedoWidth, InData.AlbedoHeight, GetTransientPackage()))
        {
            MaterialAlbedoTexture.Reset(AlbedoTex);
            MaterialAlbedoBrush.SetResourceObject(AlbedoTex);
            MaterialAlbedoBrush.ImageSize = FVector2D(InData.AlbedoWidth, InData.AlbedoHeight);
            MaterialAlbedoBrush.DrawAs = ESlateBrushDrawType::Image;
            MaterialAlbedoBrush.Tiling = ESlateBrushTileType::NoTile;
        }
    }

    bShowingMaterialPreview = MaterialSphereTexture.IsValid();
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::ClearModel()
{
    StopAnimationTimer();
    ClearMaterialPreview();
    Edges.Reset();
    NodeWorldTransforms.Reset();
    FocusedNodeName.Reset();
    Animations.Reset();
    Skins.Reset();
    SkinnedTriangles.Reset();
    SkeletonBoneLines.Reset();
    MorphTargetNames.Reset();
    MorphTargetNameToIndex.Reset();
    MorphTargetWeightArray.Reset();
    MorphTriangles.Reset();
    ActiveAnimationIndex = INDEX_NONE;
    AnimationTime = 0.f;
    bAnimationPlaying = false;
    ModelCenter = FVector::ZeroVector;
    ModelRadius = 1.f;
    bHasModel = false;
    UpdateEffectiveBounds();
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::ClearOverlays()
{
    OverlayLines.Reset();
    OverlayLabels.Reset();
    OverlayCenter = FVector::ZeroVector;
    OverlayRadius = 1.f;
    bHasOverlays = false;
    UpdateEffectiveBounds();
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::UpdateEffectiveBounds()
{
    if (bHasModel)
    {
        Center = ModelCenter;
        Radius = FMath::Max(1.f, ModelRadius);
    }
    else if (bHasOverlays)
    {
        Center = OverlayCenter;
        Radius = FMath::Max(10.f, OverlayRadius);
    }
    else
    {
        Center = FVector::ZeroVector;
        Radius = 100.f;
    }
}

void SV3DModelPreview::SetSingleNodeGeometry(const FString& NodeName, TArray<TPair<FVector, FVector>>&& InEdges, const FBox& InBounds)
{
    StopAnimationTimer();
    ClearMaterialPreview();
    Animations.Reset();
    Skins.Reset();
    SkinnedTriangles.Reset();
    SkeletonBoneLines.Reset();
    MorphTargetNames.Reset();
    MorphTargetNameToIndex.Reset();
    MorphTargetWeightArray.Reset();
    MorphTriangles.Reset();
    ActiveAnimationIndex = INDEX_NONE;
    AnimationTime = 0.f;
    bAnimationPlaying = false;

    Edges = MoveTemp(InEdges);
    NodeWorldTransforms.Reset();
    FocusedNodeName = NodeName;
    if (!FocusedNodeName.IsEmpty())
    {
        NodeWorldTransforms.Add(FocusedNodeName, FTransform::Identity);
    }
    bHasModel = InBounds.IsValid && Edges.Num() >= 3;
    ModelCenter = InBounds.IsValid ? InBounds.GetCenter() : FVector::ZeroVector;
    ModelRadius = InBounds.IsValid ? FMath::Max(1.f, static_cast<float>(InBounds.GetExtent().Size())) : 1.f;
    Zoom = 1.f;
    PanOffset = FVector::ZeroVector;
    UpdateEffectiveBounds();
    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::SetModel(const FGWorldBuildModel& Model)
{
    StopAnimationTimer();
    ClearMaterialPreview();
    Edges.Reset(3000);
    NodeWorldTransforms.Reset();
    FocusedNodeName.Reset();
    Animations = Model.BakedData.Animations;
    Skins.Reset();
    SkinnedTriangles.Reset();
    SkeletonBoneLines.Reset();
    MorphTargetNames.Reset();
    MorphTargetNameToIndex.Reset();
    MorphTargetWeightArray.Reset();
    MorphTriangles.Reset();
    ActiveAnimationIndex = INDEX_NONE;
    AnimationTime = 0.f;
    bAnimationPlaying = false;

    // Precompute baked skin inverse bind poses for real-time CPU preview skinning.
    TMap<int32, int32> SkinIdToArrayIndex;
    TMap<int32, const FGWorldBakedSkin*> BakedSkinsByIndex;
    Skins.Reserve(Model.BakedData.Skins.Num());
    for (const FGWorldBakedSkin& BakedSkin : Model.BakedData.Skins)
    {
        const int32 ArrIdx = Skins.Num();
        FPreviewSkin& PreviewSkin = Skins.AddDefaulted_GetRef();
        PreviewSkin.SkinIndex = BakedSkin.SkinIndex;
        PreviewSkin.Bones.SetNum(BakedSkin.Bones.Num());
        TArray<FTransform> BindCS;
        BindCS.SetNum(BakedSkin.Bones.Num());
        for (int32 B = 0; B < BakedSkin.Bones.Num(); ++B)
        {
            const FGWorldBakedBone& SrcBone = BakedSkin.Bones[B];
            FPreviewBone& DstBone = PreviewSkin.Bones[B];
            DstBone.Name = FName(*SrcBone.Name);
            DstBone.ParentIndex = SrcBone.ParentIndex;
            DstBone.LocalBindTransform = SrcBone.Transform;
            BindCS[B] = (SrcBone.ParentIndex >= 0 && SrcBone.ParentIndex < B)
                ? (SrcBone.Transform * BindCS[SrcBone.ParentIndex])
                : SrcBone.Transform;
            DstBone.InvBindWorldTransform = BindCS[B].Inverse();
            PreviewSkin.BoneNameToIndex.Add(DstBone.Name, B);
        }
        SkinIdToArrayIndex.Add(BakedSkin.SkinIndex, ArrIdx);
        BakedSkinsByIndex.Add(BakedSkin.SkinIndex, &BakedSkin);
    }

    FBox Bounds(ForceInit);
    // Repeated instances can refer to the same source mesh. Preserve the first entry
    // for duplicate source indices, matching the former linear lookup.
    TMap<int32, const FGWorldBakedMesh*> MeshesByIndex;
    MeshesByIndex.Reserve(Model.BakedData.Meshes.Num());
    for (const FGWorldBakedMesh& Mesh : Model.BakedData.Meshes)
        MeshesByIndex.FindOrAdd(Mesh.MeshIndex, &Mesh);
    TMap<int32, const FGWorldNodeTransform*> Nodes;
    Nodes.Reserve(Model.Metadata.NodeTransforms.Num());
    for (const auto& Node : Model.Metadata.NodeTransforms) Nodes.Add(Node.NodeIndex, &Node);

    const bool bCaptureSkinning = !Animations.IsEmpty() && !Skins.IsEmpty();

    TSet<FName> PreviewPrimaryBases;
    for (const auto& Node : Model.Metadata.NodeTransforms)
    {
        if (Node.MeshIndex < 0) continue;
        const FSimulatorParsedNodeName P = USimulatorNodeTokenLibrary::ParseNodeName(Node.Name);
        if (!P.HasEffectiveToken(TEXT("LOD1")) && !P.HasEffectiveToken(TEXT("LOD2"))
            && !P.HasEffectiveToken(TEXT("LOD3")))
        {
            const FName BaseKey(*P.BaseName.TrimStartAndEnd());
            if (!BaseKey.IsNone()) PreviewPrimaryBases.Add(BaseKey);
        }
    }
    for (const auto& Node : Model.Metadata.NodeTransforms)
    {
        if (Node.MeshIndex < 0) continue;
        const FSimulatorParsedNodeName Parsed = USimulatorNodeTokenLibrary::ParseNodeName(Node.Name);
        if ((Parsed.HasEffectiveToken(TEXT("LOD1")) || Parsed.HasEffectiveToken(TEXT("LOD2"))
            || Parsed.HasEffectiveToken(TEXT("LOD3")))
            && PreviewPrimaryBases.Contains(FName(*Parsed.BaseName.TrimStartAndEnd())))
        {
            continue;
        }
        FTransform Transform = Node.LocalTransform;
        int32 Parent = Node.ParentIndex, Depth = 0;
        while (const auto* P = Nodes.Find(Parent))
        {
            if (++Depth > 256) break;
            Transform = Transform * (*P)->LocalTransform;
            Parent = (*P)->ParentIndex;
        }
        if (!Parsed.HasEffectiveToken(FName(TEXT("INST"))) && !Parsed.BaseName.IsEmpty())
        {
            NodeWorldTransforms.FindOrAdd(Parsed.BaseName) = Transform;
        }

        int32 SkinArrIdx = INDEX_NONE;
        const FGWorldBakedSkin* BakedSkinPtr = nullptr;
        if (bCaptureSkinning && Node.SkinIndex >= 0)
        {
            if (const int32* FoundIdx = SkinIdToArrayIndex.Find(Node.SkinIndex))
            {
                SkinArrIdx = *FoundIdx;
                Skins[SkinArrIdx].NodeWorldTransform = Transform;
                BakedSkinPtr = BakedSkinsByIndex.FindRef(Node.SkinIndex);
            }
        }

        const FGWorldBakedMesh* Mesh = MeshesByIndex.FindRef(Node.MeshIndex);
        if (!Mesh) continue;
        for (const auto& Primitive : Mesh->Primitives)
        {
            for (const FGWorldBakedMorphTarget& MT : Primitive.MorphTargets)
            {
                if (!MT.Name.IsEmpty() && !MorphTargetNameToIndex.Contains(MT.Name))
                {
                    const int32 MorphIdx = MorphTargetNames.Num();
                    MorphTargetNames.Add(MT.Name);
                    MorphTargetNameToIndex.Add(MT.Name, MorphIdx);
                    MorphTargetWeightArray.Add(0.f);
                }
            }
            for (const auto& Point : Primitive.Positions)
            {
                const FVector WorldPoint = Transform.TransformPosition(FVector(Point));
                if (!WorldPoint.ContainsNaN()) Bounds += WorldPoint;
            }
            const bool bHasSkinWeights = (SkinArrIdx != INDEX_NONE)
                && !Primitive.Joints.IsEmpty() && !Primitive.Weights.IsEmpty()
                && Primitive.Joints[0].Num() == Primitive.Positions.Num()
                && Primitive.Weights[0].Num() == Primitive.Positions.Num();

            auto ResolveJointToBone = [&](const uint16 JointIdx) -> int32
            {
                if (SkinArrIdx == INDEX_NONE) return INDEX_NONE;
                const FPreviewSkin& SkinRef = Skins[SkinArrIdx];
                if (const FName* BoneName = Primitive.BoneMap.Find(static_cast<int32>(JointIdx)))
                {
                    if (const int32* BIdx = SkinRef.BoneNameToIndex.Find(*BoneName)) return *BIdx;
                }
                if (BakedSkinPtr)
                {
                    if (const FName* BoneName = BakedSkinPtr->JointBoneMap.Find(static_cast<int32>(JointIdx)))
                    {
                        if (const int32* BIdx = SkinRef.BoneNameToIndex.Find(*BoneName)) return *BIdx;
                    }
                }
                return SkinRef.Bones.IsValidIndex(static_cast<int32>(JointIdx)) ? static_cast<int32>(JointIdx) : INDEX_NONE;
            };

            const int32 Count = Primitive.Indices.Num();
            const bool bPrimHasMorphs = !Primitive.MorphTargets.IsEmpty();
            const int32 PrimTriBudget = bPrimHasMorphs ? 700 : 500;
            const int32 TotalEdgeCap = bPrimHasMorphs ? 7200 : 5400;
            const int32 PrimEdgeStart = Edges.Num();
            const int32 SourceTriCount = Count / 3;

            struct FPreviewSourceTri
            {
                FVector LocalPts[3];
                int32 RepVerts[3];
            };
            TArray<FPreviewSourceTri> PreviewTris;

            if (SourceTriCount <= PrimTriBudget)
            {
                PreviewTris.Reserve(SourceTriCount);
                for (int32 I = 0; I + 2 < Count; I += 3)
                {
                    const int32 A = Primitive.Indices[I], B = Primitive.Indices[I + 1], C = Primitive.Indices[I + 2];
                    if (!Primitive.Positions.IsValidIndex(A) || !Primitive.Positions.IsValidIndex(B) || !Primitive.Positions.IsValidIndex(C)) continue;
                    FPreviewSourceTri& OutTri = PreviewTris.AddDefaulted_GetRef();
                    OutTri.LocalPts[0] = FVector(Primitive.Positions[A]);
                    OutTri.LocalPts[1] = FVector(Primitive.Positions[B]);
                    OutTri.LocalPts[2] = FVector(Primitive.Positions[C]);
                    OutTri.RepVerts[0] = A;
                    OutTri.RepVerts[1] = B;
                    OutTri.RepVerts[2] = C;
                }
            }
            else
            {
                // Spatial vertex-clustering decimation bridges gaps across dropped triangles so high-poly
                // previews stay watertight and interpolated instead of showing sparse disconnected faces.
                FBox LocalBounds(ForceInit);
                for (const FVector3f& Pos : Primitive.Positions)
                {
                    if (!Pos.ContainsNaN()) LocalBounds += FVector(Pos);
                }
                const FVector BoxMin = LocalBounds.IsValid ? LocalBounds.Min : FVector::ZeroVector;
                const FVector BoxSize = LocalBounds.IsValid
                    ? FVector(FMath::Max(1e-3, LocalBounds.Max.X - LocalBounds.Min.X),
                              FMath::Max(1e-3, LocalBounds.Max.Y - LocalBounds.Min.Y),
                              FMath::Max(1e-3, LocalBounds.Max.Z - LocalBounds.Min.Z))
                    : FVector::OneVector;

                struct FClusterCell
                {
                    FVector PosSum = FVector::ZeroVector;
                    int32 Count = 0;
                    int32 RepVertex = INDEX_NONE;
                };

                auto BuildClusteredTris = [&](const int32 GridRes, TArray<FPreviewSourceTri>& OutTris)
                {
                    OutTris.Reset();
                    const double GridScale = static_cast<double>(GridRes);
                    TMap<uint64, int32> CellKeyToCluster;
                    TArray<FClusterCell> Clusters;
                    TArray<int32> VertToCluster;
                    VertToCluster.Init(INDEX_NONE, Primitive.Positions.Num());

                    for (int32 VIdx = 0; VIdx < Primitive.Positions.Num(); ++VIdx)
                    {
                        const FVector3f& RawPos = Primitive.Positions[VIdx];
                        if (RawPos.ContainsNaN()) continue;
                        const FVector PLocal(RawPos);
                        const int32 GX = FMath::Clamp(FMath::FloorToInt((PLocal.X - BoxMin.X) / BoxSize.X * GridScale), 0, GridRes - 1);
                        const int32 GY = FMath::Clamp(FMath::FloorToInt((PLocal.Y - BoxMin.Y) / BoxSize.Y * GridScale), 0, GridRes - 1);
                        const int32 GZ = FMath::Clamp(FMath::FloorToInt((PLocal.Z - BoxMin.Z) / BoxSize.Z * GridScale), 0, GridRes - 1);
                        const uint64 CellKey = (static_cast<uint64>(GX) << 40) | (static_cast<uint64>(GY) << 20) | static_cast<uint64>(GZ);
                        int32* Found = CellKeyToCluster.Find(CellKey);
                        int32 ClusterIdx = INDEX_NONE;
                        if (Found)
                        {
                            ClusterIdx = *Found;
                        }
                        else
                        {
                            ClusterIdx = Clusters.Num();
                            Clusters.AddDefaulted();
                            CellKeyToCluster.Add(CellKey, ClusterIdx);
                        }
                        FClusterCell& Cell = Clusters[ClusterIdx];
                        Cell.PosSum += PLocal;
                        ++Cell.Count;
                        if (Cell.RepVertex == INDEX_NONE) Cell.RepVertex = VIdx;
                        VertToCluster[VIdx] = ClusterIdx;
                    }

                    TArray<FVector> ClusterPos;
                    ClusterPos.SetNumUninitialized(Clusters.Num());
                    for (int32 CIdx = 0; CIdx < Clusters.Num(); ++CIdx)
                    {
                        ClusterPos[CIdx] = Clusters[CIdx].PosSum / static_cast<double>(FMath::Max(1, Clusters[CIdx].Count));
                    }

                    TSet<uint64> SeenTriKeys;
                    SeenTriKeys.Reserve(FMath::Min(SourceTriCount, PrimTriBudget * 2));
                    for (int32 I = 0; I + 2 < Count; I += 3)
                    {
                        const int32 A = Primitive.Indices[I], B = Primitive.Indices[I + 1], C = Primitive.Indices[I + 2];
                        if (!VertToCluster.IsValidIndex(A) || !VertToCluster.IsValidIndex(B) || !VertToCluster.IsValidIndex(C)) continue;
                        const int32 CA = VertToCluster[A], CB = VertToCluster[B], CC = VertToCluster[C];
                        if (CA == INDEX_NONE || CB == INDEX_NONE || CC == INDEX_NONE || CA == CB || CB == CC || CA == CC) continue;
                        int32 S0 = CA, S1 = CB, S2 = CC;
                        if (S0 > S1) Swap(S0, S1);
                        if (S1 > S2) Swap(S1, S2);
                        if (S0 > S1) Swap(S0, S1);
                        const uint64 TriKey = (static_cast<uint64>(S0 & 0x1FFFFF) << 42)
                            | (static_cast<uint64>(S1 & 0x1FFFFF) << 21)
                            | static_cast<uint64>(S2 & 0x1FFFFF);
                        bool bAlreadySeen = false;
                        SeenTriKeys.Add(TriKey, &bAlreadySeen);
                        if (bAlreadySeen) continue;

                        FPreviewSourceTri& OutTri = OutTris.AddDefaulted_GetRef();
                        OutTri.LocalPts[0] = ClusterPos[CA];
                        OutTri.LocalPts[1] = ClusterPos[CB];
                        OutTri.LocalPts[2] = ClusterPos[CC];
                        OutTri.RepVerts[0] = Clusters[CA].RepVertex;
                        OutTri.RepVerts[1] = Clusters[CB].RepVertex;
                        OutTri.RepVerts[2] = Clusters[CC].RepVertex;
                    }
                };

                int32 GridRes = FMath::Clamp(FMath::RoundToInt(FMath::Sqrt(static_cast<float>(PrimTriBudget) * 0.65f)), 8, 48);
                BuildClusteredTris(GridRes, PreviewTris);
                if (PreviewTris.Num() > PrimTriBudget && GridRes > 8)
                {
                    const float Ratio = FMath::Sqrt(static_cast<float>(PrimTriBudget) / static_cast<float>(PreviewTris.Num()));
                    GridRes = FMath::Clamp(FMath::FloorToInt(static_cast<float>(GridRes) * Ratio), 6, GridRes - 1);
                    BuildClusteredTris(GridRes, PreviewTris);
                }
                if (PreviewTris.Num() > PrimTriBudget)
                {
                    PreviewTris.Sort([](const FPreviewSourceTri& L, const FPreviewSourceTri& R)
                    {
                        const double AreaL = FVector::CrossProduct(L.LocalPts[1] - L.LocalPts[0], L.LocalPts[2] - L.LocalPts[0]).SizeSquared();
                        const double AreaR = FVector::CrossProduct(R.LocalPts[1] - R.LocalPts[0], R.LocalPts[2] - R.LocalPts[0]).SizeSquared();
                        return AreaL > AreaR;
                    });
                    PreviewTris.SetNum(PrimTriBudget);
                }
            }

            const int32 PrimEdgeBudget = PrimTriBudget * 3;
            for (const FPreviewSourceTri& SrcTri : PreviewTris)
            {
                if ((Edges.Num() - PrimEdgeStart) > (PrimEdgeBudget - 3) || Edges.Num() > (TotalEdgeCap - 3)) break;
                const FVector LocalPts[3] = { SrcTri.LocalPts[0], SrcTri.LocalPts[1], SrcTri.LocalPts[2] };
                const FVector P[3] = {
                    Transform.TransformPosition(LocalPts[0]),
                    Transform.TransformPosition(LocalPts[1]),
                    Transform.TransformPosition(LocalPts[2])
                };
                if (P[0].ContainsNaN() || P[1].ContainsNaN() || P[2].ContainsNaN()) continue;

                const int32 EdgeStart = Edges.Num();
                Edges.Emplace(P[0], P[1]);
                Edges.Emplace(P[1], P[2]);
                Edges.Emplace(P[2], P[0]);

                const int32 VertIndices[3] = { SrcTri.RepVerts[0], SrcTri.RepVerts[1], SrcTri.RepVerts[2] };
                TArray<FPreviewMorphDelta> VertMorphDeltas[3];
                bool bTriHasMorph = false;
                if (!Primitive.MorphTargets.IsEmpty())
                {
                    for (const FGWorldBakedMorphTarget& MT : Primitive.MorphTargets)
                    {
                        if (MT.Name.IsEmpty() || MT.Positions.IsEmpty()) continue;
                        int32 MorphIdx = INDEX_NONE;
                        if (const int32* Existing = MorphTargetNameToIndex.Find(MT.Name))
                        {
                            MorphIdx = *Existing;
                        }
                        else
                        {
                            MorphIdx = MorphTargetNames.Num();
                            MorphTargetNames.Add(MT.Name);
                            MorphTargetNameToIndex.Add(MT.Name, MorphIdx);
                            MorphTargetWeightArray.Add(0.f);
                        }
                        for (int32 V = 0; V < 3; ++V)
                        {
                            const int32 VI = VertIndices[V];
                            if (MT.Positions.IsValidIndex(VI))
                            {
                                const FVector3f& D = MT.Positions[VI];
                                if (D.SizeSquared() > 1e-8f && !D.ContainsNaN())
                                {
                                    VertMorphDeltas[V].Add({ MorphIdx, D });
                                    bTriHasMorph = true;
                                }
                            }
                        }
                    }
                }

                if (bHasSkinWeights)
                {
                    FPreviewSkinnedTriangle& Tri = SkinnedTriangles.AddDefaulted_GetRef();
                    Tri.SkinArrayIndex = SkinArrIdx;
                    Tri.EdgeStartIndex = EdgeStart;
                    for (int32 V = 0; V < 3; ++V)
                    {
                        const int32 VI = VertIndices[V];
                        Tri.Verts[V].BindPos = LocalPts[V];
                        const FGWorldBakedJoint4& J = Primitive.Joints[0][VI];
                        const FVector4f& W = Primitive.Weights[0][VI];
                        Tri.Verts[V].BoneIdx[0] = ResolveJointToBone(J.X);
                        Tri.Verts[V].BoneIdx[1] = ResolveJointToBone(J.Y);
                        Tri.Verts[V].BoneIdx[2] = ResolveJointToBone(J.Z);
                        Tri.Verts[V].BoneIdx[3] = ResolveJointToBone(J.W);
                        Tri.Verts[V].Weight[0] = W.X;
                        Tri.Verts[V].Weight[1] = W.Y;
                        Tri.Verts[V].Weight[2] = W.Z;
                        Tri.Verts[V].Weight[3] = W.W;
                        if (bTriHasMorph)
                        {
                            Tri.Verts[V].MorphDeltas = MoveTemp(VertMorphDeltas[V]);
                        }
                    }
                }
                else if (bTriHasMorph)
                {
                    FPreviewMorphTriangle& MTri = MorphTriangles.AddDefaulted_GetRef();
                    MTri.EdgeStartIndex = EdgeStart;
                    MTri.NodeWorldTransform = Transform;
                    for (int32 V = 0; V < 3; ++V)
                    {
                        MTri.BasePos[V] = LocalPts[V];
                        MTri.Deltas[V] = MoveTemp(VertMorphDeltas[V]);
                    }
                }
            }
        }
    }
    bHasModel = Bounds.IsValid && Edges.Num() >= 3;
    ModelCenter = Bounds.IsValid ? Bounds.GetCenter() : FVector::ZeroVector;
    ModelRadius = Bounds.IsValid ? FMath::Max(1.f, static_cast<float>(Bounds.GetExtent().Size())) : 1.f;
    Zoom = 1.f;
    PanOffset = FVector::ZeroVector;
    UpdateEffectiveBounds();

    // Auto-play the first captured animation when present.
    if (!Animations.IsEmpty())
    {
        ActiveAnimationIndex = 0;
        AnimationTime = 0.f;
        bAnimationPlaying = true;
        EvaluateAnimationPose();
        EnsureAnimationTimer();
    }

    Invalidate(EInvalidateWidgetReason::Paint);
}

void SV3DModelPreview::AddBoxLines(const FVector& LocalCenter, const FVector& HalfExtents, const FTransform& Xform,
    const FLinearColor& Color, float Thickness, FBox& OutBounds)
{
    const FVector E(FMath::Abs(HalfExtents.X), FMath::Abs(HalfExtents.Y), FMath::Abs(HalfExtents.Z));
    const FVector Corners[8] = {
        Xform.TransformPosition(LocalCenter + FVector(-E.X, -E.Y, -E.Z)),
        Xform.TransformPosition(LocalCenter + FVector( E.X, -E.Y, -E.Z)),
        Xform.TransformPosition(LocalCenter + FVector( E.X,  E.Y, -E.Z)),
        Xform.TransformPosition(LocalCenter + FVector(-E.X,  E.Y, -E.Z)),
        Xform.TransformPosition(LocalCenter + FVector(-E.X, -E.Y,  E.Z)),
        Xform.TransformPosition(LocalCenter + FVector( E.X, -E.Y,  E.Z)),
        Xform.TransformPosition(LocalCenter + FVector( E.X,  E.Y,  E.Z)),
        Xform.TransformPosition(LocalCenter + FVector(-E.X,  E.Y,  E.Z))
    };
    for (int32 I = 0; I < 8; ++I) if (!Corners[I].ContainsNaN()) OutBounds += Corners[I];
    static constexpr int32 EdgeIdx[12][2] = {
        {0,1},{1,2},{2,3},{3,0}, {4,5},{5,6},{6,7},{7,4}, {0,4},{1,5},{2,6},{3,7}
    };
    for (int32 I = 0; I < 12; ++I)
    {
        OverlayLines.Add({Corners[EdgeIdx[I][0]], Corners[EdgeIdx[I][1]], Color, Thickness});
    }
}

void SV3DModelPreview::AddSphereLines(const FVector& LocalCenter, float SphereRadius, const FTransform& Xform,
    const FLinearColor& Color, float Thickness, FBox& OutBounds, int32 Segments)
{
    const float R = FMath::Max(0.5f, SphereRadius);
    const int32 Segs = FMath::Clamp(Segments, 8, 32);
    for (int32 Plane = 0; Plane < 3; ++Plane)
    {
        for (int32 I = 0; I < Segs; ++I)
        {
            const float A0 = (2.f * PI * I) / Segs;
            const float A1 = (2.f * PI * (I + 1)) / Segs;
            FVector L0, L1;
            if (Plane == 0) { L0 = FVector(FMath::Cos(A0) * R, FMath::Sin(A0) * R, 0.f); L1 = FVector(FMath::Cos(A1) * R, FMath::Sin(A1) * R, 0.f); }
            else if (Plane == 1) { L0 = FVector(FMath::Cos(A0) * R, 0.f, FMath::Sin(A0) * R); L1 = FVector(FMath::Cos(A1) * R, 0.f, FMath::Sin(A1) * R); }
            else { L0 = FVector(0.f, FMath::Cos(A0) * R, FMath::Sin(A0) * R); L1 = FVector(0.f, FMath::Cos(A1) * R, FMath::Sin(A1) * R); }
            const FVector W0 = Xform.TransformPosition(LocalCenter + L0);
            const FVector W1 = Xform.TransformPosition(LocalCenter + L1);
            if (!W0.ContainsNaN() && !W1.ContainsNaN())
            {
                OutBounds += W0; OutBounds += W1;
                OverlayLines.Add({W0, W1, Color, Thickness});
            }
        }
    }
}

void SV3DModelPreview::AddCapsuleLines(const FVector& LocalCenter, float CapsuleRadius, float HalfHeight, const FTransform& Xform,
    const FLinearColor& Color, float Thickness, FBox& OutBounds)
{
    const float R = FMath::Max(0.5f, CapsuleRadius);
    const float CylinderHalfH = FMath::Max(0.f, HalfHeight - R);
    constexpr int32 Segs = 16;
    for (int32 EndSign : {-1, 1})
    {
        const float Z = EndSign * CylinderHalfH;
        for (int32 I = 0; I < Segs; ++I)
        {
            const float A0 = (2.f * PI * I) / Segs;
            const float A1 = (2.f * PI * (I + 1)) / Segs;
            const FVector W0 = Xform.TransformPosition(LocalCenter + FVector(FMath::Cos(A0) * R, FMath::Sin(A0) * R, Z));
            const FVector W1 = Xform.TransformPosition(LocalCenter + FVector(FMath::Cos(A1) * R, FMath::Sin(A1) * R, Z));
            OutBounds += W0; OutBounds += W1;
            OverlayLines.Add({W0, W1, Color, Thickness});
        }
        // Top / bottom hemisphere arcs in XZ and YZ
        for (int32 I = 0; I < 8; ++I)
        {
            const float T0 = (PI * I) / 8.f;
            const float T1 = (PI * (I + 1)) / 8.f;
            const float Sign = static_cast<float>(EndSign);
            const FVector X0 = Xform.TransformPosition(LocalCenter + FVector(FMath::Cos(T0) * R, 0.f, Z + Sign * FMath::Sin(T0) * R));
            const FVector X1 = Xform.TransformPosition(LocalCenter + FVector(FMath::Cos(T1) * R, 0.f, Z + Sign * FMath::Sin(T1) * R));
            const FVector Y0 = Xform.TransformPosition(LocalCenter + FVector(0.f, FMath::Cos(T0) * R, Z + Sign * FMath::Sin(T0) * R));
            const FVector Y1 = Xform.TransformPosition(LocalCenter + FVector(0.f, FMath::Cos(T1) * R, Z + Sign * FMath::Sin(T1) * R));
            OutBounds += X0; OutBounds += X1; OutBounds += Y0; OutBounds += Y1;
            OverlayLines.Add({X0, X1, Color, Thickness});
            OverlayLines.Add({Y0, Y1, Color, Thickness});
        }
    }
    const FVector Ribs[4] = { FVector(R, 0, 0), FVector(-R, 0, 0), FVector(0, R, 0), FVector(0, -R, 0) };
    for (int32 I = 0; I < 4; ++I)
    {
        const FVector Top = Xform.TransformPosition(LocalCenter + Ribs[I] + FVector(0, 0, CylinderHalfH));
        const FVector Bot = Xform.TransformPosition(LocalCenter + Ribs[I] - FVector(0, 0, CylinderHalfH));
        OverlayLines.Add({Bot, Top, Color, Thickness});
    }
}

void SV3DModelPreview::AddAxisGizmo(const FTransform& Xform, float AxisLength, const FLinearColor& HighlightColor, FBox& OutBounds)
{
    const FVector Origin = Xform.GetLocation();
    const FVector XEnd = Origin + Xform.GetUnitAxis(EAxis::X) * AxisLength;
    const FVector YEnd = Origin + Xform.GetUnitAxis(EAxis::Y) * AxisLength;
    const FVector ZEnd = Origin + Xform.GetUnitAxis(EAxis::Z) * AxisLength;
    OutBounds += Origin; OutBounds += XEnd; OutBounds += YEnd; OutBounds += ZEnd;
    OverlayLines.Add({Origin, XEnd, FLinearColor(1.f, 0.3f, 0.3f, 1.f), 2.f});
    OverlayLines.Add({Origin, YEnd, FLinearColor(0.3f, 0.95f, 0.4f, 1.f), 2.f});
    OverlayLines.Add({Origin, ZEnd, FLinearColor(0.35f, 0.65f, 1.f, 1.f), 2.f});
    AddCrossMarker(Origin, AxisLength * 0.25f, HighlightColor, OutBounds);
}

void SV3DModelPreview::AddCrossMarker(const FVector& Pos, float Size, const FLinearColor& Color, FBox& OutBounds)
{
    const float S = FMath::Max(1.f, Size);
    OutBounds += Pos + FVector(S); OutBounds += Pos - FVector(S);
    OverlayLines.Add({Pos - FVector(S, 0, 0), Pos + FVector(S, 0, 0), Color, 2.f});
    OverlayLines.Add({Pos - FVector(0, S, 0), Pos + FVector(0, S, 0), Color, 2.f});
    OverlayLines.Add({Pos - FVector(0, 0, S), Pos + FVector(0, 0, S), Color, 2.f});
}

void SV3DModelPreview::SetOverlaysFromJson(const TSharedPtr<FJsonObject>& Json)
{
    OverlayLines.Reset();
    OverlayLabels.Reset();
    FBox Bounds(ForceInit);

    if (!Json.IsValid())
    {
        ClearOverlays();
        return;
    }

    const float GizmoScale = bHasModel ? FMath::Clamp(ModelRadius * 0.16f, 8.f, 80.f) : 20.f;
    const bool bSingleNodeMode = !FocusedNodeName.IsEmpty();

    // 1. Dynamic Transform (Position / Rotation / Scale) — full model mode only
    const TSharedPtr<FJsonObject>* TransformObj = nullptr;
    if (!bSingleNodeMode && Json->TryGetObjectField(TEXT("Transform"), TransformObj) && TransformObj && TransformObj->IsValid())
    {
        const FTransform DynXform = ReadJsonTransform(*TransformObj);
        const FLinearColor TransformColor(0.35f, 0.80f, 1.0f, 0.9f);
        AddAxisGizmo(DynXform, GizmoScale * 1.25f, TransformColor, Bounds);
        const FVector ScaleVec = DynXform.GetScale3D();
        if (!ScaleVec.Equals(FVector::OneVector, 0.01) || !DynXform.GetLocation().IsNearlyZero(0.1))
        {
            const FVector PreviewHalf = FVector(50.f) * ScaleVec;
            AddBoxLines(FVector::ZeroVector, PreviewHalf, FTransform(DynXform.GetRotation(), DynXform.GetLocation(), FVector::OneVector),
                FLinearColor(0.35f, 0.80f, 1.0f, 0.45f), 1.f, Bounds);
        }
        OverlayLabels.Add({DynXform.GetLocation(), FString::Printf(TEXT("Transform (%.0f,%.0f,%.0f) S:%.2f"),
            DynXform.GetLocation().X, DynXform.GetLocation().Y, DynXform.GetLocation().Z, ScaleVec.X), TransformColor});
    }

    // 2. MeshData -> Per-Node Colliders & Lights
    const TSharedPtr<FJsonObject>* MeshDataObj = nullptr;
    if (Json->TryGetObjectField(TEXT("MeshData"), MeshDataObj) && MeshDataObj && MeshDataObj->IsValid())
    {
        const FLinearColor ColliderColor(0.20f, 0.95f, 0.55f, 0.95f);
        const FLinearColor LightCoreColor(1.0f, 0.90f, 0.25f, 1.0f);
        const FLinearColor LightAttenColor(1.0f, 0.72f, 0.15f, 0.40f);

        for (const auto& Pair : (*MeshDataObj)->Values)
        {
            if (!Pair.Value.IsValid() || Pair.Value->Type != EJson::Object) continue;
            const TSharedPtr<FJsonObject> NodeObj = Pair.Value->AsObject();
            if (!NodeObj.IsValid()) continue;

            const FString NodeKey(Pair.Key);
            if (bSingleNodeMode && !NodeKey.Equals(FocusedNodeName, ESearchCase::IgnoreCase))
            {
                continue;
            }
            const FTransform* FoundNodeXform = NodeWorldTransforms.Find(NodeKey);
            const FTransform NodeXform = FoundNodeXform ? *FoundNodeXform : FTransform::Identity;

            // Colliders
            const TArray<TSharedPtr<FJsonValue>>* CollidersArr = nullptr;
            if (NodeObj->TryGetArrayField(TEXT("Colliders"), CollidersArr) && CollidersArr)
            {
                for (int32 Idx = 0; Idx < CollidersArr->Num(); ++Idx)
                {
                    const auto& Val = (*CollidersArr)[Idx];
                    if (!Val.IsValid() || Val->Type != EJson::Object) continue;
                    FModelCollider Shape;
                    if (!Shape.Deserialization(Val->AsObject()) || Shape.Collider == EColliderType::None
                        || Shape.Center.ContainsNaN() || Shape.Size.ContainsNaN()) continue;
                    const double RadiusCm = FMath::Max(1.0, Shape.Size.X);
                    switch (Shape.Collider)
                    {
                    case EColliderType::Sphere:
                        AddSphereLines(Shape.Center, RadiusCm, NodeXform, ColliderColor, 1.8f, Bounds);
                        break;
                    case EColliderType::Capsule:
                        AddCapsuleLines(Shape.Center, RadiusCm, FMath::Max(RadiusCm, Shape.Size.Z),
                            NodeXform, ColliderColor, 1.8f, Bounds);
                        break;
                    case EColliderType::Box:
                        AddBoxLines(Shape.Center, Shape.Size.ComponentMax(FVector(1.0)),
                            NodeXform, ColliderColor, 1.8f, Bounds);
                        break;
                    default:
                        continue;
                    }
                    const FVector WorldLabelPos = NodeXform.TransformPosition(Shape.Center);
                    const FString ColType = StaticEnum<EColliderType>()->GetNameStringByValue(static_cast<int64>(Shape.Collider));
                    OverlayLabels.Add({WorldLabelPos, FString::Printf(TEXT("Col[%d] %s (%s)"), Idx, *ColType, *NodeKey), ColliderColor});
                }
            }

            // Lights
            const TArray<TSharedPtr<FJsonValue>>* LightsArr = nullptr;
            if (NodeObj->TryGetArrayField(TEXT("Lights"), LightsArr) && LightsArr)
            {
                for (int32 Idx = 0; Idx < LightsArr->Num(); ++Idx)
                {
                    const auto& Val = (*LightsArr)[Idx];
                    if (!Val.IsValid() || Val->Type != EJson::Object) continue;
                    const TSharedPtr<FJsonObject> LightObj = Val->AsObject();

                    FString LightType = TEXT("Point");
                    LightObj->TryGetStringField(TEXT("Type"), LightType);
                    const FVector LightLoc = ReadJsonVec(LightObj, TEXT(""), 0.0);
                    const FRotator LightRot(
                        ReadJsonNum(LightObj, TEXT("Pitch"), 0.0),
                        ReadJsonNum(LightObj, TEXT("Yaw"), 0.0),
                        ReadJsonNum(LightObj, TEXT("Roll"), 0.0));
                    const float Intensity = static_cast<float>(ReadJsonNum(LightObj, TEXT("Intensity"), 10.0));
                    const float SourceRadius = static_cast<float>(ReadJsonNum(LightObj, TEXT("SourceRadius"), 10.0));
                    const float AttenRadius = static_cast<float>(ReadJsonNum(LightObj, TEXT("AttenuationRadius"), 1000.0));
                    const float Length = static_cast<float>(ReadJsonNum(LightObj, TEXT("Length"), 0.0));
                    FString Unit = TEXT("Lumens");
                    LightObj->TryGetStringField(TEXT("Unit"), Unit);

                    const FVector WorldLightLoc = NodeXform.TransformPosition(LightLoc);
                    const FQuat LightQuat = NodeXform.GetRotation() * LightRot.Quaternion();
                    AddCrossMarker(WorldLightLoc, FMath::Max(6.f, GizmoScale * 0.45f), LightCoreColor, Bounds);
                    if (LightType.Equals(TEXT("Spot"), ESearchCase::IgnoreCase))
                    {
                        const float OuterDeg = FMath::Clamp(static_cast<float>(ReadJsonNum(LightObj, TEXT("OuterConeAngle"), 44.0)), 1.0f, 80.0f);
                        const float ConeLen = FMath::Clamp(AttenRadius, 40.0f, 600.0f);
                        const float ConeRad = ConeLen * FMath::Tan(FMath::DegreesToRadians(OuterDeg));
                        const FVector Fwd = LightQuat.GetAxisX();
                        const FVector Right = LightQuat.GetAxisY();
                        const FVector Up = LightQuat.GetAxisZ();
                        const FVector BaseCenter = WorldLightLoc + Fwd * ConeLen;
                        constexpr int32 Segs = 16;
                        FVector PrevPt = BaseCenter + Right * ConeRad;
                        for (int32 s = 1; s <= Segs; ++s)
                        {
                            const float Ang = (2.0f * PI * s) / Segs;
                            const FVector Pt = BaseCenter + (Right * FMath::Cos(Ang) + Up * FMath::Sin(Ang)) * ConeRad;
                            OverlayLines.Add({PrevPt, Pt, LightAttenColor, 1.3f});
                            if (s % 4 == 0) OverlayLines.Add({WorldLightLoc, Pt, LightCoreColor, 1.5f});
                            PrevPt = Pt;
                        }
                    }
                    else if (LightType.Equals(TEXT("Rect"), ESearchCase::IgnoreCase))
                    {
                        const float HalfW = FMath::Max(1.0f, static_cast<float>(ReadJsonNum(LightObj, TEXT("SourceWidth"), 64.0)) * 0.5f);
                        const float HalfH = FMath::Max(1.0f, static_cast<float>(ReadJsonNum(LightObj, TEXT("SourceHeight"), 64.0)) * 0.5f);
                        const FVector Fwd = LightQuat.GetAxisX();
                        const FVector Right = LightQuat.GetAxisY();
                        const FVector Up = LightQuat.GetAxisZ();
                        const FVector C0 = WorldLightLoc - Right * HalfW - Up * HalfH;
                        const FVector C1 = WorldLightLoc + Right * HalfW - Up * HalfH;
                        const FVector C2 = WorldLightLoc + Right * HalfW + Up * HalfH;
                        const FVector C3 = WorldLightLoc - Right * HalfW + Up * HalfH;
                        OverlayLines.Add({C0, C1, LightCoreColor, 2.0f});
                        OverlayLines.Add({C1, C2, LightCoreColor, 2.0f});
                        OverlayLines.Add({C2, C3, LightCoreColor, 2.0f});
                        OverlayLines.Add({C3, C0, LightCoreColor, 2.0f});
                        OverlayLines.Add({WorldLightLoc, WorldLightLoc + Fwd * FMath::Max(40.0f, FMath::Min(AttenRadius * 0.25f, 200.0f)), LightAttenColor, 1.8f});
                    }
                    else
                    {
                        if (SourceRadius > 0.5f)
                            AddSphereLines(LightLoc, SourceRadius, NodeXform, LightCoreColor, 1.6f, Bounds, 14);
                        if (AttenRadius > 1.f)
                            AddSphereLines(LightLoc, AttenRadius, NodeXform, LightAttenColor, 1.0f, Bounds, 20);
                        if (Length > 0.5f)
                        {
                            const FVector L0 = NodeXform.TransformPosition(LightLoc - FVector(Length * 0.5f, 0, 0));
                            const FVector L1 = NodeXform.TransformPosition(LightLoc + FVector(Length * 0.5f, 0, 0));
                            OverlayLines.Add({L0, L1, LightCoreColor, 2.5f});
                        }
                    }
                    OverlayLabels.Add({WorldLightLoc, FString::Printf(TEXT("Light[%d] %s %.0f %s (%s)"), Idx, *LightType, Intensity, *Unit, *NodeKey), LightCoreColor});
                }
            }
        }
    }

    // 2b-6. Whole-actor overlays (skip in single-node local preview mode)
    if (!bSingleNodeMode)
    {
    // 2b. Vehicle / Train WheelMeshNames visualization (bogie axle chord + wheel markers)
    {
        const TSharedPtr<FJsonObject>* TuningObj = nullptr;
        const bool bHasTune = (Json->TryGetObjectField(TEXT("TrainTuning"), TuningObj) && TuningObj && TuningObj->IsValid())
            || (Json->TryGetObjectField(TEXT("VehicleTuning"), TuningObj) && TuningObj && TuningObj->IsValid());
        if (bHasTune)
        {
            const TArray<TSharedPtr<FJsonValue>>* WheelArr = nullptr;
            if ((*TuningObj)->TryGetArrayField(TEXT("WheelMeshNames"), WheelArr) && WheelArr)
            {
                const FLinearColor WheelColor(0.15f, 0.88f, 1.0f, 0.95f);
                const FLinearColor AxleColor(1.0f, 0.78f, 0.15f, 0.90f);
                TArray<FVector> WheelPositions;
                for (const TSharedPtr<FJsonValue>& WVal : *WheelArr)
                {
                    if (!WVal.IsValid() || WVal->Type != EJson::String) continue;
                    const FString WName = WVal->AsString().TrimStartAndEnd();
                    if (const FTransform* WXform = NodeWorldTransforms.Find(WName))
                    {
                        const FVector WPos = WXform->GetLocation();
                        WheelPositions.Add(WPos);
                        AddSphereLines(FVector::ZeroVector, FMath::Max(12.f, GizmoScale * 0.6f), *WXform, WheelColor, 2.0f, Bounds, 14);
                        AddCrossMarker(WPos, FMath::Max(6.f, GizmoScale * 0.4f), AxleColor, Bounds);
                        OverlayLabels.Add({WPos, TEXT("Wheel: ") + WName, WheelColor});
                    }
                }
                if (WheelPositions.Num() >= 2)
                {
                    double MinX = DBL_MAX, MaxX = -DBL_MAX;
                    for (const FVector& P : WheelPositions) { MinX = FMath::Min(MinX, P.X); MaxX = FMath::Max(MaxX, P.X); }
                    const double MidX = 0.5 * (MinX + MaxX);
                    FVector FrontSum = FVector::ZeroVector, RearSum = FVector::ZeroVector;
                    int32 FC = 0, RC = 0;
                    for (const FVector& P : WheelPositions)
                    {
                        if (P.X >= MidX) { FrontSum += P; ++FC; }
                        else { RearSum += P; ++RC; }
                    }
                    if (FC > 0 && RC > 0)
                    {
                        const FVector FrontPivot = FrontSum / static_cast<double>(FC);
                        const FVector RearPivot = RearSum / static_cast<double>(RC);
                        OverlayLines.Add({RearPivot, FrontPivot, AxleColor, 2.4f});
                        OverlayLabels.Add({FrontPivot, TEXT("Front Bogie"), AxleColor});
                        OverlayLabels.Add({RearPivot, TEXT("Rear Bogie"), AxleColor});
                    }
                }
            }
        }
    }

    FString PreviewModelType, PreviewDynamicType, PreviewItemType;
    Json->TryGetStringField(TEXT("ModelType"), PreviewModelType);
    Json->TryGetStringField(TEXT("DynamicType"), PreviewDynamicType);
    Json->TryGetStringField(TEXT("ItemType"), PreviewItemType);
    const bool bPreviewIsDynamic = PreviewModelType.Equals(TEXT("Dynamic"), ESearchCase::IgnoreCase);
    const bool bPreviewIsItem = bPreviewIsDynamic && PreviewDynamicType.Equals(TEXT("Item"), ESearchCase::IgnoreCase);
    const bool bPreviewIsWeapon = bPreviewIsItem && PreviewItemType.Equals(TEXT("Weapon"), ESearchCase::IgnoreCase);
    const bool bPreviewIsHumanoid = bPreviewIsDynamic && PreviewDynamicType.Equals(TEXT("Humanoid"), ESearchCase::IgnoreCase);

    // 3. Item HoldTransform, RightHandIK, LeftHandIK (Item models only)
    const TSharedPtr<FJsonObject>* HoldObj = nullptr;
    if (bPreviewIsItem && Json->TryGetObjectField(TEXT("HoldTransform"), HoldObj) && HoldObj && HoldObj->IsValid())
    {
        const FTransform HoldXform = ReadJsonTransform(*HoldObj);
        const FLinearColor HoldColor(1.0f, 0.58f, 0.18f, 1.0f);
        AddAxisGizmo(HoldXform, GizmoScale, HoldColor, Bounds);
        OverlayLabels.Add({HoldXform.GetLocation(), TEXT("HoldTransform"), HoldColor});
    }

    const TSharedPtr<FJsonObject>* RightIKObj = nullptr;
    if (bPreviewIsItem && Json->TryGetObjectField(TEXT("RightHandIK"), RightIKObj) && RightIKObj && RightIKObj->IsValid())
    {
        const FVector Pos = ReadJsonVec(*RightIKObj, TEXT(""), 0.0);
        const FLinearColor Color(0.98f, 0.35f, 0.85f, 1.0f);
        AddSphereLines(Pos, FMath::Max(3.f, GizmoScale * 0.28f), FTransform::Identity, Color, 1.8f, Bounds, 12);
        AddCrossMarker(Pos, FMath::Max(4.f, GizmoScale * 0.4f), Color, Bounds);
        OverlayLabels.Add({Pos, TEXT("RightHandIK"), Color});
    }

    const TSharedPtr<FJsonObject>* LeftIKObj = nullptr;
    if (bPreviewIsItem && Json->TryGetObjectField(TEXT("LeftHandIK"), LeftIKObj) && LeftIKObj && LeftIKObj->IsValid())
    {
        const FVector Pos = ReadJsonVec(*LeftIKObj, TEXT(""), 0.0);
        const FLinearColor Color(0.68f, 0.45f, 1.0f, 1.0f);
        AddSphereLines(Pos, FMath::Max(3.f, GizmoScale * 0.28f), FTransform::Identity, Color, 1.8f, Bounds, 12);
        AddCrossMarker(Pos, FMath::Max(4.f, GizmoScale * 0.4f), Color, Bounds);
        OverlayLabels.Add({Pos, TEXT("LeftHandIK"), Color});
    }

    // 4. EquipmentInteraction RightGrip / LeftGrip AttachmentOffset
    const TSharedPtr<FJsonObject>* EquipObj = nullptr;
    if (bPreviewIsItem && Json->TryGetObjectField(TEXT("EquipmentInteraction"), EquipObj) && EquipObj && EquipObj->IsValid())
    {
        auto DrawGrip = [&](const TCHAR* GripKey, const TCHAR* Label, const FLinearColor& Color)
        {
            const TSharedPtr<FJsonObject>* GripObj = nullptr;
            if (!(*EquipObj)->TryGetObjectField(GripKey, GripObj) || !GripObj || !GripObj->IsValid()) return;
            bool bGripEnabled = false;
            if (!(*GripObj)->TryGetBoolField(TEXT("bEnabled"), bGripEnabled) || !bGripEnabled) return;
            const TSharedPtr<FJsonObject>* OffsetObj = nullptr;
            if (!(*GripObj)->TryGetObjectField(TEXT("AttachmentOffset"), OffsetObj) || !OffsetObj || !OffsetObj->IsValid()) return;
            const FTransform GripXform = ReadJsonTransform(*OffsetObj);
            AddAxisGizmo(GripXform, GizmoScale * 0.9f, Color, Bounds);
            OverlayLabels.Add({GripXform.GetLocation(), Label, Color});
        };
        DrawGrip(TEXT("RightGrip"), TEXT("R-Grip"), FLinearColor(1.0f, 0.42f, 0.72f, 1.0f));
        DrawGrip(TEXT("LeftGrip"), TEXT("L-Grip"), FLinearColor(0.45f, 0.85f, 1.0f, 1.0f));
    }

    // 5. Weapon MuzzleOffset
    const TSharedPtr<FJsonObject>* MuzzleObj = nullptr;
    if (bPreviewIsWeapon && Json->TryGetObjectField(TEXT("MuzzleOffset"), MuzzleObj) && MuzzleObj && MuzzleObj->IsValid())
    {
        const FVector MuzzlePos = ReadJsonVec(*MuzzleObj, TEXT(""), 0.0);
        const FLinearColor MuzzleColor(1.0f, 0.25f, 0.25f, 1.0f);
        AddCrossMarker(MuzzlePos, FMath::Max(4.f, GizmoScale * 0.4f), MuzzleColor, Bounds);
        const FVector AimTip = MuzzlePos + FVector(GizmoScale * 1.6f, 0.f, 0.f);
        Bounds += AimTip;
        OverlayLines.Add({MuzzlePos, AimTip, MuzzleColor, 2.2f});
        OverlayLabels.Add({MuzzlePos, TEXT("Muzzle"), MuzzleColor});
    }

    // 6. GravityField
    const TSharedPtr<FJsonObject>* GravityObj = nullptr;
    if (!bPreviewIsHumanoid && Json->TryGetObjectField(TEXT("GravityField"), GravityObj) && GravityObj && GravityObj->IsValid())
    {
        bool bGravEnabled = false;
        if ((*GravityObj)->TryGetBoolField(TEXT("Enabled"), bGravEnabled) && bGravEnabled)
        {
            const TSharedPtr<FJsonObject>* CenterObj = nullptr;
            const FVector LocalCenter = ((*GravityObj)->TryGetObjectField(TEXT("LocalCenter"), CenterObj) && CenterObj && CenterObj->IsValid())
                ? ReadJsonVec(*CenterObj, TEXT(""), 0.0)
                : FVector::ZeroVector;
            const float GravR = static_cast<float>(ReadJsonNum(*GravityObj, TEXT("RadiusCm"), 1000.0));
            const FLinearColor GravColor(0.30f, 0.65f, 1.0f, 0.65f);
            AddSphereLines(LocalCenter, GravR, FTransform::Identity, GravColor, 1.2f, Bounds, 20);
            OverlayLabels.Add({LocalCenter, FString::Printf(TEXT("Gravity R=%.0fcm"), GravR), GravColor});
        }
    }
    }

    bHasOverlays = Bounds.IsValid && !OverlayLines.IsEmpty();
    OverlayCenter = Bounds.IsValid ? Bounds.GetCenter() : FVector::ZeroVector;
    OverlayRadius = Bounds.IsValid ? FMath::Max(10.f, static_cast<float>(Bounds.GetExtent().Size())) : 1.f;
    UpdateEffectiveBounds();
    Invalidate(EInvalidateWidgetReason::Paint);
}

int32 SV3DModelPreview::OnPaint(const FPaintArgs& Args, const FGeometry& Geometry, const FSlateRect& Clip,
    FSlateWindowElementList& Out, int32 Layer, const FWidgetStyle& Style, bool bEnabled) const
{
    const FVector2D Size(Geometry.GetLocalSize());
    if (Size.X <= 1.0 || Size.Y <= 1.0)
    {
        return Layer;
    }

    if (bShowingMaterialPreview && MaterialSphereTexture.IsValid())
    {
        const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush("WhiteBrush");
        const FLinearColor Tint = Style.GetColorAndOpacityTint();
        const FSlateFontInfo TitleFont = FCoreStyle::GetDefaultFontStyle("Bold", 10);
        const FSlateFontInfo InfoFont = FCoreStyle::GetDefaultFontStyle("Regular", 9);

        // Studio backdrop
        FSlateDrawElement::MakeBox(
            Out, Layer, Geometry.ToPaintGeometry(),
            WhiteBrush, ESlateDrawEffect::None,
            FLinearColor(0.08f, 0.09f, 0.11f, 1.0f) * Tint);

        const float HeaderHeight = 52.f;
        const float FooterHeight = 22.f;
        const float AvailH = FMath::Max(64.f, static_cast<float>(Size.Y) - HeaderHeight - FooterHeight);
        const bool bHasAlbedo = MaterialAlbedoTexture.IsValid();
        const float Gap = 16.f;
        const float SphereSide = bHasAlbedo
            ? FMath::Clamp(FMath::Min(AvailH, (static_cast<float>(Size.X) - Gap * 3.f) * 0.54f), 96.f, 240.f)
            : FMath::Clamp(FMath::Min(AvailH, static_cast<float>(Size.X) - 24.f), 96.f, 240.f);
        const float AlbedoSide = bHasAlbedo
            ? FMath::Clamp(FMath::Min(SphereSide * 0.78f, static_cast<float>(Size.X) - SphereSide - Gap * 3.f), 64.f, 180.f)
            : 0.f;
        const float TotalW = bHasAlbedo ? (SphereSide + Gap + AlbedoSide) : SphereSide;
        const float StartX = FMath::Max(8.f, (static_cast<float>(Size.X) - TotalW) * 0.5f);
        const float SphereY = HeaderHeight + FMath::Max(0.f, (AvailH - SphereSide) * 0.5f);

        // 1. Shaded PBR Material Sphere
        const FPaintGeometry SphereBorderGeom = Geometry.ToPaintGeometry(
            FVector2f(SphereSide + 2.f, SphereSide + 2.f),
            FSlateLayoutTransform(FVector2f(StartX - 1.f, SphereY - 1.f)));
        FSlateDrawElement::MakeBox(
            Out, Layer + 1, SphereBorderGeom, WhiteBrush, ESlateDrawEffect::None,
            FLinearColor(0.26f, 0.30f, 0.36f, 0.9f) * Tint);

        const FPaintGeometry SphereGeom = Geometry.ToPaintGeometry(
            FVector2f(SphereSide, SphereSide),
            FSlateLayoutTransform(FVector2f(StartX, SphereY)));
        FSlateDrawElement::MakeBox(
            Out, Layer + 2, SphereGeom, &MaterialSphereBrush, ESlateDrawEffect::None, Tint);

        // 2. BaseColor Texture Swatch (if material uses an image texture)
        if (bHasAlbedo)
        {
            const float AlbedoX = StartX + SphereSide + Gap;
            const float AlbedoY = HeaderHeight + FMath::Max(0.f, (AvailH - AlbedoSide) * 0.5f);
            const FPaintGeometry AlbedoBorderGeom = Geometry.ToPaintGeometry(
                FVector2f(AlbedoSide + 2.f, AlbedoSide + 2.f),
                FSlateLayoutTransform(FVector2f(AlbedoX - 1.f, AlbedoY - 1.f)));
            FSlateDrawElement::MakeBox(
                Out, Layer + 1, AlbedoBorderGeom, WhiteBrush, ESlateDrawEffect::None,
                FLinearColor(0.26f, 0.30f, 0.36f, 0.9f) * Tint);

            const FPaintGeometry AlbedoGeom = Geometry.ToPaintGeometry(
                FVector2f(AlbedoSide, AlbedoSide),
                FSlateLayoutTransform(FVector2f(AlbedoX, AlbedoY)));
            FSlateDrawElement::MakeBox(
                Out, Layer + 2, AlbedoGeom, &MaterialAlbedoBrush, ESlateDrawEffect::None, Tint);

            const FPaintGeometry AlbedoCapGeom = Geometry.ToPaintGeometry(
                FVector2f(AlbedoSide, 16.f),
                FSlateLayoutTransform(FVector2f(AlbedoX, AlbedoY + AlbedoSide + 4.f)));
            FSlateDrawElement::MakeText(
                Out, Layer + 3, AlbedoCapGeom, TEXT("BaseColor Texture"), InfoFont,
                ESlateDrawEffect::None, FLinearColor(0.68f, 0.73f, 0.80f, 0.9f) * Tint);
        }

        // 3. Header metadata: Material name, PBR factors, active maps
        const FPaintGeometry TitleGeom = Geometry.ToPaintGeometry(
            FVector2f(static_cast<float>(Size.X) - 16.f, 18.f),
            FSlateLayoutTransform(FVector2f(10.f, 6.f)));
        FSlateDrawElement::MakeText(
            Out, Layer + 3, TitleGeom,
            FString::Printf(TEXT("Material Preview: %s"), *MaterialPreviewInfo.MaterialName),
            TitleFont, ESlateDrawEffect::None, FLinearColor(0.75f, 0.92f, 1.0f, 0.98f) * Tint);

        const FString SummaryLine = FString::Printf(
            TEXT("Mode: %s  |  Two-Sided: %s  |  Metallic: %.2f  |  Roughness: %.2f%s"),
            *MaterialPreviewInfo.AlphaMode,
            MaterialPreviewInfo.bDoubleSided ? TEXT("On") : TEXT("Off"),
            MaterialPreviewInfo.MetallicFactor,
            MaterialPreviewInfo.RoughnessFactor,
            MaterialPreviewInfo.PhysicalMaterial.IsEmpty() ? TEXT("") : *FString::Printf(TEXT("  |  Surface: %s"), *MaterialPreviewInfo.PhysicalMaterial));
        const FPaintGeometry SubGeom = Geometry.ToPaintGeometry(
            FVector2f(static_cast<float>(Size.X) - 16.f, 16.f),
            FSlateLayoutTransform(FVector2f(10.f, 24.f)));
        FSlateDrawElement::MakeText(
            Out, Layer + 3, SubGeom, SummaryLine, InfoFont,
            ESlateDrawEffect::None, FLinearColor(0.78f, 0.82f, 0.88f, 0.92f) * Tint);

        TArray<FString> MapTags;
        if (MaterialPreviewInfo.bHasBaseColorTexture) MapTags.Add(TEXT("BaseColor"));
        if (MaterialPreviewInfo.bHasNormalTexture) MapTags.Add(TEXT("Normal"));
        if (MaterialPreviewInfo.bHasMetallicRoughnessTexture) MapTags.Add(TEXT("ORM"));
        if (MaterialPreviewInfo.bHasEmissiveTexture) MapTags.Add(TEXT("Emissive"));
        const FString MapsLine = MapTags.IsEmpty()
            ? TEXT("Maps: Procedural (Factor only)")
            : (TEXT("Maps: ") + FString::Join(MapTags, TEXT(", ")));
        const FPaintGeometry FooterGeom = Geometry.ToPaintGeometry(
            FVector2f(static_cast<float>(Size.X) - 64.f, 16.f),
            FSlateLayoutTransform(FVector2f(10.f, static_cast<float>(Size.Y) - 18.f)));
        FSlateDrawElement::MakeText(
            Out, Layer + 3, FooterGeom, MapsLine, InfoFont,
            ESlateDrawEffect::None, FLinearColor(0.62f, 0.68f, 0.76f, 0.90f) * Tint);

        // BaseColor & Emissive factor swatches at bottom-right
        const float SwatchY = static_cast<float>(Size.Y) - 18.f;
        const FPaintGeometry BaseSwatchGeom = Geometry.ToPaintGeometry(
            FVector2f(14.f, 12.f),
            FSlateLayoutTransform(FVector2f(static_cast<float>(Size.X) - 42.f, SwatchY)));
        FSlateDrawElement::MakeBox(
            Out, Layer + 3, BaseSwatchGeom, WhiteBrush, ESlateDrawEffect::None,
            FLinearColor(MaterialPreviewInfo.BaseColorFactor.R, MaterialPreviewInfo.BaseColorFactor.G, MaterialPreviewInfo.BaseColorFactor.B, 1.0f) * Tint);

        const FPaintGeometry EmisSwatchGeom = Geometry.ToPaintGeometry(
            FVector2f(14.f, 12.f),
            FSlateLayoutTransform(FVector2f(static_cast<float>(Size.X) - 24.f, SwatchY)));
        FSlateDrawElement::MakeBox(
            Out, Layer + 3, EmisSwatchGeom, WhiteBrush, ESlateDrawEffect::None,
            FLinearColor(MaterialPreviewInfo.EmissiveFactor.R, MaterialPreviewInfo.EmissiveFactor.G, MaterialPreviewInfo.EmissiveFactor.B, 1.0f) * Tint);

        return Layer + 3;
    }

    if ((!bHasModel && !bHasOverlays) || !FMath::IsFinite(Radius) || Radius <= KINDA_SMALL_NUMBER)
    {
        return Layer;
    }

    const FQuat Rotation = FRotator(Pitch, Yaw, 0).Quaternion();
    const float Scale = static_cast<float>(FMath::Min(Size.X, Size.Y)) * .43f * Zoom / Radius;
    const FLinearColor LineColor = FLinearColor(.75f, .86f, 1.f, .65f) * Style.GetColorAndOpacityTint();
    const FPaintGeometry PaintGeometry = Geometry.ToPaintGeometry();
    const FVector ViewTarget = Center + PanOffset;

    auto Project = [&](const FVector& Point) -> FVector2f
    {
        const FVector P = Rotation.UnrotateVector(Point - ViewTarget);
        return FVector2f(static_cast<float>(Size.X * .5 + P.Y * Scale), static_cast<float>(Size.Y * .5 - P.Z * Scale));
    };

    // World origin reference axes (X=Red, Y=Green, Z=Blue)
    const float AxisLen = FMath::Max(10.f, Radius * 0.25f);
    const FVector2f Origin2D = Project(FVector::ZeroVector);
    {
        TArray<FVector2f> AxisPts;
        AxisPts.SetNumUninitialized(2);
        AxisPts[0] = Origin2D;
        AxisPts[1] = Project(FVector(AxisLen, 0, 0));
        FSlateDrawElement::MakeLines(Out, Layer, PaintGeometry, AxisPts, ESlateDrawEffect::None, FLinearColor(0.95f, 0.25f, 0.25f, 0.55f), true, 1.2f);
        AxisPts[1] = Project(FVector(0, AxisLen, 0));
        FSlateDrawElement::MakeLines(Out, Layer, PaintGeometry, AxisPts, ESlateDrawEffect::None, FLinearColor(0.25f, 0.90f, 0.35f, 0.55f), true, 1.2f);
        AxisPts[1] = Project(FVector(0, 0, AxisLen));
        FSlateDrawElement::MakeLines(Out, Layer, PaintGeometry, AxisPts, ESlateDrawEffect::None, FLinearColor(0.30f, 0.60f, 1.0f, 0.55f), true, 1.2f);
    }

    // Interpolated solid-shaded mesh rendering with vertex-normal smoothing, painter's depth sort,
    // and subtle wireframe overlay so sampled/clustered meshes render smoothly without hollow gaps.
    if (Edges.Num() >= 3)
    {
        const int32 TriCount = Edges.Num() / 3;
        struct FShadedTri
        {
            FVector2f ScreenPos[3];
            FVector ViewPos[3];
            FVector FaceNormal;
            uint64 VertHash[3];
            float DepthX = 0.f;
        };

        const double InvWeldCell = 1.0 / FMath::Max(1e-3, static_cast<double>(Radius) * 0.015);
        auto HashPos = [InvWeldCell](const FVector& Pos) -> uint64
        {
            const int64 QX = FMath::RoundToInt64(Pos.X * InvWeldCell);
            const int64 QY = FMath::RoundToInt64(Pos.Y * InvWeldCell);
            const int64 QZ = FMath::RoundToInt64(Pos.Z * InvWeldCell);
            return (static_cast<uint64>(QX & 0x1FFFFF) << 42)
                | (static_cast<uint64>(QY & 0x1FFFFF) << 21)
                | static_cast<uint64>(QZ & 0x1FFFFF);
        };

        TArray<FShadedTri> ShadedTris;
        ShadedTris.Reserve(TriCount);
        TMap<uint64, FVector> SmoothNormals;
        SmoothNormals.Reserve(TriCount * 2);

        for (int32 Index = 0; Index + 2 < Edges.Num(); Index += 3)
        {
            const FVector W0 = Edges[Index].Key;
            const FVector W1 = Edges[Index].Value;
            const FVector W2 = Edges[Index + 1].Value;
            const FVector V0 = Rotation.UnrotateVector(W0 - ViewTarget);
            const FVector V1 = Rotation.UnrotateVector(W1 - ViewTarget);
            const FVector V2 = Rotation.UnrotateVector(W2 - ViewTarget);

            FVector N = FVector::CrossProduct(V1 - V0, V2 - V0);
            const double NLenSq = N.SizeSquared();
            if (NLenSq <= 1e-8) continue;
            N /= FMath::Sqrt(NLenSq);
            if (N.X > 0.0) N = -N; // Two-sided shading toward camera (-X in view space)

            FShadedTri& Tri = ShadedTris.AddDefaulted_GetRef();
            Tri.ViewPos[0] = V0;
            Tri.ViewPos[1] = V1;
            Tri.ViewPos[2] = V2;
            Tri.ScreenPos[0] = FVector2f(static_cast<float>(Size.X * 0.5 + V0.Y * Scale), static_cast<float>(Size.Y * 0.5 - V0.Z * Scale));
            Tri.ScreenPos[1] = FVector2f(static_cast<float>(Size.X * 0.5 + V1.Y * Scale), static_cast<float>(Size.Y * 0.5 - V1.Z * Scale));
            Tri.ScreenPos[2] = FVector2f(static_cast<float>(Size.X * 0.5 + V2.Y * Scale), static_cast<float>(Size.Y * 0.5 - V2.Z * Scale));
            Tri.FaceNormal = N;
            Tri.DepthX = static_cast<float>((V0.X + V1.X + V2.X) * (1.0 / 3.0));
            Tri.VertHash[0] = HashPos(V0);
            Tri.VertHash[1] = HashPos(V1);
            Tri.VertHash[2] = HashPos(V2);

            SmoothNormals.FindOrAdd(Tri.VertHash[0], FVector::ZeroVector) += N;
            SmoothNormals.FindOrAdd(Tri.VertHash[1], FVector::ZeroVector) += N;
            SmoothNormals.FindOrAdd(Tri.VertHash[2], FVector::ZeroVector) += N;
        }

        // Painter's algorithm: draw farthest (+X) triangles first, closest (-X) last.
        ShadedTris.Sort([](const FShadedTri& A, const FShadedTri& B) { return A.DepthX > B.DepthX; });

        const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"));
        if (WhiteBrush && FSlateApplication::IsInitialized() && FSlateApplication::Get().GetRenderer())
        {
            const FSlateResourceHandle ResourceHandle = FSlateApplication::Get().GetRenderer()->GetResourceHandle(*WhiteBrush);
            if (ResourceHandle.IsValid() && !ShadedTris.IsEmpty())
            {
                const FSlateRenderTransform RenderTransform = Geometry.GetAccumulatedRenderTransform();
                const FLinearColor Tint = Style.GetColorAndOpacityTint();
                const FVector KeyLightDir = FVector(-0.62, 0.45, 0.64).GetSafeNormal();
                const FVector FillLightDir = FVector(-0.45, -0.72, -0.25).GetSafeNormal();
                const FVector ViewDir(-1.0, 0.0, 0.0);

                TArray<FSlateVertex> CustomVerts;
                TArray<SlateIndex> CustomIndices;
                CustomVerts.Reserve(ShadedTris.Num() * 3);
                CustomIndices.Reserve(ShadedTris.Num() * 3);

                for (const FShadedTri& Tri : ShadedTris)
                {
                    const SlateIndex BaseIdx = static_cast<SlateIndex>(CustomVerts.Num());
                    for (int32 V = 0; V < 3; ++V)
                    {
                        const FVector* AccumN = SmoothNormals.Find(Tri.VertHash[V]);
                        FVector N = (AccumN && AccumN->SizeSquared() > 1e-6) ? AccumN->GetSafeNormal() : Tri.FaceNormal;
                        if (N.X > 0.0) N = -N;
                        const float KeyDot = static_cast<float>(FMath::Max(0.0, FVector::DotProduct(N, KeyLightDir)));
                        const float FillDot = static_cast<float>(FMath::Max(0.0, FVector::DotProduct(N, FillLightDir)));
                        const float Rim = FMath::Pow(1.0f - static_cast<float>(FMath::Clamp(FVector::DotProduct(N, ViewDir), 0.0, 1.0)), 2.5f);
                        const float Shade = FMath::Clamp(0.24f + KeyDot * 0.56f + FillDot * 0.16f + Rim * 0.14f, 0.18f, 0.96f);
                        const FLinearColor VertColor = FLinearColor(
                            Shade * 0.72f + Rim * 0.06f,
                            Shade * 0.80f + Rim * 0.08f,
                            Shade * 0.92f + Rim * 0.10f,
                            0.94f) * Tint;
                        CustomVerts.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(
                            RenderTransform, Tri.ScreenPos[V], FVector2f::ZeroVector, VertColor.ToFColor(true)));
                    }
                    CustomIndices.Add(BaseIdx);
                    CustomIndices.Add(BaseIdx + 1);
                    CustomIndices.Add(BaseIdx + 2);
                }

                FSlateDrawElement::MakeCustomVerts(
                    Out, Layer, ResourceHandle, CustomVerts, CustomIndices, nullptr, 0, 0, ESlateDrawEffect::None);
            }
        }

        // Subtle translucent wireframe accent over the interpolated surface.
        const FLinearColor WireAccentColor = FLinearColor(LineColor.R, LineColor.G, LineColor.B, LineColor.A * 0.35f);
        TArray<FVector2f> Points;
        Points.SetNumUninitialized(4);
        for (const FShadedTri& Tri : ShadedTris)
        {
            Points[0] = Tri.ScreenPos[0];
            Points[1] = Tri.ScreenPos[1];
            Points[2] = Tri.ScreenPos[2];
            Points[3] = Points[0];
            FSlateDrawElement::MakeLines(Out, Layer, PaintGeometry, Points,
                ESlateDrawEffect::None, WireAccentColor, true, 0.75f);
        }
    }

    // Animated skeleton bones overlay
    if (bShowSkeleton && !SkeletonBoneLines.IsEmpty())
    {
        const int32 BoneLayer = Layer + 1;
        const FLinearColor BoneColor = FLinearColor(0.18f, 0.95f, 0.90f, 0.90f) * Style.GetColorAndOpacityTint();
        TArray<FVector2f> Seg;
        Seg.SetNumUninitialized(2);
        for (const TPair<FVector, FVector>& BoneLine : SkeletonBoneLines)
        {
            Seg[0] = Project(BoneLine.Key);
            Seg[1] = Project(BoneLine.Value);
            FSlateDrawElement::MakeLines(Out, BoneLayer, PaintGeometry, Seg,
                ESlateDrawEffect::None, BoneColor, true, 1.8f);
        }
    }

    // Live JSON overlay lines (Colliders, Lights, Transform, Hand IK, Grips, Muzzle, Gravity)
    if (!OverlayLines.IsEmpty())
    {
        const int32 OverlayLayer = Layer + 1;
        TArray<FVector2f> Seg;
        Seg.SetNumUninitialized(2);
        for (const FOverlayLine& Line : OverlayLines)
        {
            Seg[0] = Project(Line.A);
            Seg[1] = Project(Line.B);
            FSlateDrawElement::MakeLines(Out, OverlayLayer, PaintGeometry, Seg,
                ESlateDrawEffect::None, Line.Color * Style.GetColorAndOpacityTint(), true, Line.Thickness);
        }
    }

    int32 TopLayer = Layer + 1;
    const FSlateFontInfo LabelFont = FCoreStyle::GetDefaultFontStyle("Regular", 9);

    // Overlay labels
    if (!OverlayLabels.IsEmpty())
    {
        TopLayer = Layer + 2;
        for (const FOverlayLabel& Lbl : OverlayLabels)
        {
            const FVector2f ScreenPos = Project(Lbl.Position);
            if (ScreenPos.X < -40.f || ScreenPos.X > Size.X + 40.f || ScreenPos.Y < -20.f || ScreenPos.Y > Size.Y + 20.f)
            {
                continue;
            }
            const FPaintGeometry TextGeom = Geometry.ToPaintGeometry(
                FVector2f(220.f, 18.f),
                FSlateLayoutTransform(FVector2f(ScreenPos.X + 5.f, ScreenPos.Y - 8.f)));
            FSlateDrawElement::MakeText(Out, TopLayer, TextGeom, Lbl.Text, LabelFont,
                ESlateDrawEffect::None, Lbl.Color * Style.GetColorAndOpacityTint());
        }
    }

    // Top-left status badges (Node focus or Active Animation)
    float BadgeY = 6.f;
    if (!FocusedNodeName.IsEmpty())
    {
        TopLayer = Layer + 2;
        const FPaintGeometry BadgeGeom = Geometry.ToPaintGeometry(
            FVector2f(static_cast<float>(Size.X) - 16.f, 18.f),
            FSlateLayoutTransform(FVector2f(8.f, BadgeY)));
        FSlateDrawElement::MakeText(Out, TopLayer, BadgeGeom,
            FString::Printf(TEXT("Node: %s (Local Space)"), *FocusedNodeName),
            LabelFont, ESlateDrawEffect::None,
            FLinearColor(0.65f, 0.90f, 1.f, 0.95f) * Style.GetColorAndOpacityTint());
        BadgeY += 16.f;
    }

    if (Animations.IsValidIndex(ActiveAnimationIndex))
    {
        TopLayer = Layer + 2;
        const FPaintGeometry AnimBadgeGeom = Geometry.ToPaintGeometry(
            FVector2f(static_cast<float>(Size.X) - 16.f, 18.f),
            FSlateLayoutTransform(FVector2f(8.f, BadgeY)));
        const FString AnimText = FString::Printf(
            TEXT("Anim [%d/%d]: %s (%.2fs / %.2fs) %.1fx %s"),
            ActiveAnimationIndex + 1, Animations.Num(), *GetActiveAnimationName(),
            AnimationTime, GetAnimationDuration(), AnimationPlayRate,
            bAnimationPlaying ? TEXT("[Playing]") : TEXT("[Paused]"));
        FSlateDrawElement::MakeText(Out, TopLayer, AnimBadgeGeom, AnimText, LabelFont,
            ESlateDrawEffect::None, FLinearColor(0.32f, 0.98f, 0.84f, 0.98f) * Style.GetColorAndOpacityTint());
    }

    return TopLayer;
}

FReply SV3DModelPreview::OnMouseButtonDown(const FGeometry&, const FPointerEvent& E)
{
    if (E.GetEffectingButton() == EKeys::LeftMouseButton)
    {
        bOrbiting = true;
        bPanning = false;
        return FReply::Handled().CaptureMouse(SharedThis(this));
    }
    if (E.GetEffectingButton() == EKeys::RightMouseButton)
    {
        bPanning = true;
        bOrbiting = false;
        return FReply::Handled().CaptureMouse(SharedThis(this));
    }
    return FReply::Unhandled();
}

FReply SV3DModelPreview::OnMouseButtonUp(const FGeometry&, const FPointerEvent&)
{
    bOrbiting = false;
    bPanning = false;
    return FReply::Handled().ReleaseMouseCapture();
}

FReply SV3DModelPreview::OnMouseButtonDoubleClick(const FGeometry&, const FPointerEvent& E)
{
    if (E.GetEffectingButton() == EKeys::LeftMouseButton)
    {
        ResetCamera();
        return FReply::Handled();
    }
    return FReply::Unhandled();
}

FReply SV3DModelPreview::OnMouseMove(const FGeometry& Geometry, const FPointerEvent& E)
{
    if (!HasMouseCapture()) return FReply::Unhandled();
    const FVector2D Delta(E.GetCursorDelta());
    if (bOrbiting)
    {
        Yaw += static_cast<float>(Delta.X) * .4f;
        Pitch = FMath::Clamp(Pitch + static_cast<float>(Delta.Y) * .4f, -89.f, 89.f);
        Invalidate(EInvalidateWidgetReason::Paint);
        return FReply::Handled();
    }
    if (bPanning)
    {
        const FVector2D Size(Geometry.GetLocalSize());
        const float Scale = FMath::Max(0.0001f, static_cast<float>(FMath::Min(Size.X, Size.Y)) * .43f * Zoom / FMath::Max(1.f, Radius));
        const FQuat Rotation = FRotator(Pitch, Yaw, 0).Quaternion();
        const FVector RightDir = Rotation.RotateVector(FVector::RightVector);
        const FVector UpDir = Rotation.RotateVector(FVector::UpVector);
        PanOffset += (-RightDir * (Delta.X / Scale)) + (UpDir * (Delta.Y / Scale));
        Invalidate(EInvalidateWidgetReason::Paint);
        return FReply::Handled();
    }
    return FReply::Unhandled();
}

FReply SV3DModelPreview::OnMouseWheel(const FGeometry&, const FPointerEvent& E)
{
    Zoom = FMath::Clamp(Zoom * FMath::Pow(1.15f, E.GetWheelDelta()), .15f, 10.f);
    Invalidate(EInvalidateWidgetReason::Paint);
    return FReply::Handled();
}
