// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once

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
