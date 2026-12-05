// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once

#include "CoreMinimal.h"
#include "Character/BoneNameNormalization.h"
#include "UObject/NameTypes.h"

// Animation and Chaos must agree on which bones belong to hair. Two independent
// name lists allowed braid/twintail/sideburn bones to be animated AND ragdolled,
// so the later physics blend overwrote the animation solver's output.
namespace HairBonePolicy
{
    /** Stack-owned normalized text. Never retain GetData() beyond this object's lifetime. */
    class FNormalizedName
    {
    public:
        explicit FNormalizedName(const FName BoneName)
        {
            // NAME_SIZE covers the name entry only. ToString also appends a numeric instance
            // suffix and '\0'; the engine constant preserves both without truncation or a heap.
            const uint32 SourceLength = BoneName.ToString(Buffer);
            Length = static_cast<int32>(V3DBoneNameText::NormalizeInPlace(Buffer, SourceLength,
                [](const TCHAR Character) { return FChar::ToLower(Character); }));
        }

        const TCHAR* GetData() const { return Buffer; }
        int32 Len() const { return Length; }
        // Patterns passed here are already lowercase and contain no removable separators.
        bool Contains(const TCHAR* Pattern) const { return FCString::Strstr(Buffer, Pattern) != nullptr; }
        bool EndsWith(const TCHAR* Suffix) const
        {
            const int32 SuffixLength = FCString::Strlen(Suffix);
            return Length >= SuffixLength && FCString::Strcmp(Buffer + Length - SuffixLength, Suffix) == 0;
        }

    private:
        TCHAR Buffer[FName::StringBufferSize];
        int32 Length = 0;
    };

    inline FString Normalize(const FName BoneName)
    {
        const FNormalizedName Name(BoneName);
        return FString(Name.Len(), Name.GetData());
    }

    inline bool IsHairLike(const FNormalizedName& Name)
    {
        return Name.Contains(TEXT("hair"))
            || Name.Contains(TEXT("ponytail"))
            || Name.Contains(TEXT("twintail"))
            || Name.Contains(TEXT("bang"))
            || Name.Contains(TEXT("ahoge"))
            || Name.Contains(TEXT("fringe"))
            || Name.Contains(TEXT("sideburn"))
            || Name.Contains(TEXT("braid"));
    }

    inline bool IsHairLike(const FName BoneName)
    {
        return IsHairLike(FNormalizedName(BoneName));
    }

    inline bool IsHolderRoot(const FName BoneName)
    {
        // Imported rigs often use names such as "rig:Hair_Root". The holder
        // remains attached to its animated/physical head; only descendants move.
        return FNormalizedName(BoneName).EndsWith(TEXT("hairroot"));
    }
}
