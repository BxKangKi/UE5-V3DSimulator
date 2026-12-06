// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "UI/DebugHUDWidget.h"
#include "Character/CharacterController.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformTime.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "RHI.h"
#include "RenderCore.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "StaticMeshResources.h"
#include "System/GameManagerSubSystem.h"
#include "System/GameUpdateSubSystem.h"
#include "System/SystemInfoFunctionLibrary.h"
#include "UObject/UObjectArray.h"
#include "UnrealClient.h"
#include "World/WorldData.h"

namespace DebugHUDWidgetPrivate
{
    FString FormatVector(const TCHAR* Label, const FVector& Value, const TCHAR* Units)
    {
        if (!FMath::IsFinite(Value.X) || !FMath::IsFinite(Value.Y) || !FMath::IsFinite(Value.Z))
            return FString::Printf(TEXT("%s: N/A"), Label);
        return FString::Printf(TEXT("%s: X %.1f  Y %.1f  Z %.1f %s"),
            Label, Value.X, Value.Y, Value.Z, Units);
    }

    FString FormatRotation(const TCHAR* Label, const FRotator& Value)
    {
        if (!FMath::IsFinite(Value.Pitch) || !FMath::IsFinite(Value.Yaw) || !FMath::IsFinite(Value.Roll))
            return FString::Printf(TEXT("%s: N/A"), Label);
        const FRotator Rotation = Value.GetNormalized();
        return FString::Printf(TEXT("%s: Pitch %.1f  Yaw %.1f  Roll %.1f deg"),
            Label, Rotation.Pitch, Rotation.Yaw, Rotation.Roll);
    }

    FString FormatCount(const int64 Value)
    {
        if (Value >= 1000000)
        {
            return FString::Printf(TEXT("%.2fM"), static_cast<double>(Value) / 1000000.0);
        }
        if (Value >= 1000)
        {
            return FString::Printf(TEXT("%.1fK"), static_cast<double>(Value) / 1000.0);
        }
        return FString::Printf(TEXT("%lld"), Value);
    }
}

UDebugHUDWidget::UDebugHUDWidget(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    PanelSize = FVector2D(1920.f, 1080.f);
    BodyFontSize = 14;
    FontOutlineSize = 0;
    BackgroundColor = FLinearColor::Transparent;
    SetVisibility(ESlateVisibility::HitTestInvisible);
}

void UDebugHUDWidget::BuildNativeLayout()
{
    UBorder* Panel = AddPanel(PanelSize, FVector2D::ZeroVector);
    UOverlay* Body = WidgetTree->ConstructWidget<UOverlay>();
    Panel->SetContent(Body);

    NativeDiagnosticsBox = WidgetTree->ConstructWidget<UBorder>();
    NativeDiagnosticsBox->SetVisibility(ESlateVisibility::HitTestInvisible);
    NativeDiagnosticsBox->SetPadding(FMargin(16.f, 12.f));
    NativeDiagnosticsBox->SetBrushColor(DiagnosticsBoxColor);
    if (UOverlaySlot* BoxSlot = Body->AddChildToOverlay(NativeDiagnosticsBox))
    {
        BoxSlot->SetHorizontalAlignment(HAlign_Right);
        BoxSlot->SetVerticalAlignment(VAlign_Center);
        BoxSlot->SetPadding(FMargin(20.f));
    }

    NativeDiagnostics = AddText(NativeDiagnosticsBox, FText::GetEmpty());
    NativeDiagnostics->SetAutoWrapText(false);
    NativeDiagnostics->SetJustification(ETextJustify::Right);
}

