// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#pragma once

#include "CoreMinimal.h"
#include "UI/ResponsiveHUDWidget.h"
#include "DebugHUDWidget.generated.h"

class UBorder;
class UTextBlock;

/** Low-frequency hardware, pawn motion and active-camera diagnostics; designer preview is world-free. */
UCLASS(Blueprintable, BlueprintType)
class V3DSIMULATOR_API UDebugHUDWidget : public UResponsiveHUDWidget
{
    GENERATED_BODY()

public:
    UDebugHUDWidget(const FObjectInitializer& ObjectInitializer);
    virtual void NativeConstruct() override;
    virtual void NativeDestruct() override;

protected:
    virtual void BuildNativeLayout() override;
    virtual void ApplyNativeStyle() override;

    UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category="Debug HUD", meta=(ClampMin="0.1", ClampMax="2.0"))
    float RefreshIntervalSeconds = 0.25f;

    UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category="Debug HUD")
    FLinearColor DiagnosticsBoxColor = FLinearColor(0.03f, 0.04f, 0.06f, 0.72f);

    UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category="Debug HUD")
    FLinearColor DiagnosticsTextColor = FLinearColor(0.96f, 0.98f, 1.0f, 1.0f);

private:
    UPROPERTY(Transient)
    TObjectPtr<UBorder> NativeDiagnosticsBox;

    UPROPERTY(Transient)
    TObjectPtr<UTextBlock> NativeDiagnostics;

    void UpdateDiagnostics(float DeltaSeconds);
    int32 UpdateHandle = INDEX_NONE;
    int32 SampleFrames = 0;
    float SampleSeconds = 0.0f;
    double VisibleSeconds = 0.0;
    uint64 VisibleFrames = 0;
    void RefreshSceneGeometryStats(UWorld* World);
    FString HardwareDescription;
    int32 TotalMemoryMB = 0;
    float SceneStatsAccumulator = 1.0f;
    int32 CachedActorCount = 0;
    int32 CachedVisibleMeshComponents = 0;
    int32 CachedMeshInstances = 0;
    int64 CachedSceneVertices = 0;
    int64 CachedSceneTriangles = 0;
};
