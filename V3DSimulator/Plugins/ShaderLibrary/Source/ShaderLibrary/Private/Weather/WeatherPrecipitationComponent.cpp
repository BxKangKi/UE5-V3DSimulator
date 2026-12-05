// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "WeatherPrecipitationComponent.h"
#include "Async/ParallelFor.h"
#include "PrecipitationField.h"
#include "Weather/WeatherSurfaceComponent.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "UObject/ConstructorHelpers.h"

struct FWeatherSpriteBatch
{
    WeatherField::FField Field;
    TArray<FVector> Positions;
    TArray<FVector> LayerPositions[WeatherField::FField::LayerCount];
    int32 Capacity=0;
    double Time=0.;
    TOptional<bool> SnowMaterial;
};

UWeatherPrecipitationComponent::UWeatherPrecipitationComponent(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    PrimaryComponentTick.bCanEverTick=false;
    SetMobility(EComponentMobility::Movable);
    SetCollisionEnabled(ECollisionEnabled::NoCollision);
    SetGenerateOverlapEvents(false);
    SetCanEverAffectNavigation(false);
    SetCastShadow(false);
    SetReceivesDecals(false);
    SetVisibility(false);
    // The engine's two-sided translucent surface material supports a texture, tint
    // and per-pixel opacity on ordinary mesh vertices in cooked builds as well as PIE.
    static ConstructorHelpers::FObjectFinder<UMaterialInterface> Material(
        TEXT("/Engine/EngineMaterials/Widget3DPassThrough_Translucent.Widget3DPassThrough_Translucent"));
    SpriteParent=Material.Object;
}

bool UWeatherPrecipitationComponent::SetSpriteMaterial(bool Snow)
{
    if (!IsValid(SpriteParent)) return false;
    if (!SpriteMaterial)
    {
        SpriteMaterial=UMaterialInstanceDynamic::Create(SpriteParent,this);
        if (!SpriteMaterial) return false;
        SpriteMaterial->SetVectorParameterValue(TEXT("TintColorAndOpacity"),FLinearColor::White);
        SpriteMaterial->SetVectorParameterValue(TEXT("BackColor"),FLinearColor::Transparent);
        SpriteMaterial->SetScalarParameterValue(TEXT("OpacityFromTexture"),1.f);
        SetMaterial(0,SpriteMaterial);
    }
    if (Batch->SnowMaterial.IsSet() && Batch->SnowMaterial.GetValue()==Snow) return true;
    auto& Shape=Snow ? SnowShape : RainShape;
    if (!Shape)
    {
        constexpr int32 Side=64;
        UTexture2D* Texture=UTexture2D::CreateTransient(Side,Side,PF_B8G8R8A8);
        if (!Texture || !Texture->GetPlatformData()) return false;
        auto& Mip=Texture->GetPlatformData()->Mips[0];
        auto* Pixels=static_cast<FColor*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
        if (Pixels)
        {
            for (int32 Y=0;Y<Side;++Y) for (int32 X=0;X<Side;++X)
            {
                const float Alpha=WeatherField::SpriteAlpha(Snow,2.*(X+.5)/Side-1.,2.*(Y+.5)/Side-1.);
                FColor Color=Snow ? FColor(244,249,255) : FColor(173,204,226);
                Color.A=static_cast<uint8>(FMath::RoundToInt(255.f*Alpha));
                Pixels[Y*Side+X]=Color;
            }
        }
        Mip.BulkData.Unlock();
        if (!Pixels) return false;
        Texture->NeverStream=true; Texture->SRGB=true; Texture->Filter=TF_Bilinear;
        Texture->AddressX=TA_Clamp; Texture->AddressY=TA_Clamp;
        Texture->UpdateResource(); Shape=Texture;
    }
    SpriteMaterial->SetTextureParameterValue(TEXT("SlateUI"),Shape);
    Batch->SnowMaterial=Snow;
    return true;
}

void UWeatherPrecipitationComponent::Stop()
{
    if (IsVisible()) SetVisibility(false);
    if (!Batch) return;
    ClearAllMeshSections(); SetMaterial(0,nullptr);
    Batch.Reset(); SpriteMaterial=nullptr; RainShape=nullptr; SnowShape=nullptr;
}