void UDebugHUDWidget::ApplyNativeStyle()
{
    Super::ApplyNativeStyle();
    if (IsValid(NativeDiagnosticsBox))
    {
        NativeDiagnosticsBox->SetBrushColor(DiagnosticsBoxColor);
    }
    if (IsValid(NativeDiagnostics))
    {
        NativeDiagnostics->SetColorAndOpacity(FSlateColor(DiagnosticsTextColor));
    }
#if WITH_EDITOR
    if (IsDesignTime() && IsValid(NativeDiagnostics))
        NativeDiagnostics->SetText(NSLOCTEXT("V3DHUD", "DebugPreview", "CPU: Example CPU (10 cores)\nGPU: Example GPU [Metal]\nDisplay: 1920x1080 (100%  VSync On)\nMemory: 2048 / 32768 MB (Peak 2400 MB  Avail 12000 MB)\nFPS: 60.0 (16.7 ms)  Avg: 60.0\nThreads: GT 6.2 ms  RT 4.8 ms  GPU 9.1 ms  RHI 1.2 ms\nRHI: DrawCalls 420  Primitives 185.0K\nScene: Verts 410.0K  Tris 210.0K  Meshes 95 (Inst 1.2K)\nWorld: Actors 180  UObjects 42.1K  Physics: Async 60Hz\nCharacter: X 0.0  Y 0.0  Z 90.0 cm\nCharacter rotation: Pitch 0.0  Yaw 45.0  Roll 0.0 deg\nCamera: X 0.0  Y 0.0  Z 180.0 cm\nCamera rotation: Pitch -10.0  Yaw 45.0  Roll 0.0 deg\nVelocity: X 3.0  Y 4.0  Z 0.0 m/s\nSpeed: 5.0 m/s\nNetwork: Standalone  State: Ready"));
#endif
}

void UDebugHUDWidget::NativeConstruct()
{
    Super::NativeConstruct();
#if WITH_EDITOR
    if (IsDesignTime()) return;
#endif
    // Capability names are stable during a session; query them once instead of every UI update.
    if (HardwareDescription.IsEmpty())
    {
        const FSystemHardwareInfo Hardware = USystemInfoFunctionLibrary::GetSystemHardwareInfo();
        const TCHAR* RHIName = GDynamicRHI ? GDynamicRHI->GetName() : TEXT("Unknown RHI");
        HardwareDescription = FString::Printf(TEXT("CPU: %s (%d cores)\nGPU: %s [%s]"),
            *Hardware.CPUBrand, Hardware.CoreCount, *Hardware.GPUBrand, RHIName);
        TotalMemoryMB = USystemInfoFunctionLibrary::GetTotalMemory();
    }
    if (UpdateHandle == INDEX_NONE)
    {
        if (UGameUpdateSubSystem* Updates = UGameUpdateSubSystem::Get(this))
        {
            UpdateHandle = Updates->RegisterUpdate(this,
                [WeakThis = TWeakObjectPtr<UDebugHUDWidget>(this)](float DeltaSeconds)
                {
                    if (UDebugHUDWidget* Widget = WeakThis.Get()) Widget->UpdateDiagnostics(DeltaSeconds);
                }, 60);
        }
    }
}

void UDebugHUDWidget::NativeDestruct()
{
    if (UGameUpdateSubSystem* Updates = UGameUpdateSubSystem::Get(this))
        Updates->UnregisterUpdate(UpdateHandle);
    UpdateHandle = INDEX_NONE;
    SampleFrames = 0;
    SampleSeconds = 0.0f;
    Super::NativeDestruct();
}

