// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once

namespace V3DAsyncTreeBuildPolicy
{
    enum class EResult { Complete, Waiting, Requested };

    /**
     * One nonblocking step of the HISM completion contract. A request can be deferred or
     * invalidated by engine-side work. Only the observed completed tree releases ownership.
     * The template keeps this scheduling policy independently testable without mocking UE.
     */
    template <typename ComponentType>
    inline EResult Advance(ComponentType& Component, const bool bAllowBuild)
    {
        if (Component.IsTreeFullyBuilt()) return EResult::Complete;
        if (Component.IsAsyncBuilding() || !bAllowBuild) return EResult::Waiting;
        Component.BuildTreeIfOutdated(true, false);
        return Component.IsTreeFullyBuilt() ? EResult::Complete : EResult::Requested;
    }
}
