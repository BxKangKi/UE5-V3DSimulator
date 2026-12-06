// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Model/V3DNodeHierarchy.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DBakedNodeHierarchyTest,
    "V3DSimulator.Model.BakedNodeHierarchy",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FV3DBakedNodeHierarchyTest::RunTest(const FString&)
{
    TArray<FglTFRuntimeNode> Nodes;
    Nodes.SetNum(3);
    // The file supplies node IDs independently of row order. Mesh nodes may have no mesh ancestors.
    Nodes[0].Index = 2;
    Nodes[0].ParentIndex = 1;
    Nodes[0].Transform = FTransform(FVector(4.0, 0.0, 0.0));
    Nodes[1].Index = 0;
    Nodes[1].ParentIndex = INDEX_NONE;
    Nodes[1].Transform = FTransform(FRotator(0.0, 45.0, 0.0), FVector(2.0, 3.0, 0.0));
    Nodes[2].Index = 1;
    Nodes[2].ParentIndex = 0;
    Nodes[2].Transform = FTransform(FRotator(0.0, 90.0, 0.0), FVector(0.0, 2.0, 0.0));

    FTransform Actual;
    const FV3DNodeHierarchy Tree(Nodes);
    TestTrue(TEXT("Unordered child resolves"), Tree.TryGetModelTransform(Nodes[0], Actual));
    TestTrue(TEXT("Mesh includes transforms from both ancestors"),
        Actual.Equals((Nodes[0].Transform * Nodes[2].Transform) * Nodes[1].Transform));
    TestTrue(TEXT("Root uses its authored local transform"), Tree.TryGetModelTransform(Nodes[1], Actual)
        && Actual.Equals(Nodes[1].Transform));

    Nodes[0].MeshIndex = 0;
    Nodes[1].MeshIndex = INDEX_NONE;
    Nodes[2].MeshIndex = 1;
    Nodes[1].Transform.SetScale3D(FVector(2.0, 3.0, 4.0));
    TestEqual(TEXT("Mesh ancestors share one dynamic placement root"), Tree.FindCommonMeshRoot(2), 0);
    const FTransform RootScale(FQuat::Identity, FVector::ZeroVector, Nodes[1].Transform.GetScale3D());
    TestTrue(TEXT("Dynamic normalization keeps authored root scale and transform order"),
        Tree.TryGetModelTransform(Nodes[0], Actual, 0)
        && Actual.Equals((Nodes[0].Transform * Nodes[2].Transform) * RootScale));
    Nodes[0].ParentIndex = INDEX_NONE;
    TestEqual(TEXT("Independent mesh roots keep their authored placement"), Tree.FindCommonMeshRoot(2), INDEX_NONE);
    Nodes[0].ParentIndex = 1;

    Nodes[1].ParentIndex = 2;
    TestFalse(TEXT("Cycle terminates"), FV3DNodeHierarchy(Nodes).TryGetModelTransform(Nodes[0], Actual));
    Nodes[1].ParentIndex = 7;
    TestFalse(TEXT("Missing parent is rejected"), FV3DNodeHierarchy(Nodes).TryGetModelTransform(Nodes[0], Actual));
    return true;
}
#endif