void UDebugHUDWidget::RefreshSceneGeometryStats(UWorld* World)
{
    CachedActorCount = 0;
    CachedVisibleMeshComponents = 0;
    CachedMeshInstances = 0;
    CachedSceneVertices = 0;
    CachedSceneTriangles = 0;

    if (!IsValid(World))
    {
        return;
    }

    // Shipping-safe scene geometry audit (throttled to 1 Hz so overhead stays negligible).
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        const AActor* Actor = *It;
        if (!IsValid(Actor)) continue;
        ++CachedActorCount;

        TInlineComponentArray<UPrimitiveComponent*, 8> PrimComponents;
        Actor->GetComponents<UPrimitiveComponent>(PrimComponents);
        for (const UPrimitiveComponent* Prim : PrimComponents)
        {
            if (!IsValid(Prim) || !Prim->IsRegistered() || !Prim->IsVisible())
            {
                continue;
            }

            if (const UInstancedStaticMeshComponent* ISM = Cast<UInstancedStaticMeshComponent>(Prim))
            {
                const int32 InstanceCount = ISM->GetInstanceCount();
                if (InstanceCount <= 0) continue;
                const UStaticMesh* Mesh = ISM->GetStaticMesh();
                if (IsValid(Mesh) && Mesh->GetRenderData() && Mesh->GetRenderData()->LODResources.Num() > 0)
                {
                    const FStaticMeshLODResources& LOD0 = Mesh->GetRenderData()->LODResources[0];
                    CachedSceneVertices += static_cast<int64>(LOD0.GetNumVertices()) * static_cast<int64>(InstanceCount);
                    CachedSceneTriangles += static_cast<int64>(LOD0.GetNumTriangles()) * static_cast<int64>(InstanceCount);
                    ++CachedVisibleMeshComponents;
                    CachedMeshInstances += InstanceCount;
                }
            }
            else if (const UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(Prim))
            {
                const UStaticMesh* Mesh = SMC->GetStaticMesh();
                if (IsValid(Mesh) && Mesh->GetRenderData() && Mesh->GetRenderData()->LODResources.Num() > 0)
                {
                    const FStaticMeshLODResources& LOD0 = Mesh->GetRenderData()->LODResources[0];
                    CachedSceneVertices += static_cast<int64>(LOD0.GetNumVertices());
                    CachedSceneTriangles += static_cast<int64>(LOD0.GetNumTriangles());
                    ++CachedVisibleMeshComponents;
                    ++CachedMeshInstances;
                }
            }
            else if (const USkeletalMeshComponent* SkelComp = Cast<USkeletalMeshComponent>(Prim))
            {
                const USkeletalMesh* SkelMesh = SkelComp->GetSkeletalMeshAsset();
                if (IsValid(SkelMesh))
                {
                    if (const FSkeletalMeshRenderData* RenderData = SkelMesh->GetResourceForRendering();
                        RenderData && RenderData->LODRenderData.Num() > 0)
                    {
                        const FSkeletalMeshLODRenderData& LOD0 = RenderData->LODRenderData[0];
                        CachedSceneVertices += static_cast<int64>(LOD0.GetNumVertices());
                        CachedSceneTriangles += static_cast<int64>(LOD0.GetTotalFaces());
                        ++CachedVisibleMeshComponents;
                        ++CachedMeshInstances;
                    }
                }
            }
        }
    }
}

