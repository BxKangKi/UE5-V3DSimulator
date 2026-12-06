// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"
#include "System/V3DStreamingPolicy.h"

namespace V3DHISMChunkPolicy
{
    constexpr double ChunkSizeCm = 1024.0 * 100.0;
    // Bound each UObject mutation/tree snapshot even in an exceptionally dense chunk.
    constexpr int32 MaxInstancesPerComponent = 2048;
    inline FIntVector Key(const FVector& WorldPosition, const double CellSize = ChunkSizeCm)
    {
        const auto Cell = [CellSize](double Value)
        {
            return static_cast<int32>(FMath::Clamp<double>(
                FMath::FloorToDouble(Value / CellSize), MIN_int32, MAX_int32));
        };
        return FIntVector(Cell(WorldPosition.X), Cell(WorldPosition.Y), Cell(WorldPosition.Z));
    }
    inline FBox CellBounds(const FIntVector& Cell)
    {
        const FVector Min(double(Cell.X) * ChunkSizeCm, double(Cell.Y) * ChunkSizeCm,
            double(Cell.Z) * ChunkSizeCm);
        return FBox(Min, Min + FVector(ChunkSizeCm));
    }
    inline bool InRange(const FBox& Bounds, TConstArrayView<FVector> Observers, double DistanceCm)
    {
        if (!Bounds.IsValid || !FMath::IsFinite(DistanceCm) || DistanceCm < 0.0) return false;
        for (const FVector& Observer : Observers)
            if (!Observer.ContainsNaN() && Bounds.ComputeSquaredDistanceToPoint(Observer) <= FMath::Square(DistanceCm)) return true;
        return false;
    }
    /** Compute a scene's transformed bounds and both residency thresholds once per camera update. */
    struct FSceneRange
    {
        FBox Bounds;
        double LoadDistanceSq = 0.0;
        double RetainDistanceSq = 0.0;

        FSceneRange(const FVector& Center, const FVector& Size, const FTransform& Transform,
            double Distance, double Hysteresis, double MaxDistanceCm)
        {
            const FVector Half = Size.GetAbs() * 0.5;
            Bounds = FBox(Center - Half, Center + Half).TransformBy(Transform);
            const double BaseRadius = FMath::Max(FMath::Min(MaxDistanceCm, ChunkSizeCm),
                V3DStreamingPolicy::LoadRadius(Size, Transform.GetScale3D().GetAbs().GetMax(), Distance, MaxDistanceCm));
            // Include the far corner of a selected cell while respecting the hard render cap.
            constexpr double CellDiagonal = 1.7320508075688772 * ChunkSizeCm;
            LoadDistanceSq = FMath::Square(FMath::Min(MaxDistanceCm, BaseRadius + CellDiagonal));
            RetainDistanceSq = FMath::Square(FMath::Min(MaxDistanceCm,
                BaseRadius * FMath::Clamp(Hysteresis, 1.0, 2.0) + CellDiagonal));
        }
    };

    inline bool SceneInRange(const FVector& Center, const FVector& Size, const FTransform& Transform,
        const FVector& Observer, double Distance, double Hysteresis = 1.0,
        double MaxDistanceCm = V3DStreamingPolicy::DefaultMaxRenderDistanceCm)
    {
        const FSceneRange Range(Center, Size, Transform, Distance, Hysteresis, MaxDistanceCm);
        return Range.Bounds.ComputeSquaredDistanceToPoint(Observer) <= Range.RetainDistanceSq;
    }

}
