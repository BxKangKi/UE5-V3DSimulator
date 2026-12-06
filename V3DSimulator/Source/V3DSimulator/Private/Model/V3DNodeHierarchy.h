// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once

#include "CoreMinimal.h"
#include "glTFRuntimeAsset.h"

/** Non-owning lookup for one immutable baked node table, scoped to component assembly. */
class FV3DNodeHierarchy
{
public:
    explicit FV3DNodeHierarchy(const TArray<FglTFRuntimeNode>& Nodes)
        : Source(Nodes)
    {
        // Portable node IDs are dense, but the file may serialize rows in any order.
        RowsById.Init(INDEX_NONE, Source.Num());
        for (int32 Row = 0; Row < Source.Num(); ++Row)
        {
            if (RowsById.IsValidIndex(Source[Row].Index)) RowsById[Source[Row].Index] = Row;
        }
    }

    // Dynamic entities remove placement rotation/translation only if all renderable nodes
    // share one root. Cache root IDs along each visited path, including non-rendering parents.
    int32 FindCommonMeshRoot(const int32 MeshCount) const
    {
        TArray<int32> Roots;
        Roots.Init(INDEX_NONE, Source.Num());
        TArray<int32> Path;
        int32 Common = INDEX_NONE;
        for (const FglTFRuntimeNode& Node : Source)
        {
            if (Node.MeshIndex < 0 || Node.MeshIndex >= MeshCount) continue;
            Path.Reset();
            int32 Id = Node.Index;
            for (;;)
            {
                if (!RowsById.IsValidIndex(Id) || RowsById[Id] == INDEX_NONE) return INDEX_NONE;
                if (Roots[Id] != INDEX_NONE) { Id = Roots[Id]; break; }
                if (Path.Num() >= Source.Num()) return INDEX_NONE;
                Path.Add(Id);
                const int32 Parent = Source[RowsById[Id]].ParentIndex;
                if (Parent == INDEX_NONE) break;
                Id = Parent;
            }
            for (const int32 Visited : Path) Roots[Visited] = Id;
            if (Common != INDEX_NONE && Common != Id) return INDEX_NONE;
            Common = Id;
        }
        return Common;
    }

    bool TryGetModelTransform(const FglTFRuntimeNode& Node, FTransform& OutTransform,
        const int32 ScaleOnlyRootId = INDEX_NONE) const
    {
        const auto LocalTransform = [ScaleOnlyRootId](const FglTFRuntimeNode& Row)
        {
            if (Row.Index != ScaleOnlyRootId) return Row.Transform;
            return FTransform(FQuat::Identity, FVector::ZeroVector, Row.Transform.GetScale3D());
        };
        OutTransform = LocalTransform(Node);
        if (!RowsById.IsValidIndex(Node.Index) || OutTransform.ContainsNaN()) return false;

        // Keep the original child-to-root multiplication order for rotated nonuniform scales.
        // Validation rejects cycles. A bounded walk also terminates on an inconsistent facade.
        int32 ParentId = Node.ParentIndex;
        for (int32 Depth = 1; ParentId != INDEX_NONE; ++Depth)
        {
            if (Depth >= Source.Num() || !RowsById.IsValidIndex(ParentId)) return false;
            const int32 ParentRow = RowsById[ParentId];
            if (ParentRow == INDEX_NONE) return false;

            const FglTFRuntimeNode& Parent = Source[ParentRow];
            if (Parent.Transform.ContainsNaN()) return false;
            OutTransform = OutTransform * LocalTransform(Parent);
            ParentId = Parent.ParentIndex;
        }
        return !OutTransform.ContainsNaN();
    }

private:
    const TArray<FglTFRuntimeNode>& Source;
    TArray<int32> RowsById;
};