void UDebugHUDWidget::UpdateDiagnostics(float DeltaSeconds)
{
    if (!IsVisible() || !IsUsingNativeLayout() || !IsValid(NativeDiagnostics))
    {
        SampleFrames = 0;
        SampleSeconds = 0.0f;
        return;
    }
    if (!FMath::IsFinite(DeltaSeconds) || DeltaSeconds <= 0.0f) return;
    SampleSeconds += DeltaSeconds;
    ++SampleFrames;
    VisibleSeconds += DeltaSeconds;
    ++VisibleFrames;
    SceneStatsAccumulator += DeltaSeconds;

    const float Interval = FMath::IsFinite(RefreshIntervalSeconds)
        ? FMath::Clamp(RefreshIntervalSeconds, 0.1f, 2.0f) : 0.25f;
    if (SampleSeconds < Interval) return;

    const float FramesPerSecond = static_cast<float>(SampleFrames) / SampleSeconds;
    const float FrameMs = (FramesPerSecond > KINDA_SMALL_NUMBER) ? (1000.0f / FramesPerSecond) : 0.0f;
    SampleSeconds = 0.0f;
    SampleFrames = 0;

    UWorld* World = GetWorld();
    if (SceneStatsAccumulator >= 2.0f)
    {
        SceneStatsAccumulator = 0.0f;
        RefreshSceneGeometryStats(World);
    }

    // Shipping-safe display & RHI settings
    FIntPoint ViewportSize(0, 0);
    if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
    {
        ViewportSize = GEngine->GameViewport->Viewport->GetSizeXY();
    }
    float ScreenPercentage = 100.0f;
    if (const IConsoleVariable* ScreenPctCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage")))
    {
        ScreenPercentage = ScreenPctCVar->GetFloat();
    }
    bool bVSync = false;
    if (const IConsoleVariable* VSyncCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.VSync")))
    {
        bVSync = VSyncCVar->GetInt() != 0;
    }

    // Shipping-safe CPU/GPU thread timings & RHI draw/primitive counters
    const float GameThreadMs = FPlatformTime::ToMilliseconds(GGameThreadTime);
    const float RenderThreadMs = FPlatformTime::ToMilliseconds(GRenderThreadTime);
    const float RHIThreadMs = FPlatformTime::ToMilliseconds(GRHIThreadTime);
    const float GpuMs = FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles());
    const uint32 DrawCalls = GNumDrawCallsRHI[0];
    const uint32 PrimitivesDrawn = GNumPrimitivesDrawnRHI[0];

    // Shipping-safe memory & UObject metrics
    const FPlatformMemoryStats MemStats = FPlatformMemory::GetStats();
    const int32 UsedMB = static_cast<int32>(MemStats.UsedPhysical / (1024ULL * 1024ULL));
    const int32 PeakMB = static_cast<int32>(MemStats.PeakUsedPhysical / (1024ULL * 1024ULL));
    const int32 AvailMB = static_cast<int32>(MemStats.AvailablePhysical / (1024ULL * 1024ULL));
    const int32 LiveUObjects = GUObjectArray.GetObjectArrayNumMinusAvailable();

    // Physics configuration
    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    FString PhysicsModeText = TEXT("Sync");
    if (PhysSettings && PhysSettings->bTickPhysicsAsync)
    {
        const float FixedHz = (PhysSettings->AsyncFixedTimeStepSize > KINDA_SMALL_NUMBER)
            ? (1.0f / PhysSettings->AsyncFixedTimeStepSize) : 60.0f;
        PhysicsModeText = FString::Printf(TEXT("Async %.0fHz"), FixedHz);
    }

    APlayerController* Controller = GetOwningPlayer();
    APawn* Character = IsValid(Controller) ? Controller->GetPawn() : nullptr;
    FString CharacterPosition = TEXT("Character: N/A");
    FString CharacterRotation = TEXT("Character rotation: N/A");
    FString VelocityText = TEXT("Velocity: N/A");
    FString SpeedText = TEXT("Speed: N/A");
    if (IsValid(Character))
    {
        CharacterPosition = DebugHUDWidgetPrivate::FormatVector(TEXT("Character"), Character->GetActorLocation(), TEXT("cm"));
        CharacterRotation = DebugHUDWidgetPrivate::FormatRotation(TEXT("Character rotation"), Character->GetActorRotation());
        // Engine movement velocities are cm/s. Use m/s for both vector components and magnitude.
        const ACharacterController* CharCtrl = Cast<ACharacterController>(Character);
        const FVector RawVelocity = IsValid(CharCtrl) ? CharCtrl->GetMeasuredVelocity() : Character->GetVelocity();
        const FVector Velocity = RawVelocity / 100.0;
        VelocityText = DebugHUDWidgetPrivate::FormatVector(TEXT("Velocity"), Velocity, TEXT("m/s"));
        const double Speed = Velocity.Size();
        if (FMath::IsFinite(Speed))
        {
            SpeedText = FString::Printf(TEXT("Speed: %.2f m/s (%.1f km/h)"), Speed, Speed * 3.6);
        }
    }

    FString CameraPosition = TEXT("Camera: N/A");
    FString CameraRotation = TEXT("Camera rotation: N/A");
    if (IsValid(Controller))
    {
        FVector ViewLocation = FVector::ZeroVector;
        FRotator ViewRotation = FRotator::ZeroRotator;
        // PlayerViewPoint includes the active camera/view target, rather than control rotation.
        Controller->GetPlayerViewPoint(ViewLocation, ViewRotation);
        CameraPosition = DebugHUDWidgetPrivate::FormatVector(TEXT("Camera"), ViewLocation, TEXT("cm"));
        CameraRotation = DebugHUDWidgetPrivate::FormatRotation(TEXT("Camera rotation"), ViewRotation);
    }
    const UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(this);
    FString WorldTimeText = TEXT("World time: N/A");
    if (IsValid(Manager))
    {
        if (const UWorldData* WorldData = Manager->GetWorldData();
            IsValid(WorldData) && FMath::IsFinite(WorldData->WorldTime)
            && FMath::IsFinite(WorldData->OneDayTime) && WorldData->OneDayTime > UE_SMALL_NUMBER)
        {
            const double TotalSec = FMath::Max(0.0, static_cast<double>(WorldData->WorldTime));
            const double DayLen = static_cast<double>(WorldData->OneDayTime);
            const int32 DayIndex = static_cast<int32>(FMath::FloorToDouble(TotalSec / DayLen)) + 1;
            const double SecInDay = FMath::Fmod(TotalSec, DayLen);
            const double NormSeconds24h = (SecInDay / DayLen) * 86400.0;
            const int32 Hours = static_cast<int32>(NormSeconds24h / 3600.0) % 24;
            const int32 Minutes = static_cast<int32>(NormSeconds24h / 60.0) % 60;
            const int32 Seconds = static_cast<int32>(NormSeconds24h) % 60;
            WorldTimeText = FString::Printf(TEXT("World time: Day %d  %02d:%02d:%02d"), DayIndex, Hours, Minutes, Seconds);
        }
    }
    const ENetMode Mode = World ? World->GetNetMode() : NM_Standalone;
    const TCHAR* Network = Mode == NM_Client ? TEXT("Client")
        : Mode == NM_ListenServer ? TEXT("Listen server")
        : Mode == NM_DedicatedServer ? TEXT("Dedicated server") : TEXT("Standalone");

    const FString DrawSummary = (DrawCalls > 0 || PrimitivesDrawn > 0)
        ? FString::Printf(TEXT("RHI: DrawCalls %u  Prims %s"),
            DrawCalls, *DebugHUDWidgetPrivate::FormatCount(static_cast<int64>(PrimitivesDrawn)))
        : FString::Printf(TEXT("RHI: DrawCalls N/A (Shipping)  Meshes %d"), CachedVisibleMeshComponents);

    const FText Value = FText::FromString(FString::Printf(
        TEXT("%s\nDisplay: %dx%d (%.0f%%  VSync %s)\nMemory: %d / %d MB (Peak %d MB  Avail %d MB)\nFPS: %.1f (%.1f ms)  Avg: %.1f\nThreads: GT %.1f ms  RT %.1f ms  GPU %.1f ms  RHI %.1f ms\n%s\nScene: Verts %s  Tris %s  Meshes %d (Inst %s)\nObjects: Actors %d  UObjects %s  Physics: %s\n%s\n%s\n%s\n%s\n%s\n%s\n%s\nNetwork: %s  World: %s"),
        *HardwareDescription,
        ViewportSize.X, ViewportSize.Y, ScreenPercentage, bVSync ? TEXT("On") : TEXT("Off"),
        UsedMB, TotalMemoryMB, PeakMB, AvailMB,
        FramesPerSecond, FrameMs, static_cast<double>(VisibleFrames) / FMath::Max(VisibleSeconds, UE_DOUBLE_SMALL_NUMBER),
        GameThreadMs, RenderThreadMs, GpuMs, RHIThreadMs,
        *DrawSummary,
        *DebugHUDWidgetPrivate::FormatCount(CachedSceneVertices),
        *DebugHUDWidgetPrivate::FormatCount(CachedSceneTriangles),
        CachedVisibleMeshComponents,
        *DebugHUDWidgetPrivate::FormatCount(CachedMeshInstances),
        CachedActorCount,
        *DebugHUDWidgetPrivate::FormatCount(LiveUObjects),
        *PhysicsModeText,
        *CharacterPosition, *CharacterRotation, *CameraPosition, *CameraRotation, *VelocityText, *SpeedText,
        *WorldTimeText, Network,
        IsValid(Manager) && Manager->IsWorldLoading() ? TEXT("Loading") : TEXT("Ready")));
    if (!NativeDiagnostics->GetText().EqualTo(Value)) NativeDiagnostics->SetText(Value);
}
