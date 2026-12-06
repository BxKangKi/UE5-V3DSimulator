// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "World/WorldEnvironmentConfig.h"
#include "System/WorldArchive.h"

namespace
{
    template<typename TRegion>
    bool ContainsRegionPoint(const TRegion& Region, const FVector& Point)
    {
        if (Point.ContainsNaN()) return false;
        if (Region.ConvexPlanes.IsEmpty() && Region.bSphere)
            return FVector::DistSquared(Point, Region.Center) <= FMath::Square(double(Region.Radius));
        if (!FBox(Region.Min, Region.Max).IsInsideOrOn(Point)) return false;
        for (const FPlane& Plane : Region.ConvexPlanes)
            if (Plane.PlaneDot(Point) > 1.0) return false;
        return true;
    }

    void ReadConvexPlanes(const FJsonObject& Object, TArray<FPlane>& OutPlanes)
    {
        const TArray<TSharedPtr<FJsonValue>>* Planes = nullptr;
        if (!Object.TryGetArrayField(TEXT("ConvexPlanes"), Planes) || !Planes) return;
        for (const TSharedPtr<FJsonValue>& Value : *Planes)
        {
            const TArray<TSharedPtr<FJsonValue>>* Coefficients = nullptr;
            if (!Value || !Value->TryGetArray(Coefficients) || !Coefficients || Coefficients->Num() != 4) continue;
            double Values[4];
            bool bValid = true;
            for (int32 I = 0; I < 4; ++I)
            {
                const auto& Coefficient = (*Coefficients)[I];
                if (!Coefficient || !Coefficient->TryGetNumber(Values[I]) || !FMath::IsFinite(Values[I]))
                {
                    bValid = false;
                    break;
                }
            }
            if (!bValid) continue;
            FPlane Plane(Values[0], Values[1], Values[2], Values[3]);
            const double LengthSquared = FVector::DotProduct(Plane, Plane);
            if (FMath::IsFinite(LengthSquared) && Plane.Normalize() && FMath::IsFinite(Plane.W))
                OutPlanes.Add(Plane);
        }
    }
}

bool FV3DWaterRegionDefinition::Contains(const FVector& Point) const { return ContainsRegionPoint(*this, Point); }