void UWeatherPrecipitationComponent::DrawWeather(const FVector& Camera,const FVector& Forward,const FVector& CameraRight,
    double RadiusCm,double SourceHeight,float DeltaSeconds,float Strength,bool Snow,const UWeatherSurfaceComponent* Roof)
{
    if (Strength<=0.f) { Stop(); return; }
    if (!Batch) Batch=MakeShared<FWeatherSpriteBatch>();
    if (!SetSpriteMaterial(Snow)) return;
    SetWorldLocation(Camera);
    const FVector Eye=Camera+FVector(GetWorld()->OriginLocation);
    Batch->Time+=DeltaSeconds;
    const double BatchTime = Batch->Time;
    // Evaluate all 3 independent precipitation layers in parallel on worker threads.
    ParallelFor(WeatherField::FField::LayerCount, [&](int32 LayerIdx)
    {
        TArray<FVector>& Out = Batch->LayerPositions[LayerIdx];
        Out.Reset();
        Batch->Field.VisitLayer(LayerIdx, Eye.X, Eye.Y, Eye.Z, BatchTime, RadiusCm, SourceHeight, Strength, Snow,
            [&](const WeatherField::FDrop& P)
        {
            const FVector Pos(P.X, P.Y, P.Z);
            if (FVector::DotProduct(Pos, Forward) < -100. || Pos.SizeSquared() < 225. || P.Scale < .01) return;
            if (Roof && Roof->BlocksPrecipitation(Eye.X + P.X, Eye.Y + P.Y, Eye.Z + P.Z)) return;
            const FVector Facing = -Pos.GetSafeNormal();
            FVector Across = CameraRight - Facing * FVector::DotProduct(CameraRight, Facing);
            if (!Across.Normalize())
            {
                FVector Other;
                Facing.FindBestAxisVectors(Across, Other);
            }
            FVector Along = FVector::CrossProduct(Facing, Across).GetSafeNormal();
            double Length = P.Width;
            if (!Snow)
            {
                const FVector Velocity(P.VX, P.VY, P.VZ);
                const FVector Projected = Velocity - Facing * FVector::DotProduct(Velocity, Facing);
                const double Speed = Projected.Size();
                if (Speed > 1.e-3) { Along = Projected / Speed; Across = FVector::CrossProduct(Along, Facing); }
                Length = WeatherField::StreakLength(P.Width, Speed);
            }
            Across *= .5 * P.Width * P.Scale;
            Along *= .5 * Length * P.Scale;
            Out.Add(Pos - Across - Along); Out.Add(Pos + Across - Along);
            Out.Add(Pos + Across + Along); Out.Add(Pos - Across + Along);
        });
    });

    auto& Points = Batch->Positions;
    int32 TotalVerts = 0;
    for (int32 LayerIdx = 0; LayerIdx < WeatherField::FField::LayerCount; ++LayerIdx)
        TotalVerts += Batch->LayerPositions[LayerIdx].Num();
    Points.Reset(TotalVerts);
    for (int32 LayerIdx = 0; LayerIdx < WeatherField::FField::LayerCount; ++LayerIdx)
        Points.Append(Batch->LayerPositions[LayerIdx]);
    const int32 Count=Points.Num()/4;
    if (!Count) { if (IsVisible()) SetVisibility(false); return; }
    const bool Grow=Count>Batch->Capacity;
    if (Grow) Batch->Capacity=FMath::DivideAndRoundUp(Count,128)*128;
    // Keeping the index/UV buffers and padding unused slots with degenerate triangles
    // avoids recreating a scene proxy as individual particles cross the roof or camera.
    Points.SetNumZeroed(Batch->Capacity*4,EAllowShrinking::No);
    if (Grow)
    {
        TArray<int32> Triangles; TArray<FVector2D> UV;
        Triangles.Reserve(Batch->Capacity*6); UV.Reserve(Batch->Capacity*4);
        for (int32 I=0;I<Batch->Capacity;++I)
        {
            const int32 B=I*4;
            Triangles.Append({B,B+1,B+2,B,B+2,B+3});
            UV.Append({FVector2D(0,0),FVector2D(1,0),FVector2D(1,1),FVector2D(0,1)});
        }
        CreateMeshSection_LinearColor(0,Points,Triangles,{},UV,{},{},false,false);
    }
    else UpdateMeshSection_LinearColor(0,Points,{},{},{},{},false);
    if (!IsVisible()) SetVisibility(true);
}
