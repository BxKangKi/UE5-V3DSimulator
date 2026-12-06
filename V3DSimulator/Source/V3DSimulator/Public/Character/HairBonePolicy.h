// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once

#include "CoreMinimal.h"
#include <cstddef>

namespace V3DBoneNameText
{
    /**
     * Imported bone labels use several interchangeable separators. Compact them in one pass.
     * Buffer must contain Length characters plus a writable terminator. Write never overtakes
     * Read, so the input and output may be the same array. Case conversion is supplied by the
     * caller to retain Unreal's TCHAR/Unicode rules; digits and non-separator characters survive.
     * This helper has no engine or allocator dependency and can be tested outside the editor.
     */
    template <typename CharType, typename LowercaseFunction>
    inline std::size_t NormalizeInPlace(CharType* Buffer, const std::size_t Length,
        LowercaseFunction ToLower)
    {
        std::size_t Written = 0;
        for (std::size_t Read = 0; Read < Length; ++Read)
        {
            const CharType Character = Buffer[Read];
            if (Character == CharType('_') || Character == CharType('-')
                || Character == CharType('.') || Character == CharType(' ')
                || Character == CharType(':')) continue;
            Buffer[Written++] = ToLower(Character);
        }
        Buffer[Written] = CharType(0);
        return Written;
    }
}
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

    inline bool IsDynRoot(const FNormalizedName& Name)
    {
        return Name.EndsWith(TEXT("dynroot"));
    }

    inline bool IsDynRoot(const FName BoneName)
    {
        return IsDynRoot(FNormalizedName(BoneName));
    }

    inline bool IsAnimationPhysicsRoot(const FNormalizedName& Name)
    {
        return IsHairLike(Name) || IsDynRoot(Name);
    }

    inline bool IsAnimationPhysicsRoot(const FName BoneName)
    {
        return IsAnimationPhysicsRoot(FNormalizedName(BoneName));
    }

    inline bool IsHolderRoot(const FName BoneName)
    {
        // Imported rigs often use names such as "rig:Hair_Root" or "rig:Dyn_Root". The holder
        // remains attached to its animated/physical parent bone; only descendants move.
        const FNormalizedName Name(BoneName);
        return Name.EndsWith(TEXT("hairroot")) || Name.EndsWith(TEXT("dynroot"));
    }
}