bool FV3DEnvironmentConfig::Parse(const TSharedPtr<FJsonObject>& Root, FV3DEnvironmentConfig& Out, FString& Error)
{
    Out = {}; Error.Reset();
    if (!Root.IsValid()) { Error = TEXT("Environment config must be an object."); return false; }
    auto Fail = [&Error](const FString& Field) { Error = TEXT("Invalid environment field: ") + Field; return false; };
    auto Number = [](const TSharedPtr<FJsonObject>& J, const TCHAR* Key, double& V, double Min, double Max)
    { return !J->HasField(Key) || (J->HasTypedField<EJson::Number>(Key) && J->TryGetNumberField(Key, V) && FMath::IsFinite(V) && V >= Min && V <= Max); };
    auto Reference = [](const TSharedPtr<FJsonObject>& J, const TCHAR* Key, FString& V)
    {
        if (!J->HasField(Key)) return true;
        if (!J->TryGetStringField(Key, V)) return false;
        FGuid Id;
        return V.IsEmpty() || V == TEXT("none") || (V.StartsWith(TEXT("event://")) && V.Len() > 8 && V.Len() <= 136) || FGWorldArchive::ParseSoundReference(V, Id);
    };
    const TSharedPtr<FJsonObject>* A = nullptr;
    if (Root->HasField(TEXT("Audio")))
    {
        if (!Root->TryGetObjectField(TEXT("Audio"), A) || !A || !A->IsValid()) return Fail(TEXT("Audio"));
        auto& S = Out.Audio;
        if ((*A)->HasField(TEXT("DefaultFootstepLoop")))
        {
            bool Value = false;
            if (!(*A)->HasTypedField<EJson::Boolean>(TEXT("DefaultFootstepLoop"))
                || !(*A)->TryGetBoolField(TEXT("DefaultFootstepLoop"), Value))
                return Fail(TEXT("Audio Loop must be a boolean"));
            S.DefaultFootstepLoop = Value;
        }
        if ((*A)->HasField(TEXT("bGlobalAcoustics"))
            && (!(*A)->HasTypedField<EJson::Boolean>(TEXT("bGlobalAcoustics"))
                || !(*A)->TryGetBoolField(TEXT("bGlobalAcoustics"), S.bGlobalAcoustics)))
            return Fail(TEXT("bGlobalAcoustics"));
        if (!Reference(*A, TEXT("DefaultFootstep"), S.DefaultFootstep)
            || !Reference(*A, TEXT("WaterEnter"), S.WaterEnter)
            || !Reference(*A, TEXT("WaterExit"), S.WaterExit))
            return Fail(TEXT("Audio sound reference"));
        auto ParseSoundArray = [&](const TCHAR* FieldName, TArray<FString>& OutArray) -> bool
        {
            if (!(*A)->HasField(FieldName)) return true;
            const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
            if (!(*A)->TryGetArrayField(FieldName, Items) || !Items || Items->Num() > 32)
                return false;
            for (const auto& Item : *Items)
            {
                FString Ref;
                FGuid Id;
                if (!Item.IsValid() || !Item->TryGetString(Ref)) return false;
                if (Ref.IsEmpty() || Ref == TEXT("none")) continue;
                if (!((Ref.StartsWith(TEXT("event://")) && Ref.Len() > 8 && Ref.Len() <= 136) || FGWorldArchive::ParseSoundReference(Ref, Id)))
                    return false;
                OutArray.Add(MoveTemp(Ref));
            }
            return true;
        };
        if (!ParseSoundArray(TEXT("WaterWadeSounds"), S.WaterWadeSounds)
            || !ParseSoundArray(TEXT("SwimSurfaceSounds"), S.SwimSurfaceSounds)
            || !ParseSoundArray(TEXT("SwimUnderwaterSounds"), S.SwimUnderwaterSounds)
            || !ParseSoundArray(TEXT("WetFootstepSounds"), S.WetFootstepSounds))
        {
            return Fail(TEXT("Audio sound array"));
        }
        double Volume = S.MusicVolume, Absorption = S.Absorption, Distance = S.ProbeDistanceCm;
        if (!Number(*A, TEXT("MusicVolume"), Volume, 0, 2)
            || !Number(*A, TEXT("Absorption"), Absorption, .02, 1)
            || !Number(*A, TEXT("ProbeDistanceCm"), Distance, 100, 20000))
            return Fail(TEXT("Audio range"));
        S.MusicVolume = Volume; S.Absorption = Absorption; S.ProbeDistanceCm = Distance;
    }
    auto Vector = [](const TSharedPtr<FJsonObject>& J, const TCHAR* Key, FVector& V)
    {
        const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
        if (!J->TryGetArrayField(Key, Array) || Array->Num() != 3) return false;
        double X, Y, Z;
        if (!(*Array)[0].IsValid() || !(*Array)[1].IsValid() || !(*Array)[2].IsValid()
            || !(*Array)[0]->TryGetNumber(X) || !(*Array)[1]->TryGetNumber(Y) || !(*Array)[2]->TryGetNumber(Z)) return false;
        V = FVector(X, Y, Z);
        return !V.ContainsNaN() && V.GetAbs().GetMax() <= 1.e9;
    };

    if (Root->HasField(TEXT("Waters")))
    {
        const TArray<TSharedPtr<FJsonValue>>* WaterItems = nullptr;
        if (!Root->TryGetArrayField(TEXT("Waters"), WaterItems) || WaterItems->Num() > 256)
            return Fail(TEXT("Waters (max 256)"));
        TSet<FName> WaterNames;
        for (const auto& Value : *WaterItems)
        {
            const auto J = Value.IsValid() && Value->Type == EJson::Object ? Value->AsObject() : nullptr;
            FString Name, Shape = TEXT("Box");
            FV3DWaterRegionDefinition W;
            if (!J.IsValid() || !J->TryGetStringField(TEXT("Name"), Name) || Name.IsEmpty() || Name.Len() > 128)
                return Fail(TEXT("Water.Name"));
            W.Name = FName(Name);
            if (W.Name.IsNone() || Name != Name.TrimStartAndEnd() || WaterNames.Contains(W.Name))
                return Fail(TEXT("duplicate Water.Name"));
            WaterNames.Add(W.Name);
            if (J->HasField(TEXT("Shape")) && !J->TryGetStringField(TEXT("Shape"), Shape))
                return Fail(TEXT("Water.Shape"));
            W.bSphere = Shape == TEXT("Sphere");
            if (W.bSphere)
            {
                double Radius = W.Radius;
                if (!Vector(J, TEXT("Center"), W.Center) || !Number(J, TEXT("Radius"), Radius, 1, 1.e8))
                    return Fail(TEXT("Water sphere"));
                W.Radius = static_cast<float>(Radius);
                W.WaterLevel = static_cast<float>(W.Center.Z + Radius);
            }
            else if (Shape == TEXT("Convex") || Shape == TEXT("Box"))
            {
                if (!Vector(J, TEXT("Min"), W.Min) || !Vector(J, TEXT("Max"), W.Max)
                    || W.Min.X >= W.Max.X || W.Min.Y >= W.Max.Y || W.Min.Z >= W.Max.Z)
                    return Fail(TEXT("Water bounds"));
                W.WaterLevel = static_cast<float>(W.Max.Z);
                if (Shape == TEXT("Convex"))
                {
                    ReadConvexPlanes(*J, W.ConvexPlanes);
                }
            }
            else
            {
                return Fail(TEXT("Water.Shape"));
            }
            double LevelVal = W.WaterLevel;
            if (J->HasField(TEXT("WaterLevel")))
            {
                if (!Number(J, TEXT("WaterLevel"), LevelVal, -1.e9, 1.e9))
                    return Fail(TEXT("Water.WaterLevel"));
                W.WaterLevel = static_cast<float>(LevelVal);
            }
            J->TryGetStringField(TEXT("SourceNode"), W.SourceNode);
            Out.Waters.Add(MoveTemp(W));
        }
    }

    return true;
}
