// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "WeatherSurfaceComponent.generated.h"

class UDecalComponent;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class UMaterialParameterCollection;
class UNiagaraComponent;
class UProceduralMeshComponent;
class USceneCaptureComponent2D;
class UTextureRenderTarget2D;
struct FWeatherSurfaceState;

struct FWeatherWaterBox
{
    FTransform LocalToWorld = FTransform::Identity;
    FTransform WorldToLocal = FTransform::Identity;
    FVector HalfExtent = FVector::ZeroVector;
    FVector Center = FVector::ZeroVector;
    double TopZ = 0.0;

    bool Equals(const FWeatherWaterBox& Other, double Tol = 1.0) const
    {
        return Center.Equals(Other.Center, Tol)
            && HalfExtent.Equals(Other.HalfExtent, Tol)
            && FMath::IsNearlyEqual(TopZ, Other.TopZ, Tol)
            && WorldToLocal.GetRotation().Equals(Other.WorldToLocal.GetRotation(), 1.e-3);
    }
};

/**
 * Real-time GPU orthographic depth ceiling/water-bound mask and surface wetness controller.
 * Uses a 512x512 (12.5 cm/texel over 64 m) depth-only SceneCapture2D for instant, shimmer-free
 * decal occlusion and a compact 64x64 (16 KiB) height cache for particle rain blocking.
 */
UCLASS()
class SHADERLIBRARY_API UWeatherSurfaceComponent : public UActorComponent
{
    GENERATED_BODY()
public:
    UWeatherSurfaceComponent();
    virtual ~UWeatherSurfaceComponent();
    void Bind(USceneCaptureComponent2D* InCapture, UNiagaraComponent* InParticles, UDecalComponent* InDecal);
    void SetMaterial(UMaterialInterface* Parent);
    void SetRadius(float Cm);
    void SetRates(float Wet, float Dry, float Accumulate, float Melt);
    void SetPrecipitation(bool Snow, float Intensity);
    void SetWaterBounds(const TArray<FWeatherWaterBox>& InBounds);
    void Update(const FVector& Camera, const FVector& Forward, float DeltaSeconds);
    bool HasDeposits() const;
    bool HasRainImage() const;
    /** Thread-safe read-only query (absolute world cm including origin offset) for parallel rain generation. */
    bool BlocksPrecipitation(double X, double Y, double Z) const;
    float GetCoverage() const;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

protected:
    /** Maximum particle-blocking vertical traces per frame (time-budgeted). */
    UPROPERTY(EditAnywhere, Category="Weather|Performance", meta=(ClampMin="8", ClampMax="64"))
    int32 MaxTracesPerFrame = 24;

private:
    UPROPERTY(Transient) TObjectPtr<USceneCaptureComponent2D> Capture;
    UPROPERTY(Transient) TObjectPtr<UNiagaraComponent> Particles;
    UPROPERTY(Transient) TObjectPtr<UDecalComponent> Decal;
    UPROPERTY(Transient) TObjectPtr<UMaterialInterface> SurfaceParent;
    UPROPERTY() TObjectPtr<UMaterialInterface> DefaultDecalMaterial;
    UPROPERTY(Transient) TObjectPtr<UMaterialInterface> AuthoredDecalMaterial;
    UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> SurfaceMID;
    UPROPERTY(Transient) TObjectPtr<UTextureRenderTarget2D> RealtimeDepthRT;
    UPROPERTY(Transient) TObjectPtr<UProceduralMeshComponent> WaterOccluderMesh;
    UPROPERTY() TObjectPtr<UMaterialParameterCollection> ShaderLibraryMPC;
    TSharedPtr<FWeatherSurfaceState> State;
    float Radius = 819200.f;

    void InitializeMaterialParameters();
    void EnsureRealtimeDepthCapture();
    void RebuildWaterOccluderMesh();
    void PublishProjection(const FVector& Camera, const FVector& Shift, float RenderRadius);
    void ReleaseMaps();
};
