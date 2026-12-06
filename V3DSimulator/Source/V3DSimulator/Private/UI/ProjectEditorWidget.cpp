// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "UI/ProjectEditorWidget.h"
#include "Widgets/SOverlay.h"
#include "InputCoreTypes.h"
#include "UI/BuildStatusWidget.h"
#include "Engine/CollisionProfile.h"
#include "UI/HUDStyle.h"
#include "Setting/GameSettings.h"
#include "Styling/CoreStyle.h"
#include "Brushes/SlateColorBrush.h"
#include "Widgets/Layout/SWrapBox.h"
#include "SV3DModelPreview.h"
#include "Format/v3d.h"
#include "Widgets/Layout/SBox.h"
#include "System/ProjectSourceModelBuilder.h"
#include "Simulator/ModelDefinitionJson.h"
#include "Simulator/NodeTokenLibrary.h"
#include "Serialization/JsonReader.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Animation/Skeleton.h"
#include "Materials/MaterialInterface.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/GameManagerSubSystem.h"
#include "System/SafeFileIO.h"
#include "System/ProjectWorkspace.h"
#include "System/JsonMetadata.h"
#include "Containers/Ticker.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Text/STextBlock.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "System/SourceModelImport.h"
#include "System/V3DTerrain.h"
#include "Model/V3DMaterialAssetReferences.h"
#include "Model/ModelData.h"
#include "System/JsonHelper.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Text/BaseTextLayoutMarshaller.h"
#include "Framework/Text/SlateTextRun.h"
#include "Framework/Text/TextLayout.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"
#include "Misc/Base64.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Serialization/MemoryReader.h"
#endif

namespace V3DEditorUI
{
    FText Text(const FString& S) { return FText::FromString(S); }
    FString ValueText(const TSharedPtr<FJsonValue>& V)
    {
        if (!V.IsValid()) return FString();
        if (V->Type == EJson::String) return V->AsString();
        auto Wrapper = MakeShared<FJsonObject>(); Wrapper->SetField(TEXT("v"), V);
        FString S; FJsonSerializer::Serialize(Wrapper, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&S));
        const int32 Colon = S.Find(TEXT(":"));
        return Colon != INDEX_NONE && S.Len() > Colon + 2 ? S.Mid(Colon + 1, S.Len() - Colon - 2) : FString();
    }

    FSlateBrush MakeOutlinedBrush(const FLinearColor& FillColor, const FLinearColor& OutlineColor,
        const float CornerRadius = 5.f, const float OutlineWidth = 2.f)
    {
        FSlateBrush Brush = FSlateColorBrush(FillColor);
        Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
        Brush.OutlineSettings.CornerRadii = FVector4(CornerRadius, CornerRadius, CornerRadius, CornerRadius);
        Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
        Brush.OutlineSettings.Color = FSlateColor(OutlineColor);
        Brush.OutlineSettings.Width = OutlineWidth;
        return Brush;
    }

    FLinearColor CardBorderColor(const bool bDarkMode, const bool bOptional = false)
    {
        if (bDarkMode)
        {
            return bOptional
                ? FLinearColor(0.20f, 0.24f, 0.32f, 1.f)
                : FLinearColor(0.28f, 0.35f, 0.46f, 1.f);
        }
        return bOptional
            ? FLinearColor(0.76f, 0.81f, 0.88f, 1.f)
            : FLinearColor(0.64f, 0.72f, 0.83f, 1.f);
    }

    FLinearColor CardFillColor(const V3DHUDStyle::FAuthoringPalette& Palette, const bool bDarkMode, const int32 RowIndex, const bool bOptional = false)
    {
        if (bOptional)
        {
            return Palette.Background;
        }
        if (bDarkMode)
        {
            return (RowIndex % 2 == 0)
                ? FLinearColor(0.082f, 0.098f, 0.130f, 1.f)
                : FLinearColor(0.112f, 0.132f, 0.172f, 1.f);
        }
        return (RowIndex % 2 == 0)
            ? FLinearColor(0.865f, 0.900f, 0.945f, 1.f)
            : FLinearColor(0.935f, 0.955f, 0.980f, 1.f);
    }
}


/**
 * Slate syntax-highlighting marshaller for JSON documents.
 * Distinguishes keys, string values, numbers, booleans/null, curly braces, square brackets,
 * and punctuation with dedicated high-contrast palettes for both Dark and Light modes.
 */
class FV3DJsonSyntaxHighlighter : public FBaseTextLayoutMarshaller
{
public:
    static TSharedRef<FV3DJsonSyntaxHighlighter> Create(const bool bInDarkMode, const FSlateFontInfo& InFont)
    {
        return MakeShareable(new FV3DJsonSyntaxHighlighter(bInDarkMode, InFont));
    }

    void SetTheme(const bool bInDarkMode, const FSlateFontInfo& InFont)
    {
        const FTextBlockStyle Base = FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText");
        auto MakeStyle = [&Base, &InFont](const FLinearColor& Color)
        {
            FTextBlockStyle Style = Base;
            Style.SetFont(InFont);
            Style.SetColorAndOpacity(FSlateColor(Color));
            return Style;
        };

        if (bInDarkMode)
        {
            NormalStyle      = MakeStyle(FLinearColor(0.88f, 0.91f, 0.96f, 1.f));
            KeyStyle         = MakeStyle(FLinearColor(0.48f, 0.80f, 1.00f, 1.f));
            StringStyle      = MakeStyle(FLinearColor(0.96f, 0.68f, 0.50f, 1.f));
            NumberStyle      = MakeStyle(FLinearColor(0.64f, 0.90f, 0.62f, 1.f));
            KeywordStyle     = MakeStyle(FLinearColor(0.76f, 0.60f, 1.00f, 1.f));
            BraceStyle       = MakeStyle(FLinearColor(1.00f, 0.84f, 0.35f, 1.f));
            BracketStyle     = MakeStyle(FLinearColor(0.38f, 0.88f, 0.82f, 1.f));
            PunctuationStyle = MakeStyle(FLinearColor(0.66f, 0.72f, 0.80f, 1.f));
        }
        else
        {
            NormalStyle      = MakeStyle(FLinearColor(0.08f, 0.11f, 0.16f, 1.f));
            KeyStyle         = MakeStyle(FLinearColor(0.05f, 0.28f, 0.62f, 1.f));
            StringStyle      = MakeStyle(FLinearColor(0.68f, 0.16f, 0.12f, 1.f));
            NumberStyle      = MakeStyle(FLinearColor(0.05f, 0.45f, 0.22f, 1.f));
            KeywordStyle     = MakeStyle(FLinearColor(0.48f, 0.12f, 0.64f, 1.f));
            BraceStyle       = MakeStyle(FLinearColor(0.66f, 0.38f, 0.02f, 1.f));
            BracketStyle     = MakeStyle(FLinearColor(0.02f, 0.46f, 0.50f, 1.f));
            PunctuationStyle = MakeStyle(FLinearColor(0.32f, 0.38f, 0.46f, 1.f));
        }
        MakeDirty();
    }

    virtual void SetText(const FString& SourceString, FTextLayout& TargetTextLayout) override
    {
        TArray<FTextRange> LineRanges;
        FTextRange::CalculateLineRangesFromString(SourceString, LineRanges);

        TArray<FTextLayout::FNewLineData> LinesToAdd;
        LinesToAdd.Reserve(LineRanges.Num());

        for (const FTextRange& LineRange : LineRanges)
        {
            TSharedRef<FString> LineText = MakeShared<FString>(
                SourceString.Mid(LineRange.BeginIndex, LineRange.Len()));
            TArray<TSharedRef<IRun>> Runs;
            TokenizeLine(LineText, Runs);
            if (Runs.IsEmpty())
            {
                Runs.Add(FSlateTextRun::Create(FRunInfo(), LineText, NormalStyle, FTextRange(0, LineText->Len())));
            }
            LinesToAdd.Add(FTextLayout::FNewLineData(MoveTemp(LineText), MoveTemp(Runs)));
        }

        TargetTextLayout.AddLines(LinesToAdd);
    }

    virtual void GetText(FString& TargetString, const FTextLayout& SourceTextLayout) override
    {
        SourceTextLayout.GetAsText(TargetString);
    }

    virtual bool RequiresLiveUpdate() const override
    {
        return true;
    }

private:
    FV3DJsonSyntaxHighlighter(const bool bInDarkMode, const FSlateFontInfo& InFont)
    {
        SetTheme(bInDarkMode, InFont);
    }

    static bool IsIdentifierChar(const TCHAR Ch)
    {
        return FChar::IsAlnum(Ch) || Ch == TEXT('_');
    }

    void TokenizeLine(const TSharedRef<FString>& LineText, TArray<TSharedRef<IRun>>& OutRuns) const
    {
        const FString& Str = *LineText;
        const int32 Len = Str.Len();
        OutRuns.Reserve(FMath::Clamp(Len / 4 + 1, 1, 256));
        int32 Index = 0;

        auto Emit = [&LineText, &OutRuns](const int32 Start, const int32 End, const FTextBlockStyle& Style)
        {
            if (End > Start)
            {
                OutRuns.Add(FSlateTextRun::Create(FRunInfo(), LineText, Style, FTextRange(Start, End)));
            }
        };

        while (Index < Len)
        {
            const TCHAR Ch = Str[Index];

            // Whitespace run
            if (FChar::IsWhitespace(Ch))
            {
                const int32 Start = Index;
                while (Index < Len && FChar::IsWhitespace(Str[Index])) ++Index;
                Emit(Start, Index, NormalStyle);
                continue;
            }

            // String literal (JSON key if followed by ':', otherwise string value)
            if (Ch == TEXT('"'))
            {
                const int32 Start = Index++;
                bool bEscaped = false;
                while (Index < Len)
                {
                    const TCHAR C = Str[Index++];
                    if (bEscaped) { bEscaped = false; continue; }
                    if (C == TEXT('\\')) { bEscaped = true; continue; }
                    if (C == TEXT('"')) break;
                }
                int32 Lookahead = Index;
                while (Lookahead < Len && FChar::IsWhitespace(Str[Lookahead])) ++Lookahead;
                const bool bIsKey = (Lookahead < Len && Str[Lookahead] == TEXT(':'));
                Emit(Start, Index, bIsKey ? KeyStyle : StringStyle);
                continue;
            }

            // Curly braces
            if (Ch == TEXT('{') || Ch == TEXT('}'))
            {
                Emit(Index, Index + 1, BraceStyle);
                ++Index;
                continue;
            }

            // Square brackets
            if (Ch == TEXT('[') || Ch == TEXT(']'))
            {
                Emit(Index, Index + 1, BracketStyle);
                ++Index;
                continue;
            }

            // Punctuation
            if (Ch == TEXT(':') || Ch == TEXT(','))
            {
                Emit(Index, Index + 1, PunctuationStyle);
                ++Index;
                continue;
            }

            // Number literal
            if (FChar::IsDigit(Ch) || (Ch == TEXT('-') && Index + 1 < Len && FChar::IsDigit(Str[Index + 1])))
            {
                const int32 Start = Index++;
                while (Index < Len)
                {
                    const TCHAR C = Str[Index];
                    if (FChar::IsDigit(C) || C == TEXT('.') || C == TEXT('e') || C == TEXT('E')
                        || ((C == TEXT('+') || C == TEXT('-')) && Index > Start
                            && (Str[Index - 1] == TEXT('e') || Str[Index - 1] == TEXT('E'))))
                    {
                        ++Index;
                    }
                    else
                    {
                        break;
                    }
                }
                Emit(Start, Index, NumberStyle);
                continue;
            }

            // Keywords: true, false, null
            auto MatchKeyword = [&Str, Len, Index](const TCHAR* Keyword, const int32 KeywordLen)
            {
                if (Index + KeywordLen > Len) return false;
                if (FCString::Strncmp(&Str[Index], Keyword, KeywordLen) != 0) return false;
                return (Index + KeywordLen == Len) || !IsIdentifierChar(Str[Index + KeywordLen]);
            };
            if (MatchKeyword(TEXT("true"), 4))
            {
                Emit(Index, Index + 4, KeywordStyle);
                Index += 4;
                continue;
            }
            if (MatchKeyword(TEXT("false"), 5))
            {
                Emit(Index, Index + 5, KeywordStyle);
                Index += 5;
                continue;
            }
            if (MatchKeyword(TEXT("null"), 4))
            {
                Emit(Index, Index + 4, KeywordStyle);
                Index += 4;
                continue;
            }

            // Fallback character
            Emit(Index, Index + 1, NormalStyle);
            ++Index;
        }
    }

    FTextBlockStyle NormalStyle;
    FTextBlockStyle KeyStyle;
    FTextBlockStyle StringStyle;
    FTextBlockStyle NumberStyle;
    FTextBlockStyle KeywordStyle;
    FTextBlockStyle BraceStyle;
    FTextBlockStyle BracketStyle;
    FTextBlockStyle PunctuationStyle;
};

/**
 * Slate syntax-highlighting marshaller for V3S (Virtual 3D Script) files.
 * Highlights keywords, event hooks, 3D/math builtins, comments, strings, numbers, and braces.
 */
class FV3DScriptSyntaxHighlighter : public FBaseTextLayoutMarshaller
{
public:
    static TSharedRef<FV3DScriptSyntaxHighlighter> Create(const bool bInDarkMode, const FSlateFontInfo& InFont)
    {
        return MakeShareable(new FV3DScriptSyntaxHighlighter(bInDarkMode, InFont));
    }

    void SetTheme(const bool bInDarkMode, const FSlateFontInfo& InFont)
    {
        const FTextBlockStyle Base = FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText");
        auto MakeStyle = [&Base, &InFont](const FLinearColor& Color)
        {
            FTextBlockStyle Style = Base;
            Style.SetFont(InFont);
            Style.SetColorAndOpacity(FSlateColor(Color));
            return Style;
        };

        if (bInDarkMode)
        {
            NormalStyle  = MakeStyle(FLinearColor(0.88f, 0.91f, 0.96f, 1.f));
            KeywordStyle = MakeStyle(FLinearColor(0.78f, 0.56f, 1.00f, 1.f));
            BuiltinStyle = MakeStyle(FLinearColor(0.40f, 0.84f, 1.00f, 1.f));
            StringStyle  = MakeStyle(FLinearColor(0.96f, 0.68f, 0.50f, 1.f));
            NumberStyle  = MakeStyle(FLinearColor(0.64f, 0.90f, 0.62f, 1.f));
            CommentStyle = MakeStyle(FLinearColor(0.48f, 0.56f, 0.64f, 1.f));
            BraceStyle   = MakeStyle(FLinearColor(1.00f, 0.84f, 0.35f, 1.f));
        }
        else
        {
            NormalStyle  = MakeStyle(FLinearColor(0.08f, 0.11f, 0.16f, 1.f));
            KeywordStyle = MakeStyle(FLinearColor(0.48f, 0.10f, 0.68f, 1.f));
            BuiltinStyle = MakeStyle(FLinearColor(0.04f, 0.32f, 0.68f, 1.f));
            StringStyle  = MakeStyle(FLinearColor(0.68f, 0.16f, 0.12f, 1.f));
            NumberStyle  = MakeStyle(FLinearColor(0.05f, 0.45f, 0.22f, 1.f));
            CommentStyle = MakeStyle(FLinearColor(0.36f, 0.44f, 0.52f, 1.f));
            BraceStyle   = MakeStyle(FLinearColor(0.66f, 0.38f, 0.02f, 1.f));
        }
        MakeDirty();
    }

    virtual void SetText(const FString& SourceString, FTextLayout& TargetTextLayout) override
    {
        TArray<FTextRange> LineRanges;
        FTextRange::CalculateLineRangesFromString(SourceString, LineRanges);
        TArray<FTextLayout::FNewLineData> LinesToAdd;
        LinesToAdd.Reserve(LineRanges.Num());
        for (const FTextRange& LineRange : LineRanges)
        {
            TSharedRef<FString> LineText = MakeShared<FString>(SourceString.Mid(LineRange.BeginIndex, LineRange.Len()));
            TArray<TSharedRef<IRun>> Runs;
            TokenizeLine(LineText, Runs);
            if (Runs.IsEmpty())
            {
                Runs.Add(FSlateTextRun::Create(FRunInfo(), LineText, NormalStyle, FTextRange(0, LineText->Len())));
            }
            LinesToAdd.Add(FTextLayout::FNewLineData(MoveTemp(LineText), MoveTemp(Runs)));
        }
        TargetTextLayout.AddLines(LinesToAdd);
    }

    virtual void GetText(FString& TargetString, const FTextLayout& SourceTextLayout) override
    {
        SourceTextLayout.GetAsText(TargetString);
    }

    virtual bool RequiresLiveUpdate() const override { return true; }

private:
    FV3DScriptSyntaxHighlighter(const bool bInDarkMode, const FSlateFontInfo& InFont)
    {
        SetTheme(bInDarkMode, InFont);
    }

    static bool IsIdentStart(const TCHAR Ch) { return FChar::IsAlpha(Ch) || Ch == TEXT('_'); }
    static bool IsIdentChar(const TCHAR Ch)  { return FChar::IsAlnum(Ch) || Ch == TEXT('_'); }

    static bool IsKeyword(const FString& Tok)
    {
        static const TSet<FString> Keywords = {
            TEXT("model"), TEXT("import"), TEXT("var"), TEXT("let"), TEXT("fn"), TEXT("on"), TEXT("if"), TEXT("else"),
            TEXT("while"), TEXT("for"), TEXT("return"), TEXT("break"), TEXT("continue"),
            TEXT("true"), TEXT("false"), TEXT("null"),
            TEXT("start"), TEXT("tick"), TEXT("interact"), TEXT("enter"), TEXT("exit"), TEXT("event")
        };
        return Keywords.Contains(Tok);
    }

    static bool IsBuiltin(const FString& Tok)
    {
        static const TSet<FString> Builtins = {
            TEXT("find"), TEXT("vec3"), TEXT("abs"), TEXT("min"), TEXT("max"), TEXT("clamp"), TEXT("lerp"),
            TEXT("sin"), TEXT("cos"), TEXT("tan"), TEXT("asin"), TEXT("acos"), TEXT("atan2"),
            TEXT("sqrt"), TEXT("pow"), TEXT("floor"), TEXT("ceil"), TEXT("round"), TEXT("sign"),
            TEXT("rad"), TEXT("deg"), TEXT("random"), TEXT("random_range"), TEXT("smoothstep"),
            TEXT("dot"), TEXT("cross"), TEXT("length"), TEXT("distance"), TEXT("normalize"),
            TEXT("reflect"), TEXT("angle"), TEXT("look_at"), TEXT("distance_to"),
            TEXT("axis_dist"), TEXT("in_axis_range"),
            TEXT("str"), TEXT("str_len"), TEXT("str_contains"),
            TEXT("is_key_down"), TEXT("is_key_pressed"),
            TEXT("get_player_pos"), TEXT("get_player_rot"), TEXT("get_player_forward"), TEXT("get_player_velocity"),
            TEXT("set_player_pos"), TEXT("set_player_rot"), TEXT("add_player_impulse"),
            TEXT("raycast"), TEXT("raycast_point"), TEXT("raycast_normal"), TEXT("raycast_dist"), TEXT("raycast_model"),
            TEXT("get_pos"), TEXT("get_rot"), TEXT("get_scale"), TEXT("get_forward"),
            TEXT("exists"), TEXT("get_time"),
            TEXT("set_pos"), TEXT("move"), TEXT("set_rot"), TEXT("rotate"), TEXT("set_scale"),
            TEXT("spawn"), TEXT("destroy"), TEXT("set_visible"), TEXT("set_collision"),
            TEXT("set_physics"), TEXT("set_velocity"), TEXT("get_velocity"),
            TEXT("set_material"), TEXT("set_material_scalar"), TEXT("set_material_color"),
            TEXT("play_anim"), TEXT("stop_anim"), TEXT("set_anim_rate"),
            TEXT("play_sound"), TEXT("play_sound_2d"), TEXT("add_impulse"), TEXT("emit_event"), TEXT("log"),
            TEXT("set_state"), TEXT("get_state_num"), TEXT("get_state_str"), TEXT("get_state_bool"),
            TEXT("has_state"), TEXT("clear_state"),
            TEXT("after"), TEXT("every"), TEXT("cancel_timer"),
            TEXT("show_message"), TEXT("set_hud_text"), TEXT("clear_hud_text"), TEXT("set_hud_bar"),
            TEXT("set_time_of_day"), TEXT("get_time_of_day"), TEXT("set_weather"), TEXT("set_time_scale")
        };
        return Builtins.Contains(Tok);
    }

    void TokenizeLine(const TSharedRef<FString>& LineText, TArray<TSharedRef<IRun>>& OutRuns) const
    {
        const FString& Str = *LineText;
        const int32 Len = Str.Len();
        int32 Index = 0;

        auto Emit = [&LineText, &OutRuns](const int32 Start, const int32 End, const FTextBlockStyle& Style)
        {
            if (End > Start)
            {
                OutRuns.Add(FSlateTextRun::Create(FRunInfo(), LineText, Style, FTextRange(Start, End)));
            }
        };

        while (Index < Len)
        {
            const TCHAR Ch = Str[Index];
            if (Ch == TEXT('/') && Index + 1 < Len && Str[Index + 1] == TEXT('/'))
            {
                Emit(Index, Len, CommentStyle);
                break;
            }
            if (FChar::IsWhitespace(Ch))
            {
                const int32 Start = Index;
                while (Index < Len && FChar::IsWhitespace(Str[Index])) ++Index;
                Emit(Start, Index, NormalStyle);
                continue;
            }
            if (Ch == TEXT('"'))
            {
                const int32 Start = Index++;
                bool bEscaped = false;
                while (Index < Len)
                {
                    const TCHAR C = Str[Index++];
                    if (bEscaped) { bEscaped = false; continue; }
                    if (C == TEXT('\\')) { bEscaped = true; continue; }
                    if (C == TEXT('"')) break;
                }
                Emit(Start, Index, StringStyle);
                continue;
            }
            if (FChar::IsDigit(Ch))
            {
                const int32 Start = Index++;
                while (Index < Len && (FChar::IsDigit(Str[Index]) || Str[Index] == TEXT('.'))) ++Index;
                Emit(Start, Index, NumberStyle);
                continue;
            }
            if (IsIdentStart(Ch))
            {
                const int32 Start = Index++;
                while (Index < Len && IsIdentChar(Str[Index])) ++Index;
                const FString Tok = Str.Mid(Start, Index - Start);
                Emit(Start, Index, IsKeyword(Tok) ? KeywordStyle : (IsBuiltin(Tok) ? BuiltinStyle : NormalStyle));
                continue;
            }
            if (Ch == TEXT('{') || Ch == TEXT('}') || Ch == TEXT('(') || Ch == TEXT(')'))
            {
                Emit(Index, Index + 1, BraceStyle);
                ++Index;
                continue;
            }
            Emit(Index, Index + 1, NormalStyle);
            ++Index;
        }
    }

    FTextBlockStyle NormalStyle;
    FTextBlockStyle KeywordStyle;
    FTextBlockStyle BuiltinStyle;
    FTextBlockStyle StringStyle;
    FTextBlockStyle NumberStyle;
    FTextBlockStyle CommentStyle;
    FTextBlockStyle BraceStyle;
};

struct FV3DFileBrowserEntry
{
    FString DisplayName;
    FString FullPath;
    int64 FileSizeBytes = 0;
    bool bIsDirectory = false;
};

namespace V3DFileBrowserUtils
{
    FString GetUserHomeDir()
    {
#if PLATFORM_WINDOWS
        FString Home = FPlatformMisc::GetEnvironmentVariable(TEXT("USERPROFILE"));
#else
        FString Home = FPlatformMisc::GetEnvironmentVariable(TEXT("HOME"));
#endif
        Home.TrimStartAndEndInline();
        if (!Home.IsEmpty() && IFileManager::Get().DirectoryExists(*Home))
        {
            FPaths::NormalizeDirectoryName(Home);
            return Home;
        }
        FString Fallback = FPlatformProcess::UserDir();
        FPaths::NormalizeDirectoryName(Fallback);
        return Fallback;
    }

    void ScanDirectory(const FString& Directory, const TAtomic<bool>& Cancelled,
        TArray<TSharedPtr<FV3DFileBrowserEntry>>& Entries)
    {
        IFileManager& Files = IFileManager::Get();
        const FString Wildcard = FPaths::Combine(Directory, TEXT("*"));
        // Keep directories before models, with case-insensitive ordering within each group.
        for (const bool bDirectories : {true, false})
        {
            if (Cancelled.Load()) return;
            TArray<FString> Names;
            Files.FindFiles(Names, *Wildcard, !bDirectories, bDirectories);
            if (Cancelled.Load()) return;
            Names.RemoveAllSwap([bDirectories](const FString& Name)
            {
                return Name.StartsWith(TEXT(".")) || (!bDirectories && !V3DSourceModelImport::IsModelSource(Name));
            }, EAllowShrinking::No);
            Names.Sort([](const FString& A, const FString& B)
            {
                return A.Compare(B, ESearchCase::IgnoreCase) < 0;
            });
            for (FString& Name : Names)
            {
                if (Cancelled.Load()) return;
                auto Entry = MakeShared<FV3DFileBrowserEntry>();
                Entry->FullPath = FPaths::Combine(Directory, Name);
                Entry->DisplayName = MoveTemp(Name);
                Entry->bIsDirectory = bDirectories;
                if (!bDirectories) Entry->FileSizeBytes = Files.FileSize(*Entry->FullPath);
                Entries.Add(MoveTemp(Entry));
            }
        }
    }

    FString FormatFileSize(const int64 Bytes)
    {
        if (Bytes < 0) return TEXT("");
        if (Bytes < 1024) return FString::Printf(TEXT("%lld B"), Bytes);
        if (Bytes < 1024ll * 1024ll) return FString::Printf(TEXT("%.1f KB"), Bytes / 1024.0);
        return FString::Printf(TEXT("%.2f MB"), Bytes / (1024.0 * 1024.0));
    }
}

UProjectEditorWidget::UProjectEditorWidget(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    FontObject = V3DHUDStyle::FindFontForConstructor();
    ApplyEditorTheme();
}

V3DHUDStyle::FAuthoringPalette UProjectEditorWidget::GetThemePalette() const
{
    return V3DHUDStyle::GetAuthoringPalette(bDarkMode);
}

void UProjectEditorWidget::ApplyEditorTheme()
{
    if (!IsValid(FontObject))
    {
        FontObject = V3DHUDStyle::FindFontRuntime();
    }
    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();

    EditorTextStyle = FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText");
    V3DHUDStyle::ApplyFont(EditorTextStyle.Font, FontObject, 16, 0);
    EditorTextStyle.ColorAndOpacity = FSlateColor(Palette.Text);

    TitleFont = EditorTextStyle.Font;
    V3DHUDStyle::ApplyFont(TitleFont, FontObject, 36, 0);

    EditorPanelBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(8.f, 8.f, 8.f, 8.f), FLinearColor::Transparent, 0.f);
    EditorCardOuterBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(8.f, 8.f, 8.f, 8.f), FLinearColor::Transparent, 0.f);
    EditorCardInnerBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(7.f, 7.f, 7.f, 7.f), FLinearColor::Transparent, 0.f);
    EditorSwatchOuterBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(4.f, 4.f, 4.f, 4.f), FLinearColor::Transparent, 0.f);
    EditorSwatchInnerBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(3.f, 3.f, 3.f, 3.f), FLinearColor::Transparent, 0.f);

    EditorScrollBarStyle = FCoreStyle::Get().GetWidgetStyle<FScrollBarStyle>("ScrollBar");
    EditorScrollBarStyle.NormalThumbImage = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor(0.40f, 0.50f, 0.66f, 0.80f), FVector4(5.f, 5.f, 5.f, 5.f));
    EditorScrollBarStyle.HoveredThumbImage = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor(0.28f, 0.52f, 0.88f, 0.95f), FVector4(5.f, 5.f, 5.f, 5.f));
    EditorScrollBarStyle.DraggedThumbImage = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor(0.16f, 0.44f, 0.86f, 1.00f), FVector4(5.f, 5.f, 5.f, 5.f));
    EditorScrollBarStyle.VerticalBackgroundImage = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor(0.15f, 0.18f, 0.24f, 0.18f), FVector4(4.f, 4.f, 4.f, 4.f));
    EditorScrollBarStyle.HorizontalBackgroundImage = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor(0.15f, 0.18f, 0.24f, 0.18f), FVector4(4.f, 4.f, 4.f, 4.f));
    EditorScrollBarStyle.Thickness = 12.0f;

    EditorButtonStyle = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("Button");
    EditorButtonStyle.Normal = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Button, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorButtonStyle.Hovered = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Hover, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorButtonStyle.Pressed = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Pressed, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorButtonStyle.Disabled = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Panel, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorButtonStyle.NormalPadding = EditorButtonStyle.PressedPadding = FMargin(0);
    EditorButtonStyle.NormalForeground = EditorButtonStyle.HoveredForeground =
        EditorButtonStyle.PressedForeground = FSlateColor(Palette.Text);

    const FLinearColor FocusOutlineColor = bDarkMode
        ? FLinearColor(0.35f, 0.56f, 0.85f, 1.f)
        : FLinearColor(0.24f, 0.48f, 0.80f, 1.f);
    EditorInputStyle = FCoreStyle::Get().GetWidgetStyle<FEditableTextBoxStyle>("NormalEditableTextBox");
    EditorInputStyle.TextStyle = EditorTextStyle;
    EditorInputStyle.BackgroundImageNormal = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Input, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorInputStyle.BackgroundImageHovered = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Hover, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorInputStyle.BackgroundImageFocused = V3DEditorUI::MakeOutlinedBrush(Palette.Input, FocusOutlineColor, 6.f, 1.5f);
    EditorInputStyle.BackgroundImageReadOnly = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Background, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorInputStyle.ForegroundColor = EditorInputStyle.FocusedForegroundColor = FSlateColor(Palette.Text);
    EditorInputStyle.Padding = FMargin(10, 7);

    EditorComboStyle = FCoreStyle::Get().GetWidgetStyle<FComboBoxStyle>("ComboBox");
    EditorComboStyle.ComboButtonStyle.ButtonStyle = EditorButtonStyle;
    EditorComboStyle.ComboButtonStyle.DownArrowImage.TintColor = FSlateColor(Palette.Text);
    EditorComboStyle.ComboButtonStyle.MenuBorderBrush = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Panel, FVector4(8.f, 8.f, 8.f, 8.f));

    EditorRowStyle = FCoreStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row");
    V3DHUDStyle::ApplyAuthoringRows(EditorRowStyle, bDarkMode);
    EditorListStyle.BackgroundBrush = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Input, FVector4(6.f, 6.f, 6.f, 6.f));

    const FLinearColor UncheckedBorder = bDarkMode
        ? FLinearColor(0.42f, 0.48f, 0.60f, 1.f)
        : FLinearColor(0.45f, 0.54f, 0.66f, 1.f);
    const FLinearColor CheckedFill = bDarkMode
        ? FLinearColor(0.16f, 0.46f, 0.84f, 1.f)
        : FLinearColor(0.14f, 0.44f, 0.82f, 1.f);
    const FLinearColor CheckedHover = bDarkMode
        ? FLinearColor(0.24f, 0.56f, 0.94f, 1.f)
        : FLinearColor(0.22f, 0.53f, 0.92f, 1.f);
    const FLinearColor CheckedPressed = bDarkMode
        ? FLinearColor(0.11f, 0.35f, 0.68f, 1.f)
        : FLinearColor(0.10f, 0.34f, 0.66f, 1.f);
    const FLinearColor CheckedBorder = bDarkMode
        ? FLinearColor(0.55f, 0.80f, 1.0f, 1.f)
        : FLinearColor(0.08f, 0.28f, 0.58f, 1.f);
    const FLinearColor CheckedText(0.98f, 0.99f, 1.0f, 1.f);

    EditorCheckStyle = FCoreStyle::Get().GetWidgetStyle<FCheckBoxStyle>("Checkbox");
    EditorCheckStyle.CheckBoxType = ESlateCheckBoxType::ToggleButton;
    EditorCheckStyle.UncheckedImage = V3DEditorUI::MakeOutlinedBrush(Palette.Input, UncheckedBorder, 6.f, 2.f);
    EditorCheckStyle.UncheckedHoveredImage = V3DEditorUI::MakeOutlinedBrush(Palette.Hover, CheckedBorder, 6.f, 2.f);
    EditorCheckStyle.UncheckedPressedImage = V3DEditorUI::MakeOutlinedBrush(Palette.Pressed, CheckedBorder, 6.f, 2.f);
    EditorCheckStyle.CheckedImage = V3DEditorUI::MakeOutlinedBrush(CheckedFill, CheckedBorder, 6.f, 2.f);
    EditorCheckStyle.CheckedHoveredImage = V3DEditorUI::MakeOutlinedBrush(CheckedHover, CheckedBorder, 6.f, 2.f);
    EditorCheckStyle.CheckedPressedImage = V3DEditorUI::MakeOutlinedBrush(CheckedPressed, CheckedBorder, 6.f, 2.f);
    EditorCheckStyle.UndeterminedImage = V3DEditorUI::MakeOutlinedBrush(Palette.Panel, UncheckedBorder, 6.f, 2.f);
    EditorCheckStyle.UndeterminedHoveredImage = V3DEditorUI::MakeOutlinedBrush(Palette.Hover, CheckedBorder, 6.f, 2.f);
    EditorCheckStyle.UndeterminedPressedImage = V3DEditorUI::MakeOutlinedBrush(Palette.Pressed, CheckedBorder, 6.f, 2.f);
    EditorCheckStyle.Padding = FMargin(10.f, 6.f);
    EditorCheckStyle.ForegroundColor = FSlateColor(Palette.Muted);
    EditorCheckStyle.HoveredForeground = FSlateColor(Palette.Text);
    EditorCheckStyle.PressedForeground = FSlateColor(Palette.Text);
    EditorCheckStyle.CheckedForeground = EditorCheckStyle.CheckedHoveredForeground =
        EditorCheckStyle.CheckedPressedForeground = FSlateColor(CheckedText);

    if (!JsonHighlighter.IsValid())
    {
        JsonHighlighter = FV3DJsonSyntaxHighlighter::Create(bDarkMode, EditorTextStyle.Font);
    }
    else
    {
        JsonHighlighter->SetTheme(bDarkMode, EditorTextStyle.Font);
    }
    if (!V3SHighlighter.IsValid())
    {
        V3SHighlighter = FV3DScriptSyntaxHighlighter::Create(bDarkMode, EditorTextStyle.Font);
    }
    else
    {
        V3SHighlighter->SetTheme(bDarkMode, EditorTextStyle.Font);
    }
    if (Raw.IsValid())
    {
        Raw->SetTextStyle(&EditorTextStyle);
        TGuardValue<bool> Guard(bSettingRaw, true);
        Raw->SetText(V3DEditorUI::Text(RawDraft));
    }
    if (List.IsValid())
    {
        List->RequestListRefresh();
    }
    if (BrowserListView.IsValid())
    {
        BrowserListView->RequestListRefresh();
    }
}

TSharedRef<SWidget> UProjectEditorWidget::MakeEditorButton(const TCHAR* Label, TFunction<void()> Action)
{
    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    return SNew(SButton).ButtonStyle(&EditorButtonStyle).ContentPadding(FMargin(14, 9))
        .OnClicked_Lambda([WeakSelf, Action = MoveTemp(Action)]()
        {
            if (WeakSelf.IsValid() && Action) Action();
            return FReply::Handled();
        })
        [SNew(STextBlock).TextStyle(&EditorTextStyle).Text(FText::FromString(Label))];
}

TSharedRef<SWidget> UProjectEditorWidget::RebuildWidget()
{
    using namespace V3DEditorUI;
    SetIsFocusable(true);
    if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(this))
    {
        if (const UGameSettings* Settings = Manager->GetGameSettings())
        {
            bDarkMode = Settings->bEditorDarkMode;
        }
    }
    ApplyEditorTheme();

    auto Toolbar = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8, 8));
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Save"), [this] { SaveAll(false); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Save + Build"), [this] { SaveAll(true); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Undo"), [this]
    {
        if (!ApplyRaw() || !Current || Current->Undo.IsEmpty()) return;
        const FString Prev = Current->Undo.Pop();
        if (Current->bIsV3SScript)
        {
            Current->TextContent = Prev;
            Changed();
            return;
        }
        const auto Parsed = FSafeFileIO::ParseJsonText(Prev, TEXT("Undo"));
        if (Parsed.IsSuccess()) { Current->Json = Parsed.JsonObject; Changed(); }
    })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Apply JSON"), [this] { ApplyRaw(); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Reload file (discard)"), [this]
    {
        if (bBusy || !Current) return;
        Remember(); bBusy = true;
        const uint64 Token = RequestGeneration; const FString Path = Current->Path;
        TWeakObjectPtr<UProjectEditorWidget> Weak(this);
        const bool Queued = FSafeFileIO::RunTrackedWorker([Weak, Token, Path]
        {
            FSafeJsonLimits Limits; Limits.MaxFileBytes = 16ll * 1024 * 1024;
            Limits.MaxDepth = 32;
            const auto Bytes = FSafeFileIO::LoadBinaryBlocking(Path, Limits.MaxFileBytes);
            const bool Read = Bytes.IsSuccess();
            FString TextOnDisk;
            if (Read && !Bytes.Data.IsEmpty()) FFileHelper::BufferToString(TextOnDisk, Bytes.Data.GetData(), Bytes.Data.Num());
            auto Loaded = FSafeFileIO::ParseJsonText(TextOnDisk, Path, Limits);
            FSafeFileIO::DispatchTrackedGameThread([Weak, Token, Path, Loaded = MoveTemp(Loaded), Read, TextOnDisk = MoveTemp(TextOnDisk)]() mutable
            {
                auto* Self = Weak.Get(); if (!Self || Self->RequestGeneration != Token) return;
                Self->bBusy = false;
                const auto Doc = Self->Current;
                if (!Doc || Doc->Path != Path) return;
                if (Read)
                {
                    Doc->DiskText = MoveTemp(TextOnDisk);
                    if (Doc->bIsV3SScript)
                    {
                        Doc->TextContent = Doc->DiskText;
                        Doc->bDirty = Doc->bNewFile = false;
                        Self->InvalidatePreview(); Self->bRawDirty = false; Self->RefreshForm();
                        Self->Message = TEXT("Reloaded V3S script from disk.");
                    }
                    else
                    {
                        Doc->Json = Loaded.JsonObject; Doc->bDirty = Doc->bNewFile = false;
                        Self->InvalidatePreview(); Self->bRawDirty = false; Self->RefreshForm();
                        Self->Message = Loaded.IsSuccess()
                            ? TEXT("Reloaded from disk. Undo can restore the previous in-memory version.") : Loaded.Error;
                    }
                }
                else Self->Message = TEXT("Reload failed. Unsaved changes were retained.");
            });
        });
        if (!Queued) { bBusy = false; Message = TEXT("Reload queue unavailable."); }
    })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Refresh"), [this] { RefreshProjectDocuments(); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Import 3D Asset"), [this] { OpenFileBrowser(); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("+ New V3S"), [this] { CreateNewV3SScript(); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Back"), [this] { RequestBack(); })];

    auto Left = SNew(SVerticalBox);
    Left->AddSlot().AutoHeight().Padding(0,0,0,12)[SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(TEXT("Resources / Scripts")))];
    Left->AddSlot().AutoHeight().Padding(0,0,0,12)[SNew(SEditableTextBox).Style(&EditorInputStyle).HintText(Text(TEXT("Filter resources / scripts")))
        .OnTextChanged_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](const FText& T) { if (auto* Self = WeakThis.Get()) { Self->Filter = T.ToString(); Self->RefreshFiles(); } })];
    Left->AddSlot().FillHeight(1)[SAssignNew(List, SListView<TSharedPtr<FV3DEditorDocument>>)
        .ListViewStyle(&EditorListStyle).ListItemsSource(&VisibleDocuments).SelectionMode(ESelectionMode::Single)
        .OnGenerateRow_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](TSharedPtr<FV3DEditorDocument> Doc, const TSharedRef<STableViewBase>& Owner)
        {
            const auto* Self = WeakThis.Get();
            if (!Self) return SNew(STableRow<TSharedPtr<FV3DEditorDocument>>, Owner);
            return SNew(STableRow<TSharedPtr<FV3DEditorDocument>>, Owner).Style(&Self->EditorRowStyle)
                [SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text_Lambda([Doc] { return Doc.IsValid() ? Text((Doc->bDirty ? TEXT("* ") : TEXT("")) + Doc->Label) : FText::GetEmpty(); }).Margin(FMargin(4,6))];
        })
        .OnSelectionChanged_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](TSharedPtr<FV3DEditorDocument> Doc, ESelectInfo::Type Info)
        {
            auto* Self = WeakThis.Get();
            if (!Self || Self->bBusy || !Doc || Doc == Self->Current || Info == ESelectInfo::Direct) return;
            if (!Self->ApplyRaw()) { if (Self->List) Self->List->SetSelection(Self->Current, ESelectInfo::Direct); return; }
            Self->InvalidatePreview(); Self->Current = Doc; Self->bRawDirty = false; Self->RefreshForm();
        })];
    auto Right = SNew(SVerticalBox);
    TWeakObjectPtr<UProjectEditorWidget> WeakPreviewSelf(this);
    Right->AddSlot().AutoHeight().Padding(0,0,0,6)
    [
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1).Padding(0,0,6,0)[MakeEditorButton(TEXT("Preview model + overlays"), [WeakPreviewSelf] { if (auto* Self = WeakPreviewSelf.Get()) Self->StartPreview(); })]
        + SHorizontalBox::Slot().AutoWidth()[MakeEditorButton(TEXT("Reset View"), [WeakPreviewSelf] { if (auto* Self = WeakPreviewSelf.Get(); Self && Self->Preview) Self->Preview->ResetCamera(); })]
    ];
    Right->AddSlot().AutoHeight()[SNew(SBorder).BorderImage(&EditorPanelBrush)
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Panel) : FSlateColor::UseForeground(); }).Padding(8)
        [SNew(SBox).HeightOverride(320)[SAssignNew(Preview, SV3DModelPreview)]]];
    Right->AddSlot().AutoHeight().Padding(0, 6, 0, 2)
    [
        SNew(SBorder)
        .BorderImage(&EditorPanelBrush)
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Panel) : FSlateColor::UseForeground(); })
        .Padding(6)
        .Visibility_Lambda([WeakPreviewSelf]()
        {
            const auto* Self = WeakPreviewSelf.Get();
            return (Self && Self->Preview && Self->Preview->HasAnimations()) ? EVisibility::Visible : EVisibility::Collapsed;
        })
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)
            [
                SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true)
                .Text_Lambda([WeakPreviewSelf]()
                {
                    const auto* Self = WeakPreviewSelf.Get();
                    if (!Self || !Self->Preview || !Self->Preview->HasAnimations()) return FText::GetEmpty();
                    return V3DEditorUI::Text(FString::Printf(TEXT("Animation [%d/%d]: %s (%.1fx)"),
                        Self->Preview->GetActiveAnimationIndex() + 1,
                        Self->Preview->GetAnimationCount(),
                        *Self->Preview->GetActiveAnimationName(),
                        Self->Preview->GetAnimationPlayRate()));
                })
            ]
            + SVerticalBox::Slot().AutoHeight()
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
                [
                    SNew(SButton).ButtonStyle(&EditorButtonStyle).ContentPadding(FMargin(10, 5))
                    .OnClicked_Lambda([WeakPreviewSelf]()
                    {
                        if (auto* Self = WeakPreviewSelf.Get(); Self && Self->Preview) Self->Preview->ToggleAnimationPlaying();
                        return FReply::Handled();
                    })
                    [
                        SNew(STextBlock).TextStyle(&EditorTextStyle)
                        .Text_Lambda([WeakPreviewSelf]()
                        {
                            const auto* Self = WeakPreviewSelf.Get();
                            return V3DEditorUI::Text((Self && Self->Preview && Self->Preview->IsAnimationPlaying()) ? TEXT("Pause") : TEXT("Play"));
                        })
                    ]
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
                [
                    MakeEditorButton(TEXT("Prev"), [WeakPreviewSelf]()
                    {
                        if (auto* Self = WeakPreviewSelf.Get(); Self && Self->Preview) Self->Preview->StepAnimation(-1);
                    })
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
                [
                    MakeEditorButton(TEXT("Next"), [WeakPreviewSelf]()
                    {
                        if (auto* Self = WeakPreviewSelf.Get(); Self && Self->Preview) Self->Preview->StepAnimation(1);
                    })
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)
                [
                    MakeEditorButton(TEXT("Speed"), [WeakPreviewSelf]()
                    {
                        if (auto* Self = WeakPreviewSelf.Get(); Self && Self->Preview)
                        {
                            const float Cur = Self->Preview->GetAnimationPlayRate();
                            const float Next = (Cur < 0.75f) ? 1.0f : ((Cur < 1.5f) ? 2.0f : 0.5f);
                            Self->Preview->SetAnimationPlayRate(Next);
                        }
                    })
                ]
                + SHorizontalBox::Slot().AutoWidth()
                [
                    SNew(SButton).ButtonStyle(&EditorButtonStyle).ContentPadding(FMargin(10, 5))
                    .OnClicked_Lambda([WeakPreviewSelf]()
                    {
                        if (auto* Self = WeakPreviewSelf.Get(); Self && Self->Preview)
                        {
                            Self->Preview->SetShowSkeleton(!Self->Preview->IsShowingSkeleton());
                        }
                        return FReply::Handled();
                    })
                    [
                        SNew(STextBlock).TextStyle(&EditorTextStyle)
                        .Text_Lambda([WeakPreviewSelf]()
                        {
                            const auto* Self = WeakPreviewSelf.Get();
                            return V3DEditorUI::Text((Self && Self->Preview && Self->Preview->IsShowingSkeleton()) ? TEXT("Bones: ON") : TEXT("Bones: OFF"));
                        })
                    ]
                ]
            ]
        ]
    ];
    Right->AddSlot().AutoHeight().Padding(2,4,2,4)
    [
        SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true)
        .ColorAndOpacity_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Muted) : FSlateColor::UseForeground(); })
        .Text(Text(TEXT("LMB: Orbit · RMB: Pan · Wheel: Zoom · Double-Click: Reset  |  Green: Collider · Gold: Light · Orange/Pink: Hand/Grip · Red: Muzzle")))
    ];
    Right->AddSlot().AutoHeight().Padding(0,8)[SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true).Text(Text(TEXT("JSON / advanced edit · Apply JSON to update fields")))];
    Right->AddSlot().FillHeight(1)[SAssignNew(Raw, SMultiLineEditableTextBox).Style(&EditorInputStyle).Font(EditorTextStyle.Font).Marshaller(JsonHighlighter).AutoWrapText(false)
        .OnTextChanged_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](const FText& Value)
        { if (auto* Self = WeakThis.Get(); Self && !Self->bSettingRaw) { Self->bRawDirty = true; Self->RawDraft = Value.ToString(); } })];
    auto Body = SNew(SSplitter)
        + SSplitter::Slot().Value(.2f)[Left]
        + SSplitter::Slot().Value(.45f)[SAssignNew(FormScrollBox, SScrollBox).ScrollBarStyle(&EditorScrollBarStyle).ScrollBarVisibility(EVisibility::Visible).ScrollBarAlwaysVisible(true).ScrollBarThickness(FVector2D(12.0f, 12.0f)).AllowOverscroll(EAllowOverscroll::No) + SScrollBox::Slot().Padding(8, 0)[SAssignNew(Form, SVerticalBox)]]
        + SSplitter::Slot().Value(.35f)[Right];
    auto Root = SNew(SBorder).Padding(32).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Background) : FSlateColor::UseForeground(); })
        [SNew(SVerticalBox)
            + SVerticalBox::Slot().AutoHeight().Padding(0,0,0,20)
                [SNew(STextBlock).TextStyle(&EditorTextStyle).Font(TitleFont).AutoWrapText(true)
                    .Text_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? Text(TEXT("Editor / ") + Self->Project) : FText::GetEmpty(); })]
            + SVerticalBox::Slot().AutoHeight()[SNew(SBox).IsEnabled_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self && !Self->bBusy && !Self->bFormRefreshPending; })[Toolbar]]
            + SVerticalBox::Slot().AutoHeight().Padding(0,12)
                [SNew(SBorder).Padding(12).BorderImage(&EditorPanelBrush)
                    .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Panel) : FSlateColor::UseForeground(); })
                    [SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true)
                        .ColorAndOpacity_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)]
                        {
                            const auto* Self = WeakThis.Get();
                            if (!Self) return FSlateColor::UseForeground();
                            const bool bIsError = Self->Message.Contains(TEXT("failed"), ESearchCase::IgnoreCase)
                                || Self->Message.Contains(TEXT("error"), ESearchCase::IgnoreCase)
                                || Self->Message.Contains(TEXT("invalid"), ESearchCase::IgnoreCase)
                                || Self->Message.Contains(TEXT("cannot"), ESearchCase::IgnoreCase)
                                || Self->Message.Contains(TEXT("missing"), ESearchCase::IgnoreCase)
                                || Self->Message.Contains(TEXT("rejected"), ESearchCase::IgnoreCase)
                                || Self->Message.Contains(TEXT("unbalanced"), ESearchCase::IgnoreCase);
                            return bIsError
                                ? FSlateColor(FLinearColor(1.0f, 0.32f, 0.32f, 1.0f))
                                : FSlateColor(Self->GetThemePalette().Text);
                        })
                        .Text_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? Text(Self->Message) : FText::GetEmpty(); })]]
            + SVerticalBox::Slot().FillHeight(1)[SNew(SBox).IsEnabled_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self && !Self->bBusy && !Self->bFormRefreshPending; })[Body]]];
    RefreshFiles();
    RefreshForm();
    if (List && Current) List->SetSelection(Current, ESelectInfo::Direct);
    auto Choices = SNew(SHorizontalBox);
    Choices->AddSlot().AutoWidth().Padding(6)[MakeEditorButton(TEXT("Save"), [this] { bConfirmBack = false; SaveAll(false, true); })];
    Choices->AddSlot().AutoWidth().Padding(6)[MakeEditorButton(TEXT("Discard"), [this] { bConfirmBack = false; Close(); })];
    Choices->AddSlot().AutoWidth().Padding(6)[MakeEditorButton(TEXT("Cancel"), [this] { bConfirmBack = false; })];
    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    auto QuickBar = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8, 6));
    QuickBar->AddSlot()[MakeEditorButton(TEXT("Up (..)"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->NavigateFileBrowserUp(); })];
    QuickBar->AddSlot()[MakeEditorButton(TEXT("Home"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->NavigateFileBrowser(V3DFileBrowserUtils::GetUserHomeDir()); })];
    QuickBar->AddSlot()[MakeEditorButton(TEXT("Desktop"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->NavigateFileBrowser(FPaths::Combine(V3DFileBrowserUtils::GetUserHomeDir(), TEXT("Desktop"))); })];
    QuickBar->AddSlot()[MakeEditorButton(TEXT("Documents"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->NavigateFileBrowser(FPaths::Combine(V3DFileBrowserUtils::GetUserHomeDir(), TEXT("Documents"))); })];
    QuickBar->AddSlot()[MakeEditorButton(TEXT("Downloads"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->NavigateFileBrowser(FPaths::Combine(V3DFileBrowserUtils::GetUserHomeDir(), TEXT("Downloads"))); })];
    QuickBar->AddSlot()[MakeEditorButton(TEXT("Project"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->NavigateFileBrowser(V3DSimulatorProjectWorkspace::ProjectRoot(S->Project)); })];

    auto BrowserModal = SNew(SBorder)
        .Visibility_Lambda([WeakSelf] { auto* S = WeakSelf.Get(); return (S && S->bShowFileBrowser) ? EVisibility::Visible : EVisibility::Collapsed; })
        .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().ModalScrim) : FSlateColor::UseForeground(); })
        .HAlign(HAlign_Center).VAlign(VAlign_Center)
        [SNew(SBox).WidthOverride(940.f).HeightOverride(660.f)
            [SNew(SBorder).Padding(24).BorderImage(&EditorPanelBrush)
                .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Background) : FSlateColor::UseForeground(); })
                [SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 12)
                        [SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
                                [SNew(STextBlock).TextStyle(&EditorTextStyle).Font(TitleFont)
                                    .Text(Text(TEXT("Import 3D Assets (.glb, .gltf, .fbx, .obj, .stl)")))]
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                                [MakeEditorButton(TEXT("Close"), [this] { CloseFileBrowser(); })]]
                    + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 10)[QuickBar]
                    + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 10)
                        [SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 8, 0)
                                [SAssignNew(BrowserPathBox, SEditableTextBox)
                                    .Style(&EditorInputStyle)
                                    .HintText(Text(TEXT("Directory path...")))
                                    .OnTextCommitted_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](const FText& NewPath, ETextCommit::Type CommitType)
                                    {
                                        if (auto* Self = WeakThis.Get(); Self && CommitType == ETextCommit::OnEnter)
                                        {
                                            Self->NavigateFileBrowser(NewPath.ToString().TrimStartAndEnd());
                                        }
                                    })]
                            + SHorizontalBox::Slot().AutoWidth()
                                [MakeEditorButton(TEXT("Go"), [this]
                                {
                                    if (BrowserPathBox.IsValid())
                                    {
                                        NavigateFileBrowser(BrowserPathBox->GetText().ToString().TrimStartAndEnd());
                                    }
                                })]]
                    + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 10)
                        [SAssignNew(BrowserFilterBox, SEditableTextBox)
                            .Style(&EditorInputStyle)
                            .HintText(Text(TEXT("Filter folders / 3D assets in this directory...")))
                            .OnTextChanged_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](const FText& Val)
                            {
                                if (auto* Self = WeakThis.Get())
                                {
                                    Self->BrowserFilter = Val.ToString();
                                    Self->RefreshFileBrowserEntries();
                                }
                            })]
                    + SVerticalBox::Slot().FillHeight(1).Padding(0, 0, 0, 12)
                        [SNew(SBorder).Padding(4).BorderImage(&EditorPanelBrush)
                            .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Panel) : FSlateColor::UseForeground(); })
                            [SAssignNew(BrowserListView, SListView<TSharedPtr<FV3DFileBrowserEntry>>)
                                .ListViewStyle(&EditorListStyle)
                                .ListItemsSource(&BrowserEntries)
                                .SelectionMode(ESelectionMode::None)
                                .OnGenerateRow_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](TSharedPtr<FV3DFileBrowserEntry> Entry, const TSharedRef<STableViewBase>& Owner)
                                {
                                    const auto* SelfRow = WeakThis.Get();
                                    if (!SelfRow) return SNew(STableRow<TSharedPtr<FV3DFileBrowserEntry>>, Owner);
                                    return SNew(STableRow<TSharedPtr<FV3DFileBrowserEntry>>, Owner).Style(&SelfRow->EditorRowStyle)
                                        [SNew(SButton)
                                            .ButtonStyle(&SelfRow->EditorButtonStyle)
                                            .ContentPadding(FMargin(10, 6))
                                            .OnClicked_Lambda([WeakThis, Entry]()
                                            {
                                                auto* Self = WeakThis.Get();
                                                if (!Self || !Entry.IsValid()) return FReply::Handled();
                                                if (Entry->bIsDirectory)
                                                {
                                                    Self->NavigateFileBrowser(Entry->FullPath);
                                                }
                                                else
                                                {
                                                    if (Self->BrowserSelectedFiles.Contains(Entry->FullPath))
                                                        Self->BrowserSelectedFiles.Remove(Entry->FullPath);
                                                    else
                                                        Self->BrowserSelectedFiles.Add(Entry->FullPath);
                                                    if (Self->BrowserListView.IsValid()) Self->BrowserListView->RequestListRefresh();
                                                }
                                                return FReply::Handled();
                                            })
                                            [SNew(SHorizontalBox)
                                                + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
                                                    [SNew(STextBlock).TextStyle(&SelfRow->EditorTextStyle)
                                                        .Text_Lambda([WeakThis, Entry]
                                                        {
                                                            const auto* Self = WeakThis.Get();
                                                            if (!Self || !Entry.IsValid()) return FText::GetEmpty();
                                                            if (Entry->bIsDirectory)
                                                            {
                                                                return Text(TEXT("[DIR]  ") + Entry->DisplayName);
                                                            }
                                                            const bool bSelected = Self->BrowserSelectedFiles.Contains(Entry->FullPath);
                                                            return Text((bSelected ? TEXT("[✓]  ") : TEXT("[ ]  ")) + Entry->DisplayName);
                                                        })]
                                                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(12, 0, 0, 0)
                                                    [SNew(STextBlock).TextStyle(&SelfRow->EditorTextStyle)
                                                        .ColorAndOpacity_Lambda([WeakThis] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Muted) : FSlateColor::UseForeground(); })
                                                        .Text(Entry.IsValid() && !Entry->bIsDirectory
                                                            ? Text(V3DFileBrowserUtils::FormatFileSize(Entry->FileSizeBytes))
                                                            : FText::GetEmpty())]]];
                                })]]
                    + SVerticalBox::Slot().AutoHeight()
                        [SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
                                [SNew(STextBlock).TextStyle(&EditorTextStyle)
                                    .Text_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)]
                                    {
                                        const auto* Self = WeakThis.Get();
                                        if (!Self) return FText::GetEmpty();
                                        if (!Self->BrowserStatus.IsEmpty()) return Text(Self->BrowserStatus);
                                        return Text(FString::Printf(TEXT("%d file(s) selected"), Self->BrowserSelectedFiles.Num()));
                                    })]
                            + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 8, 0)
                                [MakeEditorButton(TEXT("Cancel"), [this] { CloseFileBrowser(); })]
                            + SHorizontalBox::Slot().AutoWidth()
                                [MakeEditorButton(TEXT("Import Selected"), [this] { ConfirmFileBrowserImport(); })]]]]];

    return SNew(SOverlay)
        + SOverlay::Slot()[SNew(SBox).IsEnabled_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self && !Self->bConfirmBack && !Self->bShowFileBrowser; })[Root]]
        + SOverlay::Slot()[BrowserModal]
        + SOverlay::Slot()[SNew(SBorder)
            .Visibility_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return (Self && Self->bConfirmBack) ? EVisibility::Visible : EVisibility::Collapsed; })
            .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
            .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().ModalScrim) : FSlateColor::UseForeground(); })
            .HAlign(HAlign_Center).VAlign(VAlign_Center)
            [SNew(SBorder).Padding(28).BorderImage(&EditorPanelBrush)
                .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Background) : FSlateColor::UseForeground(); })
                [SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight().Padding(0,0,0,16)
                        [SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(TEXT("Unsaved changes. Save before leaving?")))]
                    + SVerticalBox::Slot().AutoHeight()[Choices]]]];
}

namespace V3DNodeDiscovery
{
    static FString SyncModelNodes(const TArray<TSharedPtr<FV3DEditorDocument>>& Documents);
}

void UProjectEditorWidget::OpenProject(const FString& ProjectName)
{
    if (bBusy || BuildStatus) { Message = TEXT("Wait for the current operation before opening another project."); return; }
    CloseFileBrowser();
    ResetDiscoveryCaches();
    InvalidatePreview();
    Current.Reset(); Documents.Reset(); VisibleDocuments.Reset(); bRawDirty = false; RawDraft.Reset();
    if (Form) Form->ClearChildren();
    if (Raw) { TGuardValue<bool> Guard(bSettingRaw, true); Raw->SetText(FText::GetEmpty()); }
    RefreshFiles();
    Project = ProjectName; bBusy = true; Message = TEXT("Reading resources and generating missing JSON definitions...");
    const uint64 Token = ++RequestGeneration;
    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    const bool Queued = FSafeFileIO::RunTrackedWorker([Weak, Token, ProjectName]
    {
        TArray<TSharedPtr<FV3DEditorDocument>> Found; FString Error;
        const bool Success = V3DProjectEditor::Discover(ProjectName, Found, Error);
        if (Success) V3DNodeDiscovery::SyncModelNodes(Found);
        FSafeFileIO::DispatchTrackedGameThread([Weak, Token, Found = MoveTemp(Found), Error, Success]() mutable
        {
            auto* Self = Weak.Get(); if (!Self || Self->RequestGeneration != Token) return;
            Self->bBusy = false; Self->Documents = MoveTemp(Found);
            Self->Message = Success ? TEXT("Choose a file. Optional keys have Add buttons. Changes are saved only with Save. Build is explicit.") : Error;
            Self->RefreshFiles();
            if (!Self->Documents.IsEmpty())
            {
                Self->Current = Self->Documents[0]; Self->RefreshForm();
                if (Self->List) Self->List->SetSelection(Self->Current, ESelectInfo::Direct);
            }
        });
    });
    if (!Queued) { bBusy = false; Message = TEXT("Editor file queue is unavailable."); }
}

void UProjectEditorWidget::RefreshFiles()
{
    VisibleDocuments.Reset();
    for (const auto& Doc : Documents)
    {
        if (!Doc.IsValid()) continue;
        if (!Filter.IsEmpty() && !Doc->Label.Contains(Filter)) continue;

        VisibleDocuments.Add(Doc);
    }
    if (List) List->RequestListRefresh();
}

void UProjectEditorWidget::RefreshProjectDocuments(const FString& PreferredPath, const FString& CompletionMessage)
{
    if (bBusy || BuildStatus || Project.IsEmpty()) return;
    if (!ApplyRaw()) return;

    const FString TargetSelection = !PreferredPath.IsEmpty()
        ? FSafeFileIO::NormalizeFilePath(PreferredPath)
        : (Current.IsValid() ? Current->Path : FString());

    bBusy = true;
    Message = TEXT("Refreshing project files...");
    const FString ProjectName = Project;
    const uint64 Token = ++RequestGeneration;
    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    const bool Queued = FSafeFileIO::RunTrackedWorker([Weak, Token, ProjectName, TargetSelection, CompletionMessage]
    {
        TArray<TSharedPtr<FV3DEditorDocument>> Found;
        FString Error;
        const bool bSuccess = V3DProjectEditor::Discover(ProjectName, Found, Error);
        FSafeFileIO::DispatchTrackedGameThread([Weak, Token, Found = MoveTemp(Found), Error, bSuccess, TargetSelection, CompletionMessage]() mutable
        {
            auto* Self = Weak.Get();
            if (!Self || Self->RequestGeneration != Token) return;
            Self->bBusy = false;
            if (!bSuccess)
            {
                Self->Message = Error.IsEmpty() ? TEXT("Refresh failed.") : Error;
                return;
            }

            // Preserve any unsaved in-memory edits while adopting newly discovered/updated files on disk.
            TMap<FString, TSharedPtr<FV3DEditorDocument>> DirtyByPath;
            for (const auto& Existing : Self->Documents)
            {
                if (Existing.IsValid() && Existing->bDirty)
                {
                    DirtyByPath.Add(Existing->Path.ToLower(), Existing);
                }
            }
            const bool bPreservedDirty = !DirtyByPath.IsEmpty();
            for (int32 Index = 0; Index < Found.Num(); ++Index)
            {
                if (!Found[Index].IsValid()) continue;
                if (const auto* DirtyDoc = DirtyByPath.Find(Found[Index]->Path.ToLower()))
                {
                    Found[Index] = *DirtyDoc;
                    DirtyByPath.Remove(Found[Index]->Path.ToLower());
                }
            }

            // A file removed on disk can still contain the user's only edited copy.
            // Keep it visible so the editor's existing save-conflict checks can report it.
            for (const auto& Doc : Self->Documents)
                if (Doc && DirtyByPath.Contains(Doc->Path.ToLower())) Found.Add(Doc);
            Self->ResetDiscoveryCaches();
            Self->InvalidatePreview();
            Self->Documents = MoveTemp(Found);
            Self->RefreshFiles();

            TSharedPtr<FV3DEditorDocument> NextSelection;
            if (!TargetSelection.IsEmpty())
            {
                for (const auto& Doc : Self->Documents)
                {
                    if (Doc.IsValid() && Doc->Path.Equals(TargetSelection, ESearchCase::IgnoreCase))
                    {
                        NextSelection = Doc;
                        break;
                    }
                }
            }
            if (!NextSelection.IsValid() && !Self->Documents.IsEmpty())
            {
                NextSelection = Self->Documents[0];
            }

            Self->Current = NextSelection;
            Self->bRawDirty = false;
            Self->RefreshForm();
            if (Self->List && Self->Current)
            {
                Self->List->SetSelection(Self->Current, ESelectInfo::Direct);
            }
            if (!CompletionMessage.IsEmpty())
            {
                Self->Message = CompletionMessage;
            }
            else
            {
                Self->Message = bPreservedDirty
                    ? TEXT("Project refreshed (unsaved edits preserved).")
                    : TEXT("Project files refreshed.");
            }
        });
    });
    if (!Queued)
    {
        bBusy = false;
        Message = TEXT("Editor refresh queue is unavailable.");
    }
}

void UProjectEditorWidget::OpenFileBrowser()
{
    if (bBusy || BuildStatus || Project.IsEmpty()) return;
    if (!ApplyRaw()) return;

    BrowserSelectedFiles.Reset();
    BrowserFilter.Reset();
    if (BrowserFilterBox) BrowserFilterBox->SetText(FText::GetEmpty());
    BrowserStatus.Reset();
    bShowFileBrowser = true;

    NavigateFileBrowser(BrowserCurrentDir, true);
}

void UProjectEditorWidget::CloseFileBrowser()
{
    bShowFileBrowser = false;
    if (BrowserScanCancellation) BrowserScanCancellation->Store(true);
    BrowserScanCancellation.Reset();
    BrowserDirectoryEntries.Empty();
    BrowserEntries.Empty();
    BrowserSelectedFiles.Empty();
    if (BrowserListView) BrowserListView->RequestListRefresh();
    BrowserStatus.Reset();
}

void UProjectEditorWidget::NavigateFileBrowser(const FString& TargetDir, const bool bUseHomeIfMissing)
{
    if (BrowserScanCancellation) BrowserScanCancellation->Store(true);
    const auto Cancelled = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    BrowserScanCancellation = Cancelled;
    BrowserStatus = TEXT("Reading folder...");
    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker([Weak, Cancelled, Directory = TargetDir, bUseHomeIfMissing]() mutable
    {
        if (Cancelled->Load()) return;
        Directory.TrimStartAndEndInline();
        FPaths::NormalizeDirectoryName(Directory);
        bool bExists = !Directory.IsEmpty() && IFileManager::Get().DirectoryExists(*Directory);
        if (!bExists && bUseHomeIfMissing)
        {
            Directory = V3DFileBrowserUtils::GetUserHomeDir();
            bExists = IFileManager::Get().DirectoryExists(*Directory);
        }

        TArray<TSharedPtr<FV3DFileBrowserEntry>> Found;
        if (bExists) V3DFileBrowserUtils::ScanDirectory(Directory, *Cancelled, Found);
        if (Cancelled->Load()) return;
        FSafeFileIO::DispatchTrackedGameThread([Weak, Cancelled, Directory = MoveTemp(Directory),
            Found = MoveTemp(Found), bExists]() mutable
        {
            UProjectEditorWidget* Self = Weak.Get();
            if (!Self || Cancelled->Load() || !Self->bShowFileBrowser) return;
            Self->BrowserScanCancellation.Reset();
            if (!bExists)
            {
                Self->BrowserStatus = TEXT("Directory does not exist: ") + Directory;
                return;
            }
            Self->BrowserCurrentDir = MoveTemp(Directory);
            Self->BrowserDirectoryEntries = MoveTemp(Found);
            Self->BrowserStatus.Reset();
            if (Self->BrowserPathBox) Self->BrowserPathBox->SetText(FText::FromString(Self->BrowserCurrentDir));
            Self->RefreshFileBrowserEntries();
        });
    });
    if (!bQueued)
    {
        BrowserScanCancellation.Reset();
        BrowserStatus = TEXT("Folder scan is unavailable.");
    }
}

void UProjectEditorWidget::NavigateFileBrowserUp()
{
    if (BrowserCurrentDir.IsEmpty())
    {
        NavigateFileBrowser(V3DFileBrowserUtils::GetUserHomeDir());
        return;
    }
    FString Parent = FPaths::GetPath(BrowserCurrentDir);
    FPaths::NormalizeDirectoryName(Parent);
#if !PLATFORM_WINDOWS
    if (Parent.IsEmpty())
    {
        Parent = TEXT("/");
    }
#endif
    if (!Parent.IsEmpty())
    {
        NavigateFileBrowser(Parent);
    }
}

void UProjectEditorWidget::RefreshFileBrowserEntries()
{
    BrowserEntries.Reset();
    for (const auto& Entry : BrowserDirectoryEntries)
    {
        if (BrowserFilter.IsEmpty() || Entry->DisplayName.Contains(BrowserFilter, ESearchCase::IgnoreCase))
            BrowserEntries.Add(Entry);
    }
    if (BrowserListView.IsValid())
    {
        BrowserListView->RequestListRefresh();
    }
}

void UProjectEditorWidget::ConfirmFileBrowserImport()
{
    if (BrowserSelectedFiles.IsEmpty())
    {
        BrowserStatus = TEXT("Select one or more 3D asset files first.");
        return;
    }
    TArray<FString> Selected = BrowserSelectedFiles.Array();
    CloseFileBrowser();
    Import3DAssetFiles(MoveTemp(Selected));
}

void UProjectEditorWidget::Import3DAssetFiles(TArray<FString> SelectedFiles)
{
    if (bBusy || BuildStatus || Project.IsEmpty() || SelectedFiles.IsEmpty()) return;

    bBusy = true;
    Message = TEXT("Importing 3D asset(s)...");
    const FString ProjectName = Project;
    const uint64 Token = ++RequestGeneration;
    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    const bool Queued = FSafeFileIO::RunTrackedWorker([Weak, Token, ProjectName, SelectedFiles = MoveTemp(SelectedFiles)]
    {
        const FString ResourcesDir = V3DSimulatorProjectWorkspace::ProjectResourcesRoot(ProjectName);
        IFileManager& Files = IFileManager::Get();
        Files.MakeDirectory(*ResourcesDir, true);

        int32 ImportedCount = 0;
        FString LastImportedJsonPath;
        TArray<FString> Skipped;

        for (const FString& SourceFile : SelectedFiles)
        {
            if (!Files.FileExists(*SourceFile) || !V3DSourceModelImport::IsModelSource(SourceFile))
            {
                Skipped.Add(FPaths::GetCleanFilename(SourceFile));
                continue;
            }

            const FString BaseName = FPaths::GetBaseFilename(SourceFile);
            const FString Ext = FPaths::GetExtension(SourceFile, true);
            FString DestPath = FPaths::Combine(ResourcesDir, BaseName + Ext);
            int32 Suffix = 1;
            while (Files.FileExists(*DestPath) && Suffix < 10000)
            {
                DestPath = FPaths::Combine(ResourcesDir, FString::Printf(TEXT("%s_%d%s"), *BaseName, Suffix++, *Ext));
            }

            if (Files.Copy(*DestPath, *SourceFile, false, true) == COPY_OK)
            {
                ++ImportedCount;
                LastImportedJsonPath = FPaths::ChangeExtension(DestPath, TEXT("json"));
            }
            else
            {
                Skipped.Add(FPaths::GetCleanFilename(SourceFile));
            }
        }

        FSafeFileIO::DispatchTrackedGameThread([Weak, Token, ImportedCount, LastImportedJsonPath, Skipped = MoveTemp(Skipped)]
        {
            auto* Self = Weak.Get();
            if (!Self || Self->RequestGeneration != Token) return;
            Self->bBusy = false;
            if (ImportedCount > 0)
            {
                const FString DoneMsg = Skipped.IsEmpty()
                    ? FString::Printf(TEXT("Imported %d 3D asset(s) into resources/."), ImportedCount)
                    : FString::Printf(TEXT("Imported %d 3D asset(s); skipped %d unsupported/failed file(s)."), ImportedCount, Skipped.Num());
                Self->RefreshProjectDocuments(LastImportedJsonPath, DoneMsg);
            }
            else
            {
                Self->Message = TEXT("No supported 3D assets were imported (.glb, .gltf, .fbx, .obj, .stl).");
            }
        });
    });
    if (!Queued)
    {
        bBusy = false;
        Message = TEXT("Import queue is unavailable.");
    }
}
void UProjectEditorWidget::Remember()
{
    if (!Current || (!Current->bIsV3SScript && !Current->Json)) return;
    FString Snapshot = Current->bIsV3SScript ? Current->TextContent : V3DProjectEditor::Serialize(Current->Json);
    if (Snapshot.Len() * sizeof(TCHAR) > 4 * 1024 * 1024) return;
    Current->Undo.Add(MoveTemp(Snapshot));
    int64 Bytes = 0; int32 Count = 0;
    for (const auto& Doc : Documents) if (Doc.IsValid()) for (const auto& Entry : Doc->Undo) { Bytes += Entry.Len() * sizeof(TCHAR); ++Count; }
    for (const auto& Doc : Documents)
        if (Doc.IsValid())
            while (!Doc->Undo.IsEmpty() && (Bytes > 4 * 1024 * 1024 || Count > 32))
            { Bytes -= Doc->Undo[0].Len() * sizeof(TCHAR); --Count; Doc->Undo.RemoveAt(0); }

}
void UProjectEditorWidget::Changed()
{
    if (Current) Current->bDirty = true;
    bRawDirty = false;
    if (Preview && Current && !Current->bIsV3SScript)
    {
        if (PreviewDocument != Current->Path)
        {
            InvalidatePreview();
        }
        Preview->SetOverlaysFromJson(Current->Json);
    }
    QueueFormRefresh();
}

void UProjectEditorWidget::QueueFormRefresh()
{
    if (bFormRefreshPending || !Form) return;
    bFormRefreshPending = true;
    Form->RegisterActiveTimer(0.f, FWidgetActiveTimerDelegate::CreateWeakLambda(this,
        [this](double, float)
        {
            if (bFormRefreshPending) RefreshForm();
            return EActiveTimerReturnType::Stop;
        }));
}

void UProjectEditorWidget::InvalidatePreview()
{
    ++NodePreviewGeneration;
    bPreviewAfterNodeScan = false;
    bNodePreviewLoading = false;
    FocusedPreviewNode.Reset();
    PreviewDocument.Reset();
    if (PreviewBuilder)
    {
        PreviewBuilder->OnFinished.RemoveAll(this);
        PreviewBuilder->Cancel();
        PreviewBuilder = nullptr;
    }
    if (Preview) { Preview->ClearModel(); Preview->ClearOverlays(); }
}

bool UProjectEditorWidget::ApplyRaw()
{
    if (!Current || !Raw || !bRawDirty) return true;
    if (Current->bIsV3SScript)
    {
        Remember();
        Current->TextContent = RawDraft;
        Current->bDirty = true;
        bRawDirty = false;
        return CompileCurrentV3SScript(true);
    }
    FSafeJsonLimits Limits; Limits.MaxFileBytes = 16ll * 1024 * 1024; Limits.MaxDepth = 32;
    const auto Parsed = FSafeFileIO::ParseJsonText(RawDraft, Current->Path, Limits);
    if (!Parsed.IsSuccess()) { Message = Parsed.Error; return false; }
    Remember(); Current->Json = Parsed.JsonObject; Changed(); return true;
}


namespace V3DNodeDiscovery
{
    static bool IsManagedNode(const FSimulatorParsedNodeName& Parsed)
    {
        // The editor uses the same semicolon token contract as the baker and runtime.
        return Parsed.HasEffectiveToken(TEXT("INST")) || Parsed.HasEffectiveToken(TEXT("WATER"))
            || Parsed.HasEffectiveToken(TEXT("BIOME"));
    }

    static void TryCollectMeshName(const FString& RawName, TSet<FString>& OutNames)
    {
        const FString Trimmed = RawName.TrimStartAndEnd();
        if (Trimmed.IsEmpty())
        {
            return;
        }
        const FSimulatorParsedNodeName Parsed = USimulatorNodeTokenLibrary::ParseNodeName(Trimmed);
        if (IsManagedNode(Parsed))
        {
            return;
        }
        const FString Base = Parsed.BaseName.TrimStartAndEnd();
        if (!Base.IsEmpty())
        {
            OutNames.Add(Base);
        }
    }

    // Node search and single-node preview share the same fallback names, including
    // node-less meshes and nodes whose names exist only on their mesh objects.
    static void VisitMeshNames(const TSharedPtr<FJsonObject>& Root, const FString& FallbackBaseName,
        TFunctionRef<void(int32, const FString&)> Visit)
    {
        const TArray<TSharedPtr<FJsonValue>>* MeshesArr = nullptr;
        if (!Root->TryGetArrayField(TEXT("meshes"), MeshesArr) || !MeshesArr) return;

        const auto ResolveMeshName = [&](int32 MeshIdx) -> FString
        {
            if (MeshesArr->IsValidIndex(MeshIdx) && (*MeshesArr)[MeshIdx].IsValid()
                && (*MeshesArr)[MeshIdx]->Type == EJson::Object)
            {
                FString MeshName;
                if ((*MeshesArr)[MeshIdx]->AsObject()->TryGetStringField(TEXT("name"), MeshName))
                {
                    MeshName.TrimStartAndEndInline();
                    if (!MeshName.IsEmpty()) return MeshName;
                }
            }
            if (!FallbackBaseName.IsEmpty() && MeshesArr->Num() <= 1)
            {
                return FallbackBaseName;
            }
            return FString::Printf(TEXT("Mesh_%d"), MeshIdx);
        };

        const TArray<TSharedPtr<FJsonValue>>* Nodes = nullptr;
        bool bSawMeshNode = false;
        if (Root->TryGetArrayField(TEXT("nodes"), Nodes) && Nodes)
        {
            for (const TSharedPtr<FJsonValue>& Val : *Nodes)
            {
                if (!Val.IsValid() || Val->Type != EJson::Object) continue;
                const TSharedPtr<FJsonObject> NodeObj = Val->AsObject();
                if (!NodeObj.IsValid()) continue;
                int32 MeshIdx = INDEX_NONE;
                if (!NodeObj->TryGetNumberField(TEXT("mesh"), MeshIdx) || !MeshesArr->IsValidIndex(MeshIdx)) continue;
                bSawMeshNode = true;
                FString NodeName;
                if (NodeObj->TryGetStringField(TEXT("name"), NodeName) && !NodeName.TrimStartAndEnd().IsEmpty())
                {
                    Visit(MeshIdx, NodeName);
                }
                else
                {
                    Visit(MeshIdx, ResolveMeshName(MeshIdx));
                }
            }
        }
        // Single-mesh or node-less glTF files: still expose every mesh for collider/light configuration.
        if (!bSawMeshNode)
        {
            for (int32 MeshIdx = 0; MeshIdx < MeshesArr->Num(); ++MeshIdx)
            {
                Visit(MeshIdx, ResolveMeshName(MeshIdx));
            }
        }
    }

    static void ExtractFromGltfJsonText(const FString& JsonText, TSet<FString>& OutNames, const FString& FallbackBaseName = FString())
    {
        TSharedPtr<FJsonObject> Root;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
        if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
        {
            return;
        }

        VisitMeshNames(Root, FallbackBaseName, [&OutNames](int32, const FString& Name)
        {
            TryCollectMeshName(Name, OutNames);
        });
    }

    struct FDiscoveredNodeInfo
    {
        FString FullName;
        FString BaseName;
        bool bHasBounds = false;
        FVector BoundsMin = FVector(-1000.0);
        FVector BoundsMax = FVector(1000.0);
    };

    static void ExtractMetadataFromGltfJson(
        const FString& JsonText,
        TArray<FDiscoveredNodeInfo>& OutNodes)
    {
        TSharedPtr<FJsonObject> Root;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
        if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid()) return;

        // 2. Collect mesh local bounds from POSITION accessor min/max
        const TArray<TSharedPtr<FJsonValue>>* AccessorsArr = nullptr;
        Root->TryGetArrayField(TEXT("accessors"), AccessorsArr);

        TMap<int32, FBox> MeshLocalBounds;
        const TArray<TSharedPtr<FJsonValue>>* MeshesArr = nullptr;
        if (Root->TryGetArrayField(TEXT("meshes"), MeshesArr) && MeshesArr && AccessorsArr)
        {
            for (int32 MeshIdx = 0; MeshIdx < MeshesArr->Num(); ++MeshIdx)
            {
                const TSharedPtr<FJsonValue>& MVal = (*MeshesArr)[MeshIdx];
                if (!MVal.IsValid() || MVal->Type != EJson::Object) continue;
                const TArray<TSharedPtr<FJsonValue>>* Prims = nullptr;
                if (!MVal->AsObject()->TryGetArrayField(TEXT("primitives"), Prims) || !Prims) continue;
                FBox Box(ForceInit);
                for (const TSharedPtr<FJsonValue>& PVal : *Prims)
                {
                    if (!PVal.IsValid() || PVal->Type != EJson::Object) continue;
                    const TSharedPtr<FJsonObject>* Attrs = nullptr;
                    if (!PVal->AsObject()->TryGetObjectField(TEXT("attributes"), Attrs) || !Attrs || !Attrs->IsValid()) continue;
                    int32 PosAcc = INDEX_NONE;
                    if (!(*Attrs)->TryGetNumberField(TEXT("POSITION"), PosAcc) || !AccessorsArr->IsValidIndex(PosAcc)) continue;
                    const TSharedPtr<FJsonValue>& AVal = (*AccessorsArr)[PosAcc];
                    if (!AVal.IsValid() || AVal->Type != EJson::Object) continue;
                    const TArray<TSharedPtr<FJsonValue>>* MinA = nullptr;
                    const TArray<TSharedPtr<FJsonValue>>* MaxA = nullptr;
                    if (AVal->AsObject()->TryGetArrayField(TEXT("min"), MinA) && MinA && MinA->Num() >= 3
                        && AVal->AsObject()->TryGetArrayField(TEXT("max"), MaxA) && MaxA && MaxA->Num() >= 3)
                    {
                        const FVector Lo((*MinA)[0]->AsNumber(), (*MinA)[1]->AsNumber(), (*MinA)[2]->AsNumber());
                        const FVector Hi((*MaxA)[0]->AsNumber(), (*MaxA)[1]->AsNumber(), (*MaxA)[2]->AsNumber());
                        Box += Lo;
                        Box += Hi;
                    }
                }
                if (Box.IsValid) MeshLocalBounds.Add(MeshIdx, Box);
            }
        }

        // 3. Collect nodes with world-approx bounds converted from glTF (m, Y-up) to Unreal (cm, Z-up)
        const TArray<TSharedPtr<FJsonValue>>* NodesArr = nullptr;
        if (Root->TryGetArrayField(TEXT("nodes"), NodesArr) && NodesArr)
        {
            for (const TSharedPtr<FJsonValue>& NVal : *NodesArr)
            {
                if (!NVal.IsValid() || NVal->Type != EJson::Object) continue;
                const TSharedPtr<FJsonObject> NObj = NVal->AsObject();
                FString NodeName;
                if (!NObj->TryGetStringField(TEXT("name"), NodeName)) continue;
                NodeName.TrimStartAndEndInline();
                if (NodeName.IsEmpty()) continue;

                FDiscoveredNodeInfo Info;
                Info.FullName = NodeName;
                Info.BaseName = USimulatorNodeTokenLibrary::GetBaseNodeName(NodeName).TrimStartAndEnd();
                if (Info.BaseName.IsEmpty()) Info.BaseName = NodeName;

                FVector Trans(0.0);
                FVector Scale(1.0);
                const TArray<TSharedPtr<FJsonValue>>* TArr = nullptr;
                if (NObj->TryGetArrayField(TEXT("translation"), TArr) && TArr && TArr->Num() >= 3)
                {
                    Trans = FVector((*TArr)[0]->AsNumber(), (*TArr)[1]->AsNumber(), (*TArr)[2]->AsNumber());
                }
                const TArray<TSharedPtr<FJsonValue>>* SArr = nullptr;
                if (NObj->TryGetArrayField(TEXT("scale"), SArr) && SArr && SArr->Num() >= 3)
                {
                    Scale = FVector((*SArr)[0]->AsNumber(), (*SArr)[1]->AsNumber(), (*SArr)[2]->AsNumber());
                }

                int32 MeshIdx = INDEX_NONE;
                if (NObj->TryGetNumberField(TEXT("mesh"), MeshIdx))
                {
                    if (const FBox* LocalBox = MeshLocalBounds.Find(MeshIdx))
                    {
                        const FVector GMin = LocalBox->Min * Scale + Trans;
                        const FVector GMax = LocalBox->Max * Scale + Trans;
                        // glTF (X right, Y up, Z forward) -> Unreal cm (X, Z, Y) * 100
                        const FVector U1(GMin.X * 100.0, GMin.Z * 100.0, GMin.Y * 100.0);
                        const FVector U2(GMax.X * 100.0, GMax.Z * 100.0, GMax.Y * 100.0);
                        Info.BoundsMin = U1.ComponentMin(U2);
                        Info.BoundsMax = U1.ComponentMax(U2);
                        if ((Info.BoundsMax - Info.BoundsMin).GetMin() < 1.0)
                        {
                            Info.BoundsMin -= FVector(50.0);
                            Info.BoundsMax += FVector(50.0);
                        }
                        Info.bHasBounds = true;
                    }
                }
                OutNodes.Add(MoveTemp(Info));
            }
        }
    }

    // Read only the JSON chunk. All discovery paths check the length on the opened file
    // and reject short reads before interpreting uninitialized memory as UTF-8.
    static bool ReadModelJson(const FString& Path, const FString& Ext, const uint32 MaxBytes, FString& Text)
    {
        TUniquePtr<FArchive> File(IFileManager::Get().CreateFileReader(*Path));
        if (!File) return false;
        const int64 Size = File->TotalSize();
        int64 Length = Size;
        if (Ext == TEXT("glb"))
        {
            if (Size < 20) return false;
            uint32 Magic = 0, Version = 0, Total = 0, ChunkSize = 0, ChunkType = 0;
            *File << Magic << Version << Total << ChunkSize << ChunkType;
            if (File->IsError() || Magic != 0x46546C67u || Version != 2 || Total != Size
                || ChunkType != 0x4E4F534Au || ChunkSize > Size - 20) return false;
            Length = ChunkSize;
        }
        if (Length <= 0 || Length > MaxBytes) return false;
        TArray<uint8> Bytes;
        Bytes.SetNumUninitialized(static_cast<int32>(Length));
        File->Serialize(Bytes.GetData(), Length);
        if (File->IsError()) return false;
        if (Ext == TEXT("glb"))
        {
            FUTF8ToTCHAR Utf8(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
            Text = FString(Utf8.Length(), Utf8.Get());
        }
        else FFileHelper::BufferToString(Text, Bytes.GetData(), Bytes.Num());
        return true;
    }

    // Split on ASCII LF before UTF-8 conversion so multibyte object names survive
    // a read boundary. Each byte is visited once, with no per-line shifts of the chunk.
    static bool ReadObjLines(FArchive& File, TFunctionRef<void(const FString&)> Visit)
    {
        constexpr int32 ChunkBytes = 64 * 1024;
        constexpr int32 MaxLineBytes = 16 * 1024 * 1024;
        TArray<uint8> Chunk, Line;
        Chunk.SetNumUninitialized(ChunkBytes);
        auto Emit = [&]
        {
            if (!Line.IsEmpty())
            {
                FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Line.GetData()), Line.Num());
                Visit(FString(Text.Length(), Text.Get()).TrimEnd());
                Line.Reset();
            }
        };
        const int64 Size = File.TotalSize();
        if (Size < 0) return false;
        for (int64 Offset = 0; Offset < Size;)
        {
            const int32 Count = static_cast<int32>(FMath::Min<int64>(ChunkBytes, Size - Offset));
            File.Serialize(Chunk.GetData(), Count);
            if (File.IsError()) return false;
            int32 Start = 0;
            for (int32 I = 0; I <= Count; ++I)
            {
                if (I < Count && Chunk[I] != '\n') continue;
                const int32 SegmentSize = I - Start;
                if (SegmentSize > MaxLineBytes - Line.Num()) return false;
                Line.Append(Chunk.GetData() + Start, SegmentSize);
                if (I < Count) Emit();
                Start = I + 1;
            }
            Offset += Count;
        }
        Emit();
        return true;
    }

    static void ExtractModelMetadata(const FString& SourcePath, TArray<FDiscoveredNodeInfo>& OutNodes)
    {
        OutNodes.Reset();
        const FString Ext = FPaths::GetExtension(SourcePath).ToLower();
        if (Ext == TEXT("glb") || Ext == TEXT("gltf"))
        {
            FString Json;
            if (ReadModelJson(SourcePath, Ext, 64u * 1024 * 1024, Json))
                ExtractMetadataFromGltfJson(Json, OutNodes);
        }
        else if (Ext == TEXT("obj"))
        {
            TUniquePtr<FArchive> File(IFileManager::Get().CreateFileReader(*SourcePath));
            if (File && File->TotalSize() <= 32ll * 1024 * 1024 && !ReadObjLines(*File, [&](const FString& Line)
            {
                const FString Trimmed = Line.TrimStart();
                if (!Trimmed.StartsWith(TEXT("o ")) && !Trimmed.StartsWith(TEXT("g "))) return;
                const FString Name = Trimmed.Mid(2).TrimStartAndEnd();
                if (Name.IsEmpty()) return;
                FDiscoveredNodeInfo& Info = OutNodes.AddDefaulted_GetRef();
                Info.FullName = Name;
                Info.BaseName = USimulatorNodeTokenLibrary::GetBaseNodeName(Name).TrimStartAndEnd();
            })) OutNodes.Reset();
        }
    }

    static void ExtractModelNodeNames(const FString& SourcePath, TArray<FString>& OutSortedNames)
    {
        OutSortedNames.Reset();
        if (SourcePath.IsEmpty() || !FPaths::FileExists(SourcePath)) return;

        TSet<FString> UniqueNames;
        const FString Ext = FPaths::GetExtension(SourcePath).ToLower();
        if (Ext == TEXT("glb") || Ext == TEXT("gltf"))
        {
            FString Json;
            if (ReadModelJson(SourcePath, Ext, 64u * 1024 * 1024, Json))
                ExtractFromGltfJsonText(Json, UniqueNames, FPaths::GetBaseFilename(SourcePath));
        }
        else if (Ext == TEXT("obj"))
        {
            TUniquePtr<FArchive> File(IFileManager::Get().CreateFileReader(*SourcePath));
            if (File && !ReadObjLines(*File, [&](const FString& Line)
            {
                if (Line.StartsWith(TEXT("o ")) || Line.StartsWith(TEXT("g ")))
                    TryCollectMeshName(Line.Mid(2), UniqueNames);
            })) UniqueNames.Reset();
        }
        // Single-mesh / unnamed-node fallback (including OBJ without o/g, FBX, STL):
        // always expose the model's primary mesh name so Colliders can be configured on every mesh.
        if (UniqueNames.IsEmpty())
        {
            const FString FallbackName = FPaths::GetBaseFilename(SourcePath).TrimStartAndEnd();
            if (!FallbackName.IsEmpty())
            {
                TryCollectMeshName(FallbackName, UniqueNames);
            }
        }

        OutSortedNames = UniqueNames.Array();
        OutSortedNames.Sort();
    }

    struct FNodePreviewGeometry
    {
        TArray<TPair<FVector, FVector>> Edges;
        FBox Bounds = FBox(ForceInit);
        int32 VertexCount = 0;
        int32 TriangleCount = 0;
    };

    static bool MatchesNodeName(const FString& RawName, const FString& TargetNodeName)
    {
        const FString Trimmed = RawName.TrimStartAndEnd();
        if (Trimmed.IsEmpty()) return false;
        const FSimulatorParsedNodeName Parsed = USimulatorNodeTokenLibrary::ParseNodeName(Trimmed);
        if (Parsed.HasEffectiveToken(TEXT("INST"))) return false;
        return Trimmed.Equals(TargetNodeName, ESearchCase::IgnoreCase)
            || Parsed.BaseName.TrimStartAndEnd().Equals(TargetNodeName, ESearchCase::IgnoreCase);
    }

    struct FGltfBufferSource
    {
        FString BaseDir;
        FArchive* GlbReader = nullptr;
        int64 GlbBinOffset = 0;
        int64 GlbBinLength = 0;
        const TArray<TSharedPtr<FJsonValue>>* BuffersJson = nullptr;
        TMap<int32, TArray<uint8>> DecodedDataUriBuffers;

        bool ReadSlice(const int32 BufferIndex, const int64 Offset, const int64 Length, TArray<uint8>& OutBytes, FString& OutError)
        {
            constexpr int64 MaxSliceBytes = 128ll * 1024 * 1024;
            if (Offset < 0 || Length <= 0 || Length > MaxSliceBytes)
            {
                OutError = TEXT("Accessor buffer slice out of bounds.");
                return false;
            }

            if (GlbReader && BufferIndex == 0 && GlbBinLength > 0)
            {
                if (Offset > GlbBinLength - Length)
                {
                    OutError = TEXT("GLB binary buffer slice exceeds chunk bounds.");
                    return false;
                }
                OutBytes.SetNumUninitialized(static_cast<int32>(Length));
                GlbReader->Seek(GlbBinOffset + Offset);
                GlbReader->Serialize(OutBytes.GetData(), Length);
                return !GlbReader->IsError();
            }

            if (!BuffersJson || !BuffersJson->IsValidIndex(BufferIndex) || !(*BuffersJson)[BufferIndex].IsValid()
                || (*BuffersJson)[BufferIndex]->Type != EJson::Object)
            {
                OutError = TEXT("Referenced glTF buffer is missing.");
                return false;
            }

            const TSharedPtr<FJsonObject> BufObj = (*BuffersJson)[BufferIndex]->AsObject();
            FString Uri;
            if (!BufObj->TryGetStringField(TEXT("uri"), Uri) || Uri.IsEmpty())
            {
                OutError = TEXT("glTF buffer has no binary chunk or URI.");
                return false;
            }

            if (Uri.StartsWith(TEXT("data:"), ESearchCase::IgnoreCase))
            {
                TArray<uint8>* Cached = DecodedDataUriBuffers.Find(BufferIndex);
                if (!Cached)
                {
                    const int32 CommaIdx = Uri.Find(TEXT(","));
                    if (CommaIdx == INDEX_NONE)
                    {
                        OutError = TEXT("Malformed base64 data URI in glTF buffer.");
                        return false;
                    }
                    TArray<uint8> Decoded;
                    if (!FBase64::Decode(Uri.Mid(CommaIdx + 1), Decoded))
                    {
                        OutError = TEXT("Failed to decode base64 glTF buffer.");
                        return false;
                    }
                    Cached = &DecodedDataUriBuffers.Add(BufferIndex, MoveTemp(Decoded));
                }
                if (Offset > Cached->Num() - Length)
                {
                    OutError = TEXT("glTF data URI buffer slice out of bounds.");
                    return false;
                }
                OutBytes.SetNumUninitialized(static_cast<int32>(Length));
                FMemory::Memcpy(OutBytes.GetData(), Cached->GetData() + Offset, static_cast<SIZE_T>(Length));
                return true;
            }

            if (Uri.Contains(TEXT("..")) || FPaths::IsRelative(Uri) == false)
            {
                OutError = TEXT("Unsafe external glTF buffer URI.");
                return false;
            }

            const FString FullPath = FPaths::ConvertRelativePathToFull(FPaths::Combine(BaseDir, Uri));
            TUniquePtr<FArchive> BinReader(IFileManager::Get().CreateFileReader(*FullPath));
            if (!BinReader)
            {
                OutError = TEXT("Could not open external glTF buffer file: ") + Uri;
                return false;
            }
            if (Offset > BinReader->TotalSize() - Length)
            {
                OutError = TEXT("External glTF buffer slice exceeds file size.");
                return false;
            }
            OutBytes.SetNumUninitialized(static_cast<int32>(Length));
            BinReader->Seek(Offset);
            BinReader->Serialize(OutBytes.GetData(), Length);
            return !BinReader->IsError();
        }
    };

    struct FPreviewAccessor
    {
        int32 BufferIndex = INDEX_NONE;
        int32 ComponentType = 0;
        int32 Count = 0;
        int32 Stride = 0;
        int64 Offset = 0;
        int64 Length = 0;
        bool bNormalized = false;
    };

    static bool GetAccessor(const TArray<TSharedPtr<FJsonValue>>& Accessors,
        const TArray<TSharedPtr<FJsonValue>>& Views, int32 Index, bool bPosition, FPreviewAccessor& Out)
    {
        if (!Accessors.IsValidIndex(Index) || !Accessors[Index].IsValid()) return false;
        const TSharedPtr<FJsonObject> Accessor = Accessors[Index]->AsObject();
        int32 ViewIndex = INDEX_NONE;
        FString Type;
        if (!Accessor || !Accessor->TryGetStringField(TEXT("type"), Type)
            || Type != (bPosition ? TEXT("VEC3") : TEXT("SCALAR"))
            || !Accessor->TryGetNumberField(TEXT("bufferView"), ViewIndex) || !Views.IsValidIndex(ViewIndex)
            || !Views[ViewIndex].IsValid() || !Accessor->TryGetNumberField(TEXT("count"), Out.Count)
            || Out.Count <= 0 || !Accessor->TryGetNumberField(TEXT("componentType"), Out.ComponentType)) return false;
        const TSharedPtr<FJsonObject> View = Views[ViewIndex]->AsObject();
        if (!View || !View->TryGetNumberField(TEXT("buffer"), Out.BufferIndex) || Out.BufferIndex < 0) return false;
        int32 Width;
        switch (Out.ComponentType)
        {
        case 5120: if (!bPosition) return false; Width = 1; break;
        case 5121: Width = 1; break;
        case 5122: if (!bPosition) return false; Width = 2; break;
        case 5123: Width = 2; break;
        case 5125: if (bPosition) return false; Width = 4; break;
        case 5126: if (!bPosition) return false; Width = 4; break;
        default: return false;
        }
        // glTF byte offsets and lengths are nonnegative. Reject malformed optional
        // values and bound the stride before doing count/offset arithmetic.
        const int32 ElementSize = (bPosition ? 3 : 1) * Width;
        Out.Stride = ElementSize;
        int64 ViewStart = 0, ViewSize = 0, Start = 0;
        if ((View->HasField(TEXT("byteStride")) && !View->TryGetNumberField(TEXT("byteStride"), Out.Stride))
            || Out.Stride < ElementSize || Out.Stride > 252
            || (View->HasField(TEXT("byteOffset")) && !View->TryGetNumberField(TEXT("byteOffset"), ViewStart))
            || (Accessor->HasField(TEXT("byteOffset")) && !Accessor->TryGetNumberField(TEXT("byteOffset"), Start))
            || !View->TryGetNumberField(TEXT("byteLength"), ViewSize) || ViewSize <= 0 || Start < 0 || ViewStart < 0
            || ViewStart > MAX_int64 - ViewSize) return false;
        Out.Length = static_cast<int64>(Out.Count - 1) * Out.Stride + ElementSize;
        if (Start > ViewSize - Out.Length) return false;
        Out.Offset = ViewStart + Start;
        Accessor->TryGetBoolField(TEXT("normalized"), Out.bNormalized);
        return true;
    }

    template <typename T>
    static T ReadComponent(const uint8* Bytes)
    {
        // Accessors may use byte-aligned storage. Never reinterpret the pointer as T*.
        T Value;
        FMemory::Memcpy(&Value, Bytes, sizeof(T));
        return Value;
    }

    static FVector PreviewPosition(const uint8* Data, const FPreviewAccessor& Accessor,
        uint32 Index, const FMatrix& Basis)
    {
        const uint8* P = Data + static_cast<int64>(Index) * Accessor.Stride;
        FVector Value;
        for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            double V;
            switch (Accessor.ComponentType)
            {
            case 5120:
                V = ReadComponent<int8>(P + Axis);
                if (Accessor.bNormalized) V = FMath::Max(V / 127.0, -1.0);
                break;
            case 5121:
                V = P[Axis];
                if (Accessor.bNormalized) V /= 255.0;
                break;
            case 5122:
                V = ReadComponent<int16>(P + Axis * 2);
                if (Accessor.bNormalized) V = FMath::Max(V / 32767.0, -1.0);
                break;
            case 5123:
                V = ReadComponent<uint16>(P + Axis * 2);
                if (Accessor.bNormalized) V /= 65535.0;
                break;
            default: V = ReadComponent<float>(P + Axis * 4); break;
            }
            Value[Axis] = V;
        }
        return FVector(Basis.TransformPosition(Value)) * 100.0;
    }

    static bool ExtractGltfNodeFromRoot(
        const TSharedPtr<FJsonObject>& Root,
        FGltfBufferSource& BufferSource,
        const FString& FallbackBaseName,
        const FString& TargetNodeName,
        const bool bIsHumanoid,
        FNodePreviewGeometry& OutGeom,
        FString& OutError)
    {
        if (!Root.IsValid())
        {
            OutError = TEXT("Invalid glTF JSON root.");
            return false;
        }

        const TArray<TSharedPtr<FJsonValue>>* Meshes = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Accessors = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* BufferViews = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Buffers = nullptr;

        Root->TryGetArrayField(TEXT("meshes"), Meshes);
        Root->TryGetArrayField(TEXT("accessors"), Accessors);
        Root->TryGetArrayField(TEXT("bufferViews"), BufferViews);
        Root->TryGetArrayField(TEXT("buffers"), Buffers);
        BufferSource.BuffersJson = Buffers;

        if (!Meshes || !Accessors || !BufferViews)
        {
            OutError = TEXT("glTF scene is missing meshes/accessors/bufferViews.");
            return false;
        }

        TArray<int32> TargetMeshIndices;
        VisitMeshNames(Root, FallbackBaseName, [&](int32 MeshIndex, const FString& Name)
        {
            if (MatchesNodeName(Name, TargetNodeName)) TargetMeshIndices.AddUnique(MeshIndex);
        });

        if (TargetMeshIndices.IsEmpty())
        {
            OutError = FString::Printf(TEXT("Node '%s' was not found with a mesh in the source model."), *TargetNodeName);
            return false;
        }

        const FMatrix SceneBasis = bIsHumanoid
            ? FBasisVectorMatrix(FVector(1, 0, 0), FVector(0, 0, 1), FVector(0, 1, 0), FVector::ZeroVector)
            : FBasisVectorMatrix(FVector(0, 0, -1), FVector(1, 0, 0), FVector(0, 1, 0), FVector::ZeroVector);
        // Collect only the descriptors first. The global sampling step depends on every
        // primitive, but decoded vertices and indices need never be retained between them.
        struct FPrimData
        {
            FPreviewAccessor Positions;
            FPreviewAccessor Indices;
            int32 Mode = 4;
            int32 TriCount = 0;
        };
        TArray<FPrimData> PrimitivesToRead;
        int64 TotalTriangles = 0;
        bool bSawDraco = false;

        for (const int32 MeshIdx : TargetMeshIndices)
        {
            const TSharedPtr<FJsonValue>& MeshVal = (*Meshes)[MeshIdx];
            if (!MeshVal.IsValid() || MeshVal->Type != EJson::Object) continue;
            const TArray<TSharedPtr<FJsonValue>>* Primitives = nullptr;
            if (!MeshVal->AsObject()->TryGetArrayField(TEXT("primitives"), Primitives) || !Primitives) continue;

            for (const TSharedPtr<FJsonValue>& PrimVal : *Primitives)
            {
                if (!PrimVal.IsValid() || PrimVal->Type != EJson::Object) continue;
                const TSharedPtr<FJsonObject> PrimObj = PrimVal->AsObject();

                const TSharedPtr<FJsonObject>* ExtObj = nullptr;
                if (PrimObj->TryGetObjectField(TEXT("extensions"), ExtObj) && ExtObj && ExtObj->IsValid()
                    && (*ExtObj)->HasField(TEXT("KHR_draco_mesh_compression")))
                {
                    bSawDraco = true;
                    continue;
                }

                const TSharedPtr<FJsonObject>* AttrObj = nullptr;
                if (!PrimObj->TryGetObjectField(TEXT("attributes"), AttrObj) || !AttrObj || !AttrObj->IsValid()) continue;

                FPrimData Prim;
                int32 PositionIndex = INDEX_NONE;
                if (!(*AttrObj)->TryGetNumberField(TEXT("POSITION"), PositionIndex)
                    || !GetAccessor(*Accessors, *BufferViews, PositionIndex, true, Prim.Positions)) continue;
                int32 Count = Prim.Positions.Count;
                if (PrimObj->HasField(TEXT("indices")))
                {
                    int32 Index = INDEX_NONE;
                    if (!PrimObj->TryGetNumberField(TEXT("indices"), Index)
                        || !GetAccessor(*Accessors, *BufferViews, Index, false, Prim.Indices)) continue;
                    Count = Prim.Indices.Count;
                }
                PrimObj->TryGetNumberField(TEXT("mode"), Prim.Mode);
                if (Prim.Mode == 4) Prim.TriCount = Count / 3;
                else if (Prim.Mode == 5 || Prim.Mode == 6) Prim.TriCount = FMath::Max(0, Count - 2);
                TotalTriangles += Prim.TriCount;
                PrimitivesToRead.Add(Prim);
            }
        }

        if (TotalTriangles == 0)
        {
            OutError = bSawDraco
                ? FString::Printf(TEXT("Node '%s' uses Draco mesh compression, which is not supported by streaming single-node preview."), *TargetNodeName)
                : FString::Printf(TEXT("Node '%s' has no triangle geometry to preview."), *TargetNodeName);
            return false;
        }

        OutGeom.TriangleCount = static_cast<int32>(FMath::Min<int64>(TotalTriangles, MAX_int32));
        const int64 TriStep = FMath::Max<int64>(1, TotalTriangles / 1200);
        OutGeom.Edges.Reserve(3600);

        for (const FPrimData& Prim : PrimitivesToRead)
        {
            const FPreviewAccessor& Positions = Prim.Positions;
            TArray<uint8> PositionBytes, IndexBytes;
            if (!BufferSource.ReadSlice(Positions.BufferIndex, Positions.Offset, Positions.Length, PositionBytes, OutError))
                return false;
            for (int32 V = 0; V < Positions.Count; ++V)
            {
                const FVector Point = PreviewPosition(PositionBytes.GetData(), Positions, V, SceneBasis);
                if (!Point.ContainsNaN()) OutGeom.Bounds += Point;
            }
            OutGeom.VertexCount = static_cast<int32>(FMath::Min<int64>(MAX_int32,
                static_cast<int64>(OutGeom.VertexCount) + Positions.Count));

            if (Prim.TriCount == 0 || OutGeom.Edges.Num() > 3597) continue;
            const FPreviewAccessor& Indices = Prim.Indices;
            if (Indices.Count && !BufferSource.ReadSlice(Indices.BufferIndex, Indices.Offset, Indices.Length, IndexBytes, OutError))
                return false;
            const auto IndexAt = [&](int64 Index) -> uint32
            {
                if (!Indices.Count) return static_cast<uint32>(Index);
                const uint8* P = IndexBytes.GetData() + Index * Indices.Stride;
                if (Indices.ComponentType == 5121) return *P;
                if (Indices.ComponentType == 5123) return ReadComponent<uint16>(P);
                return ReadComponent<uint32>(P);
            };
            for (int64 T = 0; T < Prim.TriCount && OutGeom.Edges.Num() <= 3597; T += TriStep)
            {
                const int64 Base = Prim.Mode == 4 ? T * 3 : T;
                const uint32 IA = IndexAt(Prim.Mode == 6 ? 0 : Base);
                const uint32 IB = IndexAt(Base + 1);
                const uint32 IC = IndexAt(Base + 2);
                const uint32 VertexCount = static_cast<uint32>(Positions.Count);
                if (IA >= VertexCount || IB >= VertexCount || IC >= VertexCount) continue;
                const FVector A = PreviewPosition(PositionBytes.GetData(), Positions, IA, SceneBasis);
                const FVector B = PreviewPosition(PositionBytes.GetData(), Positions, IB, SceneBasis);
                const FVector C = PreviewPosition(PositionBytes.GetData(), Positions, IC, SceneBasis);
                if (A.ContainsNaN() || B.ContainsNaN() || C.ContainsNaN()) continue;
                OutGeom.Edges.Emplace(A, B);
                OutGeom.Edges.Emplace(B, C);
                OutGeom.Edges.Emplace(C, A);
            }
        }

        if (!OutGeom.Bounds.IsValid || OutGeom.Edges.Num() < 3)
        {
            OutError = FString::Printf(TEXT("Node '%s' produced no valid wireframe edges."), *TargetNodeName);
            return false;
        }
        return true;
    }

    static bool ExtractSingleNodeMesh(
        const FString& SourcePath,
        const FString& TargetNodeName,
        const bool bIsHumanoid,
        FNodePreviewGeometry& OutGeom,
        FString& OutError)
    {
        OutGeom = FNodePreviewGeometry();
        if (SourcePath.IsEmpty() || !FPaths::FileExists(SourcePath))
        {
            OutError = TEXT("Source model file does not exist.");
            return false;
        }
        if (TargetNodeName.IsEmpty())
        {
            OutError = TEXT("Node name is empty.");
            return false;
        }

        const FString Ext = FPaths::GetExtension(SourcePath).ToLower();
        if (Ext == TEXT("glb"))
        {
            TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*SourcePath));
            if (!Reader || Reader->TotalSize() < 20)
            {
                OutError = TEXT("Could not open GLB file for streaming preview.");
                return false;
            }
            uint32 Magic = 0, Version = 0, TotalLength = 0;
            uint32 JsonChunkLen = 0, JsonChunkType = 0;
            *Reader << Magic << Version << TotalLength << JsonChunkLen << JsonChunkType;
            constexpr uint32 GlbMagic = 0x46546C67u;
            constexpr uint32 JsonType = 0x4E4F534Au;
            constexpr uint32 BinType = 0x004E4942u;
            constexpr uint32 MaxJsonChunkBytes = 64u * 1024u * 1024u;
            if (Reader->IsError() || Version != 2 || TotalLength != Reader->TotalSize() || Magic != GlbMagic || JsonChunkType != JsonType || JsonChunkLen == 0 || JsonChunkLen > MaxJsonChunkBytes
                || static_cast<int64>(20) + static_cast<int64>(JsonChunkLen) > Reader->TotalSize())
            {
                OutError = TEXT("Invalid or unsupported GLB header/JSON chunk.");
                return false;
            }

            TArray<uint8> JsonBytes;
            JsonBytes.SetNumUninitialized(static_cast<int32>(JsonChunkLen));
            Reader->Serialize(JsonBytes.GetData(), JsonChunkLen);
            if (Reader->IsError())
            {
                OutError = TEXT("Failed to read the GLB JSON chunk.");
                return false;
            }

            int64 BinOffset = 0;
            int64 BinLen = 0;
            const int64 NextChunkPos = (static_cast<int64>(20) + static_cast<int64>(JsonChunkLen) + 3ll) & ~3ll;
            if (NextChunkPos + 8 <= Reader->TotalSize())
            {
                Reader->Seek(NextChunkPos);
                uint32 ChunkLen = 0, ChunkType = 0;
                *Reader << ChunkLen << ChunkType;
                if (ChunkType == BinType && NextChunkPos + 8 + static_cast<int64>(ChunkLen) <= Reader->TotalSize())
                {
                    BinOffset = NextChunkPos + 8;
                    BinLen = static_cast<int64>(ChunkLen);
                }
            }

            FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(JsonBytes.GetData()), JsonBytes.Num());
            TSharedPtr<FJsonObject> Root;
            const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(FString(Conv.Length(), Conv.Get()));
            if (!FJsonSerializer::Deserialize(JsonReader, Root) || !Root.IsValid())
            {
                OutError = TEXT("Failed to parse GLB JSON chunk.");
                return false;
            }

            FGltfBufferSource BufSrc;
            BufSrc.BaseDir = FPaths::GetPath(SourcePath);
            BufSrc.GlbReader = Reader.Get();
            BufSrc.GlbBinOffset = BinOffset;
            BufSrc.GlbBinLength = BinLen;
            return ExtractGltfNodeFromRoot(Root, BufSrc, FPaths::GetBaseFilename(SourcePath), TargetNodeName, bIsHumanoid, OutGeom, OutError);
        }

        if (Ext == TEXT("gltf"))
        {
            const int64 FileSize = IFileManager::Get().FileSize(*SourcePath);
            if (FileSize <= 0 || FileSize > 64ll * 1024 * 1024)
            {
                OutError = TEXT("glTF JSON file exceeds 64 MiB limit.");
                return false;
            }
            FString JsonText;
            if (!FFileHelper::LoadFileToString(JsonText, *SourcePath))
            {
                OutError = TEXT("Could not read glTF JSON file.");
                return false;
            }
            TSharedPtr<FJsonObject> Root;
            const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(JsonText);
            if (!FJsonSerializer::Deserialize(JsonReader, Root) || !Root.IsValid())
            {
                OutError = TEXT("Failed to parse glTF JSON.");
                return false;
            }
            FGltfBufferSource BufSrc;
            BufSrc.BaseDir = FPaths::GetPath(SourcePath);
            return ExtractGltfNodeFromRoot(Root, BufSrc, FPaths::GetBaseFilename(SourcePath), TargetNodeName, bIsHumanoid, OutGeom, OutError);
        }

        if (Ext == TEXT("obj"))
        {
            TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*SourcePath));
            if (!Reader)
            {
                OutError = TEXT("Could not open OBJ file.");
                return false;
            }
            TArray<FVector> Verts;
            TArray<FIntVector> Tris;
            bool bActiveGroup = MatchesNodeName(FPaths::GetBaseFilename(SourcePath), TargetNodeName);

            auto ProcessLine = [&](const FString& Line)
            {
                if (Line.StartsWith(TEXT("o ")) || Line.StartsWith(TEXT("g ")))
                {
                    bActiveGroup = MatchesNodeName(Line.Mid(2), TargetNodeName);
                }
                else if (Line.StartsWith(TEXT("v ")))
                {
                    TArray<FString> Parts;
                    Line.ParseIntoArrayWS(Parts);
                    if (Parts.Num() >= 4)
                    {
                        const double X = FCString::Atod(*Parts[1]) * 100.0;
                        const double Y = FCString::Atod(*Parts[2]) * 100.0;
                        const double Z = FCString::Atod(*Parts[3]) * 100.0;
                        Verts.Emplace(-Z, X, Y);
                    }
                }
                else if (bActiveGroup && Line.StartsWith(TEXT("f ")))
                {
                    TArray<FString> Parts;
                    Line.ParseIntoArrayWS(Parts);
                    TArray<int32> FaceIdx;
                    FaceIdx.Reserve(Parts.Num());
                    for (int32 K = 1; K < Parts.Num(); ++K)
                    {
                        FString VertTok = Parts[K];
                        int32 Slash = INDEX_NONE;
                        if (VertTok.FindChar(TEXT('/'), Slash)) VertTok.LeftInline(Slash);
                        int32 Idx = FCString::Atoi(*VertTok);
                        if (Idx < 0) Idx = Verts.Num() + Idx;
                        else Idx -= 1;
                        if (Verts.IsValidIndex(Idx)) FaceIdx.Add(Idx);
                    }
                    for (int32 K = 1; K + 1 < FaceIdx.Num(); ++K)
                    {
                        Tris.Emplace(FaceIdx[0], FaceIdx[K], FaceIdx[K + 1]);
                    }
                }
            };

            if (!ReadObjLines(*Reader, ProcessLine))
            {
                OutError = TEXT("OBJ read failed or a line exceeded the preview limit.");
                return false;
            }

            if (Tris.IsEmpty())
            {
                OutError = FString::Printf(TEXT("Node '%s' has no faces in OBJ file."), *TargetNodeName);
                return false;
            }
            for (const FIntVector& Tri : Tris)
            {
                OutGeom.Bounds += Verts[Tri.X];
                OutGeom.Bounds += Verts[Tri.Y];
                OutGeom.Bounds += Verts[Tri.Z];
            }
            OutGeom.VertexCount = Verts.Num();
            OutGeom.TriangleCount = Tris.Num();
            const int32 Step = FMath::Max(1, Tris.Num() / 1200);
            OutGeom.Edges.Reserve(3600);
            for (int32 I = 0; I < Tris.Num() && OutGeom.Edges.Num() <= 3597; I += Step)
            {
                const FVector& A = Verts[Tris[I].X];
                const FVector& B = Verts[Tris[I].Y];
                const FVector& C = Verts[Tris[I].Z];
                OutGeom.Edges.Emplace(A, B);
                OutGeom.Edges.Emplace(B, C);
                OutGeom.Edges.Emplace(C, A);
            }
            return OutGeom.Bounds.IsValid && OutGeom.Edges.Num() >= 3;
        }

        OutError = FString::Printf(TEXT("Per-node streaming preview supports .glb, .gltf, and .obj (got .%s)."), *Ext);
        return false;
    }
}

FString V3DNodeDiscovery::SyncModelNodes(const TArray<TSharedPtr<FV3DEditorDocument>>& Documents)
{
    TSharedPtr<FV3DEditorDocument> ConfigDoc;
    for (const auto& Doc : Documents)
    {
        if (Doc.IsValid() && Doc->Json.IsValid()
            && FPaths::GetCleanFilename(Doc->Path).Equals(TEXT("config.json"), ESearchCase::IgnoreCase))
        {
            ConfigDoc = Doc;
            break;
        }
    }

    auto MakeVecArr = [](const FVector& V)
    {
        TArray<TSharedPtr<FJsonValue>> Arr;
        Arr.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(V.X * 100.0) / 100.0));
        Arr.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(V.Y * 100.0) / 100.0));
        Arr.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(V.Z * 100.0) / 100.0));
        return Arr;
    };

    int32 AddedBiomes = 0;
    int32 AddedWaters = 0;
    int32 AddedWheels = 0;

    for (const auto& Doc : Documents)
    {
        if (!Doc.IsValid() || !Doc->Json.IsValid() || Doc->SourcePath.IsEmpty() || !FPaths::FileExists(Doc->SourcePath))
        {
            continue;
        }

        TArray<V3DNodeDiscovery::FDiscoveredNodeInfo> Nodes;
        V3DNodeDiscovery::ExtractModelMetadata(Doc->SourcePath, Nodes);
        if (Nodes.IsEmpty()) continue;

        FString DynamicType;
        Doc->Json->TryGetStringField(TEXT("DynamicType"), DynamicType);
        FString VehicleType;
        Doc->Json->TryGetStringField(TEXT("VehicleType"), VehicleType);
        const bool bIsVehicle = DynamicType.Equals(TEXT("Vehicle"), ESearchCase::IgnoreCase);

        for (const V3DNodeDiscovery::FDiscoveredNodeInfo& Node : Nodes)
        {
            const FSimulatorParsedNodeName Parsed = USimulatorNodeTokenLibrary::ParseNodeName(Node.FullName);

            // 1. ;BIOME nodes -> auto-populate config.json Biomes with Convex bounds & Weather/Wind/Fog defaults
            if (Parsed.HasEffectiveToken(TEXT("BIOME")) && ConfigDoc.IsValid() && ConfigDoc->Json.IsValid())
            {
                TArray<TSharedPtr<FJsonValue>> BiomesArr;
                const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
                if (ConfigDoc->Json->TryGetArrayField(TEXT("Biomes"), ExistingArr) && ExistingArr)
                {
                    BiomesArr = *ExistingArr;
                }

                TSharedPtr<FJsonObject> ExistingBiome;
                for (const TSharedPtr<FJsonValue>& Val : BiomesArr)
                {
                    if (!Val.IsValid() || Val->Type != EJson::Object) continue;
                    FString BName, BSrc;
                    Val->AsObject()->TryGetStringField(TEXT("Name"), BName);
                    Val->AsObject()->TryGetStringField(TEXT("SourceNode"), BSrc);
                    if (BSrc.Equals(Node.FullName, ESearchCase::IgnoreCase)
                        || BName.Equals(Node.BaseName, ESearchCase::IgnoreCase))
                    {
                        ExistingBiome = Val->AsObject();
                        break;
                    }
                }

                if (!ExistingBiome.IsValid())
                {
                    TSharedPtr<FJsonObject> BiomeObj = V3DProjectEditor::EntryTemplate(TEXT("Biomes"));
                    if (!BiomeObj.IsValid()) BiomeObj = MakeShared<FJsonObject>();
                    BiomeObj->SetStringField(TEXT("Name"), Node.BaseName);
                    BiomeObj->SetStringField(TEXT("Shape"), TEXT("Convex"));
                    BiomeObj->SetStringField(TEXT("SourceNode"), Node.FullName);
                    if (Node.bHasBounds)
                    {
                        BiomeObj->SetArrayField(TEXT("Min"), MakeVecArr(Node.BoundsMin));
                        BiomeObj->SetArrayField(TEXT("Max"), MakeVecArr(Node.BoundsMax));
                    }
                    BiomesArr.Add(MakeShared<FJsonValueObject>(BiomeObj));
                    ConfigDoc->Json->SetArrayField(TEXT("Biomes"), BiomesArr);
                    ConfigDoc->bDirty = true;
                    ++AddedBiomes;
                }
                else if (Node.bHasBounds)
                {
                    FString BSrc;
                    ExistingBiome->TryGetStringField(TEXT("SourceNode"), BSrc);
                    if (BSrc.IsEmpty())
                    {
                        ExistingBiome->SetStringField(TEXT("SourceNode"), Node.FullName);
                        ExistingBiome->SetStringField(TEXT("Shape"), TEXT("Convex"));
                        ExistingBiome->SetArrayField(TEXT("Min"), MakeVecArr(Node.BoundsMin));
                        ExistingBiome->SetArrayField(TEXT("Max"), MakeVecArr(Node.BoundsMax));
                        ConfigDoc->bDirty = true;
                    }
                }
                // Remove any stale ;BIOME entry from model MeshData (managed in Biomes region settings).
                const TSharedPtr<FJsonObject>* MeshDataPtr = nullptr;
                if (Doc->Json->TryGetObjectField(TEXT("MeshData"), MeshDataPtr) && MeshDataPtr && MeshDataPtr->IsValid()
                    && (*MeshDataPtr)->HasField(Node.BaseName))
                {
                    (*MeshDataPtr)->RemoveField(Node.BaseName);
                    Doc->bDirty = true;
                }
            }

            // 2. ;WATER nodes -> auto-populate config.json Waters region (NOT model MeshData)
            if (Parsed.HasEffectiveToken(TEXT("WATER")) && ConfigDoc.IsValid() && ConfigDoc->Json.IsValid())
            {
                TArray<TSharedPtr<FJsonValue>> WatersArr;
                const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
                if (ConfigDoc->Json->TryGetArrayField(TEXT("Waters"), ExistingArr) && ExistingArr)
                {
                    WatersArr = *ExistingArr;
                }

                TSharedPtr<FJsonObject> ExistingWater;
                for (const TSharedPtr<FJsonValue>& Val : WatersArr)
                {
                    if (!Val.IsValid() || Val->Type != EJson::Object) continue;
                    FString WName, WSrc;
                    Val->AsObject()->TryGetStringField(TEXT("Name"), WName);
                    Val->AsObject()->TryGetStringField(TEXT("SourceNode"), WSrc);
                    if (WSrc.Equals(Node.FullName, ESearchCase::IgnoreCase)
                        || WName.Equals(Node.BaseName, ESearchCase::IgnoreCase))
                    {
                        ExistingWater = Val->AsObject();
                        break;
                    }
                }

                if (!ExistingWater.IsValid())
                {
                    TSharedPtr<FJsonObject> WaterObj = V3DProjectEditor::EntryTemplate(TEXT("Waters"));
                    if (!WaterObj.IsValid()) WaterObj = MakeShared<FJsonObject>();
                    WaterObj->SetStringField(TEXT("Name"), Node.BaseName);
                    WaterObj->SetStringField(TEXT("Shape"), TEXT("Convex"));
                    WaterObj->SetStringField(TEXT("SourceNode"), Node.FullName);
                    if (Node.bHasBounds)
                    {
                        WaterObj->SetArrayField(TEXT("Min"), MakeVecArr(Node.BoundsMin));
                        WaterObj->SetArrayField(TEXT("Max"), MakeVecArr(Node.BoundsMax));
                        WaterObj->SetNumberField(TEXT("WaterLevel"), FMath::RoundToDouble(Node.BoundsMax.Z * 100.0) / 100.0);
                    }
                    WatersArr.Add(MakeShared<FJsonValueObject>(WaterObj));
                    ConfigDoc->Json->SetArrayField(TEXT("Waters"), WatersArr);
                    ConfigDoc->bDirty = true;
                    ++AddedWaters;
                }
                else if (Node.bHasBounds)
                {
                    FString WSrc;
                    ExistingWater->TryGetStringField(TEXT("SourceNode"), WSrc);
                    if (WSrc.IsEmpty())
                    {
                        ExistingWater->SetStringField(TEXT("SourceNode"), Node.FullName);
                        ExistingWater->SetStringField(TEXT("Shape"), TEXT("Convex"));
                        ExistingWater->SetArrayField(TEXT("Min"), MakeVecArr(Node.BoundsMin));
                        ExistingWater->SetArrayField(TEXT("Max"), MakeVecArr(Node.BoundsMax));
                        ExistingWater->SetNumberField(TEXT("WaterLevel"), FMath::RoundToDouble(Node.BoundsMax.Z * 100.0) / 100.0);
                        ConfigDoc->bDirty = true;
                    }
                }
                // Remove any stale ;WATER entry from model MeshData (managed in Waters region settings).
                const TSharedPtr<FJsonObject>* MeshDataPtr = nullptr;
                if (Doc->Json->TryGetObjectField(TEXT("MeshData"), MeshDataPtr) && MeshDataPtr && MeshDataPtr->IsValid()
                    && (*MeshDataPtr)->HasField(Node.BaseName))
                {
                    (*MeshDataPtr)->RemoveField(Node.BaseName);
                    Doc->bDirty = true;
                }
            }

            // 3. ;WHEEL nodes on Vehicle models -> auto-register in WheelMeshNames
            if (bIsVehicle && Parsed.HasEffectiveToken(TEXT("WHEEL")))
            {
                const TCHAR* TuningKey = VehicleType.Equals(TEXT("Train"), ESearchCase::IgnoreCase)
                    ? TEXT("TrainTuning") : TEXT("VehicleTuning");
                const TSharedPtr<FJsonObject>* TunePtr = nullptr;
                TSharedPtr<FJsonObject> TuneObj;
                if (Doc->Json->TryGetObjectField(TuningKey, TunePtr) && TunePtr && TunePtr->IsValid())
                {
                    TuneObj = *TunePtr;
                }
                else
                {
                    TuneObj = MakeShared<FJsonObject>();
                    Doc->Json->SetObjectField(TuningKey, TuneObj);
                }
                TArray<TSharedPtr<FJsonValue>> WheelsArr;
                const TArray<TSharedPtr<FJsonValue>>* ExistingWheels = nullptr;
                bool bAlreadyListed = false;
                if (TuneObj->TryGetArrayField(TEXT("WheelMeshNames"), ExistingWheels) && ExistingWheels)
                {
                    for (const TSharedPtr<FJsonValue>& WVal : *ExistingWheels)
                    {
                        FString WName;
                        if (WVal.IsValid() && WVal->TryGetString(WName))
                        {
                            if (WName.Equals(Node.FullName, ESearchCase::IgnoreCase)
                                || WName.Equals(Node.BaseName, ESearchCase::IgnoreCase))
                            {
                                bAlreadyListed = true;
                            }
                            if (!WName.IsEmpty()) WheelsArr.Add(WVal);
                        }
                    }
                }
                if (!bAlreadyListed)
                {
                    WheelsArr.Add(MakeShared<FJsonValueString>(Node.BaseName));
                    TuneObj->SetArrayField(TEXT("WheelMeshNames"), WheelsArr);
                    Doc->bDirty = true;
                    ++AddedWheels;
                }
            }
        }
    }

    if (AddedBiomes == 0 && AddedWaters == 0 && AddedWheels == 0)
        return TEXT("All ;BIOME, ;WATER, and ;WHEEL nodes are already synced.");
    return FString::Printf(TEXT("Auto-synced from 3D files: %d biome(s), %d water bound(s), %d wheel(s)."),
        AddedBiomes, AddedWaters, AddedWheels);
}


void UProjectEditorWidget::ResetDiscoveryCaches()
{
    // Refresh invalidates both content and path identity, including an in-flight rescan
    // of the same file. A late completion must never replace the newer snapshot.
    ++NodeNamesGeneration;
    bLoadingNodeNames = false;
    bPreviewAfterNodeScan = false;
    CachedNodeNamesSourcePath.Reset();
    CachedModelNodeNames.Empty();
    if (MaterialScanCancellation) MaterialScanCancellation->Store(true);
    MaterialScanCancellation.Reset();
    CachedMaterialsScopeKey.Reset();
    CachedMaterials.Empty();
    NodeSearchResultsBox.Reset();
    MaterialSearchResultsBox.Reset();
    V3SAutocompleteBox.Reset();
    V3SProjectGlbPaths.Empty();
    V3SGlbMeshCache.Empty();
    V3SGlbMeshLoading.Empty();
    ++V3SAutocompleteGen;
}

void UProjectEditorWidget::EnsureModelNodeNamesLoaded(const FString& SourcePath)
{
    if (CachedNodeNamesSourcePath == SourcePath) return;
    CachedNodeNamesSourcePath = SourcePath;
    CachedModelNodeNames.Empty();
    const uint64 Generation = ++NodeNamesGeneration;
    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    bLoadingNodeNames = FSafeFileIO::RunTrackedWorker([Weak, Generation, SourcePath]
    {
        TArray<FString> Names;
        V3DNodeDiscovery::ExtractModelNodeNames(SourcePath, Names);
        FSafeFileIO::DispatchTrackedGameThread([Weak, Generation, SourcePath, Names = MoveTemp(Names)]() mutable
        {
            UProjectEditorWidget* Self = Weak.Get();
            if (!Self || Self->NodeNamesGeneration != Generation) return;
            Self->bLoadingNodeNames = false;
            Self->CachedModelNodeNames = MoveTemp(Names);
            if (!Self->Current || Self->Current->SourcePath != SourcePath) return;
            Self->RebuildNodeSearchResults();
            if (Self->bPreviewAfterNodeScan)
            {
                Self->bPreviewAfterNodeScan = false;
                Self->StartPreview();
            }
        });
    });
    if (!bLoadingNodeNames) CachedNodeNamesSourcePath.Reset();
}

void UProjectEditorWidget::RebuildNodeSearchResults()
{
    using namespace V3DEditorUI;
    if (!NodeSearchResultsBox.IsValid() || !Current || !Current->Json)
    {
        return;
    }

    NodeSearchResultsBox->ClearChildren();
    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();

    const TSharedPtr<FJsonObject>* MeshDataPtr = nullptr;
    TSharedPtr<FJsonObject> MeshDataObj;
    if (Current->Json->TryGetObjectField(TEXT("MeshData"), MeshDataPtr) && MeshDataPtr && MeshDataPtr->IsValid())
    {
        MeshDataObj = *MeshDataPtr;
    }

    const FString Query = NodeSearchQuery.TrimStartAndEnd();
    TArray<FString> Matches;
    constexpr int32 ResultLimit = 60;
    int32 MatchCount = 0;
    Matches.Reserve(FMath::Min(ResultLimit, CachedModelNodeNames.Num()));
    for (const FString& Name : CachedModelNodeNames)
    {
        if (Query.IsEmpty() || Name.Contains(Query, ESearchCase::IgnoreCase))
        {
            ++MatchCount;
            if (Matches.Num() < ResultLimit) Matches.Add(Name);
        }
    }

    const int32 TotalCount = CachedModelNodeNames.Num();
    const int32 ShowLimit = Matches.Num();

    NodeSearchResultsBox->AddSlot().AutoHeight().Padding(2, 2, 2, 6)
    [
        SNew(STextBlock)
        .TextStyle(&EditorTextStyle)
        .ColorAndOpacity(FSlateColor(Palette.Muted))
        .Text(Text(bLoadingNodeNames ? FString(TEXT("Reading model node names...")) : TotalCount > 0
            ? FString::Printf(TEXT("Nodes found: %d / %d (INST / WATER / BIOME excluded)"), MatchCount, TotalCount)
            : TEXT("No embedded node names found (type a node name above and click + Add Custom Node).")))
    ];

    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    for (int32 I = 0; I < ShowLimit; ++I)
    {
        const FString NodeName = Matches[I];
        const bool bConfigured = MeshDataObj.IsValid() && MeshDataObj->HasField(NodeName);

        FString CurDynType, CurVehType;
        Current->Json->TryGetStringField(TEXT("DynamicType"), CurDynType);
        Current->Json->TryGetStringField(TEXT("VehicleType"), CurVehType);
        const bool bIsVehicleDoc = CurDynType == TEXT("Vehicle");
        const FString TuningKey = (CurVehType == TEXT("Train")) ? TEXT("TrainTuning") : TEXT("VehicleTuning");

        bool bIsWheel = false;
        if (bIsVehicleDoc)
        {
            const TSharedPtr<FJsonObject>* TuneObjPtr = nullptr;
            if (Current->Json->TryGetObjectField(TuningKey, TuneObjPtr) && TuneObjPtr && TuneObjPtr->IsValid())
            {
                const TArray<TSharedPtr<FJsonValue>>* WheelArr = nullptr;
                if ((*TuneObjPtr)->TryGetArrayField(TEXT("WheelMeshNames"), WheelArr) && WheelArr)
                {
                    for (const TSharedPtr<FJsonValue>& WVal : *WheelArr)
                    {
                        if (WVal.IsValid() && WVal->Type == EJson::String
                            && WVal->AsString().Equals(NodeName, ESearchCase::IgnoreCase))
                        {
                            bIsWheel = true;
                            break;
                        }
                    }
                }
            }
        }

        FString NodeDisplay = NodeName;
        if (bIsWheel) NodeDisplay += TEXT("  [Wheel]");
        if (bConfigured) NodeDisplay += TEXT("  [Configured]");

        auto RowHBox = SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
            [
                SNew(STextBlock)
                .TextStyle(&EditorTextStyle)
                .ColorAndOpacity(FSlateColor((bConfigured || bIsWheel) ? Palette.Text : Palette.Muted))
                .Text(Text(NodeDisplay))
            ];

        if (bIsVehicleDoc)
        {
            RowHBox->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
            [
                MakeEditorButton(bIsWheel ? TEXT("- Wheel") : TEXT("+ Wheel"), [WeakSelf, NodeName, bIsWheel, TuningKey]
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Self->bBusy || !Self->Current || !Self->Current->Json) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    Self->Remember();
                    const TSharedPtr<FJsonObject>* TunePtr = nullptr;
                    TSharedPtr<FJsonObject> TuneObj;
                    if (Self->Current->Json->TryGetObjectField(TuningKey, TunePtr) && TunePtr && TunePtr->IsValid())
                    {
                        TuneObj = *TunePtr;
                    }
                    else
                    {
                        TuneObj = MakeShared<FJsonObject>();
                        Self->Current->Json->SetObjectField(TuningKey, TuneObj);
                    }
                    TArray<TSharedPtr<FJsonValue>> UpdatedWheels;
                    const TArray<TSharedPtr<FJsonValue>>* ExistingWheels = nullptr;
                    if (TuneObj->TryGetArrayField(TEXT("WheelMeshNames"), ExistingWheels) && ExistingWheels)
                    {
                        for (const TSharedPtr<FJsonValue>& Val : *ExistingWheels)
                        {
                            if (!Val.IsValid() || Val->Type != EJson::String) continue;
                            if (bIsWheel && Val->AsString().Equals(NodeName, ESearchCase::IgnoreCase)) continue;
                            UpdatedWheels.Add(Val);
                        }
                    }
                    if (!bIsWheel)
                    {
                        UpdatedWheels.Add(MakeShared<FJsonValueString>(NodeName));
                    }
                    TuneObj->SetArrayField(TEXT("WheelMeshNames"), UpdatedWheels);
                    Self->Message = bIsWheel
                        ? FString::Printf(TEXT("Removed wheel '%s' from %s.WheelMeshNames"), *NodeName, *TuningKey)
                        : FString::Printf(TEXT("Added wheel '%s' to %s.WheelMeshNames"), *NodeName, *TuningKey);
                    Self->Changed();
                })
            ];
        }

        const bool bIsPreviewedNode = !FocusedPreviewNode.IsEmpty() && NodeName.Equals(FocusedPreviewNode, ESearchCase::IgnoreCase);
        RowHBox->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
        [
            MakeEditorButton(bIsPreviewedNode ? TEXT("Previewing") : TEXT("Preview"), [WeakSelf, NodeName]
            {
                if (UProjectEditorWidget* Self = WeakSelf.Get())
                {
                    Self->StartNodePreview(NodeName);
                }
            })
        ];

        RowHBox->AddSlot().AutoWidth().VAlign(VAlign_Center)
        [
            MakeEditorButton(bConfigured ? TEXT("Remove") : TEXT("+ Add Settings"), [WeakSelf, NodeName, bConfigured]
                        {
                            UProjectEditorWidget* Self = WeakSelf.Get();
                            if (!Self || Self->bBusy || !Self->Current || !Self->Current->Json) return;
                            if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                            Self->Remember();
                            const TSharedPtr<FJsonObject>* ExistingMap = nullptr;
                            TSharedPtr<FJsonObject> MapObj;
                            if (Self->Current->Json->TryGetObjectField(TEXT("MeshData"), ExistingMap) && ExistingMap && ExistingMap->IsValid())
                            {
                                MapObj = *ExistingMap;
                            }
                            else
                            {
                                MapObj = MakeShared<FJsonObject>();
                                Self->Current->Json->SetObjectField(TEXT("MeshData"), MapObj);
                            }
                            if (bConfigured)
                            {
                                MapObj->RemoveField(NodeName);
                                Self->Message = TEXT("Removed node settings: ") + NodeName;
                            }
                            else
                            {
                                MapObj->SetObjectField(NodeName, V3DProjectEditor::EntryTemplate(TEXT("MeshData")));
                                Self->Message = TEXT("Added node settings (Collision/Lights): ") + NodeName;
                            }
                            Self->Changed();
                        })
        ];

        NodeSearchResultsBox->AddSlot().AutoHeight().Padding(0, 0, 0, 4)
        [
            SNew(SBorder)
            .BorderImage(&EditorCardOuterBrush)
            .BorderBackgroundColor(CardBorderColor(bDarkMode, !(bConfigured || bIsWheel)))
            .Padding(1.f)
            [
                SNew(SBorder)
                .BorderImage(&EditorCardInnerBrush)
                .BorderBackgroundColor(CardFillColor(Palette, bDarkMode, I, !(bConfigured || bIsWheel)))
                .Padding(FMargin(8.f, 4.f))
                [
                    RowHBox
                ]
            ]
        ];
    }

    if (MatchCount > ShowLimit)
    {
        NodeSearchResultsBox->AddSlot().AutoHeight().Padding(2, 4, 2, 2)
        [
            SNew(STextBlock)
            .TextStyle(&EditorTextStyle)
            .ColorAndOpacity(FSlateColor(Palette.Muted))
            .Text(Text(FString::Printf(TEXT("... %d more matches. Refine search to narrow results."), MatchCount - ShowLimit)))
        ];
    }
}

void UProjectEditorWidget::AddNodeSettingsSection(const TSharedRef<SVerticalBox>& Box)
{
    using namespace V3DEditorUI;
    if (!Current || !Current->Json || Current->SourcePath.IsEmpty())
    {
        return;
    }

    FString AssetType;
    Current->Json->TryGetStringField(TEXT("AssetType"), AssetType);
    const FString Ext = FPaths::GetExtension(Current->SourcePath).ToLower();
    const bool bIsModelFile = Ext == TEXT("glb") || Ext == TEXT("gltf") || Ext == TEXT("fbx") || Ext == TEXT("obj") || Ext == TEXT("stl");
    if (!bIsModelFile || (!AssetType.IsEmpty() && AssetType != TEXT("Model")))
    {
        return;
    }

    EnsureModelNodeNamesLoaded(Current->SourcePath);

    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();
    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);

    auto SearchBox = SNew(SEditableTextBox)
        .Style(&EditorInputStyle)
        .Text(Text(NodeSearchQuery))
        .HintText(Text(TEXT("Search node name for MeshData (INST / WATER / BIOME excluded)...")))
        .OnTextChanged_Lambda([WeakSelf](const FText& NewText)
        {
            if (UProjectEditorWidget* Self = WeakSelf.Get())
            {
                Self->NodeSearchQuery = NewText.ToString();
                Self->RebuildNodeSearchResults();
            }
        });

    NodeSearchResultsBox = SNew(SVerticalBox);
    RebuildNodeSearchResults();

    auto SectionBody = SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
        [
            SNew(STextBlock)
            .TextStyle(&EditorTextStyle)
            .ColorAndOpacity(FSlateColor(Palette.Text))
            .Text(Text(TEXT("Node Settings (Collision / Colliders / Lights) — MeshData")))
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)[SearchBox]
            + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
            [
                MakeEditorButton(TEXT("+ Add Custom Node"), [WeakSelf]
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Self->bBusy || !Self->Current || !Self->Current->Json) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    const FString RawName = Self->NodeSearchQuery.TrimStartAndEnd();
                    const FSimulatorParsedNodeName Parsed = USimulatorNodeTokenLibrary::ParseNodeName(RawName);
                    if (RawName.IsEmpty()
                        || V3DNodeDiscovery::IsManagedNode(Parsed))
                    {
                        Self->Message = TEXT("Enter a non-empty mesh name (INST/WATER/BIOME are managed automatically in Region settings).");
                        return;
                    }
                    const FString CleanName = Parsed.BaseName.TrimStartAndEnd();
                    if (CleanName.IsEmpty()) return;
                    Self->Remember();
                    const TSharedPtr<FJsonObject>* ExistingMap = nullptr;
                    TSharedPtr<FJsonObject> MapObj;
                    if (Self->Current->Json->TryGetObjectField(TEXT("MeshData"), ExistingMap) && ExistingMap && ExistingMap->IsValid())
                    {
                        MapObj = *ExistingMap;
                    }
                    else
                    {
                        MapObj = MakeShared<FJsonObject>();
                        Self->Current->Json->SetObjectField(TEXT("MeshData"), MapObj);
                    }
                    if (!MapObj->HasField(CleanName))
                    {
                        MapObj->SetObjectField(CleanName, V3DProjectEditor::EntryTemplate(TEXT("MeshData")));
                        Self->Message = TEXT("Added node settings: ") + CleanName;
                        Self->Changed();
                    }
                    else
                    {
                        Self->Message = TEXT("Node settings already exist for: ") + CleanName;
                    }
                })
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                MakeEditorButton(TEXT("Rescan"), [WeakSelf]
                {
                    if (UProjectEditorWidget* Self = WeakSelf.Get())
                    {
                        Self->CachedNodeNamesSourcePath.Reset();
                        if (Self->Current) Self->EnsureModelNodeNamesLoaded(Self->Current->SourcePath);
                        Self->RebuildNodeSearchResults();
                    }
                })
            ]
        ]
        + SVerticalBox::Slot().AutoHeight()
        [
            SNew(SBox).MaxDesiredHeight(180.f)
            [
                SNew(SScrollBox)
                .ScrollBarVisibility(EVisibility::Visible)
                .ScrollBarAlwaysVisible(true)
                .ScrollBarThickness(FVector2D(10.0f, 10.0f))
                .ConsumeMouseWheel(EConsumeMouseWheel::Always)
                .AllowOverscroll(EAllowOverscroll::No)
                + SScrollBox::Slot()[NodeSearchResultsBox.ToSharedRef()]
            ]
        ];

    Box->AddSlot().AutoHeight().Padding(0, 0, 0, 10)
    [
        SNew(SBorder)
        .BorderImage(&EditorCardOuterBrush)
        .BorderBackgroundColor(CardBorderColor(bDarkMode, true))
        .Padding(1.f)
        [
            SNew(SBorder)
            .BorderImage(&EditorCardInnerBrush)
            .BorderBackgroundColor(Palette.Panel)
            .Padding(FMargin(10.f, 8.f))
            [
                SectionBody
            ]
        ]
    ];
}

struct FV3DMaterialEntry
{
    FString KeyName;
    FString TextureName;
    FString DisplayLabel;
    FString SearchText;
    bool bIsTerrainLayer = false;
    bool bIsFoliageDefault = false;
};

namespace V3DMaterialDiscovery
{
    static void RegisterMaterialName(
        const FString& RawName,
        const FString& TextureHint,
        TMap<FString, TSharedPtr<FV3DMaterialEntry>>& OutMap)
    {
        const FString Trimmed = RawName.TrimStartAndEnd();
        if (Trimmed.IsEmpty()) return;
        if (Trimmed.Equals(TEXT("V3D.TerrainPalette"), ESearchCase::IgnoreCase)
            || Trimmed.Equals(TEXT("V3D.Impostor"), ESearchCase::IgnoreCase))
        {
            return;
        }

        const FString Normalized = FV3DMaterialAssetReferences::NormalizeMaterialName(Trimmed);

        // Reserved foliage materials are treated as a single default material entry ("foliage").
        if (Normalized == TEXT("foliage") || Normalized.EndsWith(TEXT(".foliage")))
        {
            const FString DedupKey = TEXT("foliage");
            if (!OutMap.Contains(DedupKey))
            {
                auto Entry = MakeShared<FV3DMaterialEntry>();
                Entry->KeyName = TEXT("foliage");
                Entry->DisplayLabel = TEXT("foliage  [Foliage (Default)]");
                Entry->SearchText = TEXT("foliage default");
                Entry->bIsFoliageDefault = true;
                OutMap.Add(DedupKey, MoveTemp(Entry));
            }
            return;
        }

        // Reserved terrain materials (*.terrain) are listed individually per terrain texture/layer.
        if (V3DTerrain::IsTerrainName(Trimmed))
        {
            const FString DedupKey = Trimmed.ToLower();
            TSharedPtr<FV3DMaterialEntry>* Existing = OutMap.Find(DedupKey);
            if (Existing && Existing->IsValid())
            {
                if ((*Existing)->TextureName.IsEmpty() && !TextureHint.IsEmpty())
                {
                    (*Existing)->TextureName = TextureHint;
                    (*Existing)->DisplayLabel = FString::Printf(TEXT("%s  [Terrain Texture: %s]"), *Trimmed, *TextureHint);
                    (*Existing)->SearchText = Trimmed + TEXT(" ") + TextureHint + TEXT(" terrain texture");
                }
                return;
            }

            auto Entry = MakeShared<FV3DMaterialEntry>();
            Entry->KeyName = Trimmed;
            Entry->TextureName = TextureHint;
            Entry->bIsTerrainLayer = true;
            Entry->DisplayLabel = TextureHint.IsEmpty()
                ? (Trimmed + TEXT("  [Terrain Texture]"))
                : FString::Printf(TEXT("%s  [Terrain Texture: %s]"), *Trimmed, *TextureHint);
            Entry->SearchText = Trimmed + TEXT(" ") + TextureHint + TEXT(" terrain texture");
            OutMap.Add(DedupKey, MoveTemp(Entry));
            return;
        }

        // Regular material
        const FString DedupKey = Trimmed.ToLower();
        if (!OutMap.Contains(DedupKey))
        {
            auto Entry = MakeShared<FV3DMaterialEntry>();
            Entry->KeyName = Trimmed;
            Entry->TextureName = TextureHint;
            Entry->DisplayLabel = Trimmed;
            Entry->SearchText = Trimmed + (TextureHint.IsEmpty() ? FString() : (TEXT(" ") + TextureHint));
            OutMap.Add(DedupKey, MoveTemp(Entry));
        }
    }

    static FString ResolveBaseColorTextureName(
        const TSharedPtr<FJsonObject>& MatObj,
        const TArray<TSharedPtr<FJsonValue>>* TexturesArr,
        const TArray<TSharedPtr<FJsonValue>>* ImagesArr)
    {
        if (!MatObj.IsValid() || !TexturesArr || !ImagesArr) return FString();
        const TSharedPtr<FJsonObject>* PbrObj = nullptr;
        if (!MatObj->TryGetObjectField(TEXT("pbrMetallicRoughness"), PbrObj) || !PbrObj || !PbrObj->IsValid()) return FString();
        const TSharedPtr<FJsonObject>* BaseTexObj = nullptr;
        if (!(*PbrObj)->TryGetObjectField(TEXT("baseColorTexture"), BaseTexObj) || !BaseTexObj || !BaseTexObj->IsValid()) return FString();

        double TexIdxNum = -1.0;
        if (!(*BaseTexObj)->TryGetNumberField(TEXT("index"), TexIdxNum)) return FString();
        const int32 TexIdx = FMath::FloorToInt(TexIdxNum);
        if (!TexturesArr->IsValidIndex(TexIdx) || !(*TexturesArr)[TexIdx].IsValid() || (*TexturesArr)[TexIdx]->Type != EJson::Object) return FString();

        const TSharedPtr<FJsonObject> TexObj = (*TexturesArr)[TexIdx]->AsObject();
        double SrcIdxNum = -1.0;
        if (!TexObj.IsValid() || !TexObj->TryGetNumberField(TEXT("source"), SrcIdxNum)) return FString();
        const int32 ImgIdx = FMath::FloorToInt(SrcIdxNum);
        if (!ImagesArr->IsValidIndex(ImgIdx) || !(*ImagesArr)[ImgIdx].IsValid() || (*ImagesArr)[ImgIdx]->Type != EJson::Object) return FString();

        const TSharedPtr<FJsonObject> ImgObj = (*ImagesArr)[ImgIdx]->AsObject();
        if (!ImgObj.IsValid()) return FString();

        FString ImgName;
        if (ImgObj->TryGetStringField(TEXT("name"), ImgName) && !ImgName.TrimStartAndEnd().IsEmpty())
        {
            return ImgName.TrimStartAndEnd();
        }
        FString ImgUri;
        if (ImgObj->TryGetStringField(TEXT("uri"), ImgUri) && !ImgUri.StartsWith(TEXT("data:"), ESearchCase::IgnoreCase))
        {
            return FPaths::GetBaseFilename(ImgUri);
        }
        return FString();
    }

    static void ExtractMaterialsFromGltfJsonText(
        const FString& JsonText,
        TMap<FString, TSharedPtr<FV3DMaterialEntry>>& OutMap)
    {
        TSharedPtr<FJsonObject> Root;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
        if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid()) return;

        const TArray<TSharedPtr<FJsonValue>>* MaterialsArr = nullptr;
        if (!Root->TryGetArrayField(TEXT("materials"), MaterialsArr) || !MaterialsArr) return;

        const TArray<TSharedPtr<FJsonValue>>* TexturesArr = nullptr;
        Root->TryGetArrayField(TEXT("textures"), TexturesArr);
        const TArray<TSharedPtr<FJsonValue>>* ImagesArr = nullptr;
        Root->TryGetArrayField(TEXT("images"), ImagesArr);

        for (const TSharedPtr<FJsonValue>& Val : *MaterialsArr)
        {
            if (!Val.IsValid() || Val->Type != EJson::Object) continue;
            const TSharedPtr<FJsonObject> MatObj = Val->AsObject();
            if (!MatObj.IsValid()) continue;
            FString MatName;
            if (!MatObj->TryGetStringField(TEXT("name"), MatName)) continue;
            const FString TexName = ResolveBaseColorTextureName(MatObj, TexturesArr, ImagesArr);
            RegisterMaterialName(MatName, TexName, OutMap);
        }
    }

    static void CollectMaterialsFromSourceFile(
        const FString& SourcePath,
        TMap<FString, TSharedPtr<FV3DMaterialEntry>>& OutMap)
    {
        if (SourcePath.IsEmpty() || !FPaths::FileExists(SourcePath)) return;
        const FString Ext = FPaths::GetExtension(SourcePath).ToLower();

        if (Ext == TEXT("glb") || Ext == TEXT("gltf"))
        {
            FString Json;
            if (V3DNodeDiscovery::ReadModelJson(SourcePath, Ext, 32u * 1024 * 1024, Json))
                ExtractMaterialsFromGltfJsonText(Json, OutMap);
        }
        else if (Ext == TEXT("obj"))
        {
            TUniquePtr<FArchive> File(IFileManager::Get().CreateFileReader(*SourcePath));
            if (File && File->TotalSize() <= 64ll * 1024 * 1024)
            {
                TSet<FString> Materials;
                if (V3DNodeDiscovery::ReadObjLines(*File, [&](const FString& Line)
                {
                    if (Line.StartsWith(TEXT("usemtl "))) Materials.Add(Line.Mid(7));
                }))
                {
                    for (const FString& Name : Materials) RegisterMaterialName(Name, FString(), OutMap);
                }
            }
        }
    }

    static FString FindMappedSurface(const TSharedPtr<FJsonObject>& SoundsJson, const FString& MaterialKey)
    {
        if (!SoundsJson.IsValid()) return FString();
        const TArray<TSharedPtr<FJsonValue>>* Mappings = nullptr;
        if (!SoundsJson->TryGetArrayField(TEXT("MaterialPhysicalMappings"), Mappings) || !Mappings) return FString();
        for (const TSharedPtr<FJsonValue>& EntryVal : *Mappings)
        {
            if (!EntryVal.IsValid() || EntryVal->Type != EJson::Object) continue;
            const TSharedPtr<FJsonObject> Obj = EntryVal->AsObject();
            FString MatStr, SurfStr;
            if (Obj.IsValid() && Obj->TryGetStringField(TEXT("Material"), MatStr)
                && MatStr.Equals(MaterialKey, ESearchCase::IgnoreCase))
            {
                Obj->TryGetStringField(TEXT("PhysicalMaterial"), SurfStr);
                return SurfStr;
            }
        }
        return FString();
    }

    static bool SetOrRemoveMaterialMapping(
        const TSharedPtr<FJsonObject>& SoundsJson,
        const FString& MaterialKey,
        const FString& SurfaceName,
        const bool bRemove)
    {
        if (!SoundsJson.IsValid() || MaterialKey.IsEmpty()) return false;
        TArray<TSharedPtr<FJsonValue>> Updated;
        const TArray<TSharedPtr<FJsonValue>>* Existing = nullptr;
        if (SoundsJson->TryGetArrayField(TEXT("MaterialPhysicalMappings"), Existing) && Existing)
        {
            Updated = *Existing;
        }

        bool bFound = false;
        for (int32 Idx = Updated.Num() - 1; Idx >= 0; --Idx)
        {
            if (!Updated[Idx].IsValid() || Updated[Idx]->Type != EJson::Object) continue;
            const TSharedPtr<FJsonObject> Obj = Updated[Idx]->AsObject();
            FString MatStr;
            if (Obj.IsValid() && Obj->TryGetStringField(TEXT("Material"), MatStr)
                && MatStr.Equals(MaterialKey, ESearchCase::IgnoreCase))
            {
                bFound = true;
                if (bRemove)
                {
                    Updated.RemoveAt(Idx);
                }
                else
                {
                    Obj->SetStringField(TEXT("PhysicalMaterial"), SurfaceName);
                }
            }
        }

        if (!bRemove && !bFound)
        {
            auto NewEntry = MakeShared<FJsonObject>();
            NewEntry->SetStringField(TEXT("Material"), MaterialKey);
            NewEntry->SetStringField(TEXT("PhysicalMaterial"), SurfaceName.IsEmpty() ? TEXT("SurfaceName") : SurfaceName);
            Updated.Add(MakeShared<FJsonValueObject>(NewEntry));
        }

        SoundsJson->SetArrayField(TEXT("MaterialPhysicalMappings"), Updated);
        return true;
    }
}

TSharedPtr<FV3DEditorDocument> UProjectEditorWidget::FindSoundsDocument() const
{
    for (const TSharedPtr<FV3DEditorDocument>& Doc : Documents)
    {
        if (Doc.IsValid() && Doc->Path.EndsWith(TEXT("scripts/sounds.json"), ESearchCase::IgnoreCase))
        {
            return Doc;
        }
    }
    return nullptr;
}

TSharedPtr<FV3DEditorDocument> UProjectEditorWidget::FindMaterialsDocument() const
{
    for (const TSharedPtr<FV3DEditorDocument>& Doc : Documents)
    {
        if (Doc.IsValid() && Doc->Path.EndsWith(TEXT("scripts/physmaterials.json"), ESearchCase::IgnoreCase))
        {
            return Doc;
        }
    }
    return nullptr;
}

void UProjectEditorWidget::CollectPhysicalMaterialNames(TArray<FString>& OutSortedNames) const
{
    OutSortedNames.Reset();
    TSet<FString> Unique;
    // Always expose the program's built-in Default physical material plus any AssetRegistry built-ins.
    Unique.Add(TEXT("Default"));
    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        for (const auto& Pair : Registry->BuiltinPhysicalMaterials)
        {
            if (!Pair.Key.TrimStartAndEnd().IsEmpty()) Unique.Add(Pair.Key);
        }
    }
    if (const TSharedPtr<FV3DEditorDocument> Doc = FindMaterialsDocument(); Doc.IsValid() && Doc->Json.IsValid())
    {
        const TSharedPtr<FJsonObject>* PhysMap = nullptr;
        if (Doc->Json->TryGetObjectField(TEXT("PhysicalMaterials"), PhysMap) && PhysMap && PhysMap->IsValid())
        {
            for (const auto& Pair : (*PhysMap)->Values)
            {
                const FString Name(*Pair.Key);
                if (!Name.TrimStartAndEnd().IsEmpty()) Unique.Add(Name);
            }
        }
    }
    OutSortedNames = Unique.Array();
    OutSortedNames.Sort();
}

void UProjectEditorWidget::CollectSoundEventNames(TArray<FString>& OutSortedNames) const
{
    OutSortedNames.Reset();
    TSet<FString> Unique;
    if (const TSharedPtr<FV3DEditorDocument> Doc = FindSoundsDocument(); Doc.IsValid() && Doc->Json.IsValid())
    {
        for (const TCHAR* SectionKey : { TEXT("Events"), TEXT("SoundLists") })
        {
            const TSharedPtr<FJsonObject>* MapPtr = nullptr;
            if (Doc->Json->TryGetObjectField(SectionKey, MapPtr) && MapPtr && MapPtr->IsValid())
            {
                for (const auto& Pair : (*MapPtr)->Values)
                {
                    const FString Name(*Pair.Key);
                    if (!Name.TrimStartAndEnd().IsEmpty()) Unique.Add(Name);
                }
            }
        }
    }
    OutSortedNames = Unique.Array();
    OutSortedNames.Sort();
}

bool UProjectEditorWidget::IsReservedMaterialName(const FString& MaterialName) const
{
    const FString Norm = FV3DMaterialAssetReferences::NormalizeMaterialName(MaterialName);
    if (Norm.IsEmpty()) return false;
    if (Norm == TEXT("glass") || Norm == TEXT("tinted_glass") || Norm == TEXT("foliage")
        || Norm == TEXT("v3d.terrainpalette")
        || Norm.EndsWith(TEXT(".glass")) || Norm.EndsWith(TEXT(".tinted_glass")) || Norm.EndsWith(TEXT(".foliage")))
    {
        return true;
    }
    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        for (const auto& Pair : Registry->V3DMaterials.ReservedMaterials)
        {
            const FString ResKey = FV3DMaterialAssetReferences::NormalizeMaterialName(Pair.Key);
            if (!ResKey.IsEmpty() && (Norm == ResKey || Norm.EndsWith(TEXT(".") + ResKey)))
            {
                return true;
            }
        }
    }
    return false;
}

void UProjectEditorWidget::AddPhysicalMaterialsSection(const TSharedRef<SVerticalBox>& Box)
{
    using namespace V3DEditorUI;
    if (!Current.IsValid() || !Current->Json.IsValid()) return;
    if (!Current->Path.EndsWith(TEXT("scripts/physmaterials.json"), ESearchCase::IgnoreCase)) return;

    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();
    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);

    auto NameInput = SNew(SEditableTextBox)
        .Style(&EditorInputStyle)
        .HintText(Text(TEXT("New Physical Material name (e.g. Concrete, Grass, Wood, Metal)")));

    Box->AddSlot().AutoHeight().Padding(0, 0, 0, 10)
    [
        SNew(SBorder)
        .BorderImage(&EditorCardOuterBrush)
        .BorderBackgroundColor(CardBorderColor(bDarkMode, false))
        .Padding(1.f)
        [
            SNew(SBorder)
            .BorderImage(&EditorCardInnerBrush)
            .BorderBackgroundColor(Palette.Panel)
            .Padding(FMargin(10.f, 8.f))
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
                [
                    SNew(STextBlock)
                    .TextStyle(&EditorTextStyle)
                    .ColorAndOpacity(FSlateColor(Palette.Text))
                    .Text(Text(TEXT("Physical Materials (scripts/physmaterials.json)")))
                ]
                + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
                [
                    SNew(STextBlock)
                    .TextStyle(&EditorTextStyle)
                    .ColorAndOpacity(FSlateColor(Palette.Muted))
                    .AutoWrapText(true)
                    .Text(Text(TEXT("Define physical surface materials here. Map 3D model materials to these in each model JSON, and assign footstep sounds to them in scripts/sounds.json.")))
                ]
                + SVerticalBox::Slot().AutoHeight()
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)[NameInput]
                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        MakeEditorButton(TEXT("+ Add Physical Material"), [WeakSelf, NameInput]
                        {
                            UProjectEditorWidget* Self = WeakSelf.Get();
                            if (!Self || Self->bBusy || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
                            if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                            const FString Key = NameInput->GetText().ToString().TrimStartAndEnd();
                            if (Key.IsEmpty()) { Self->Message = TEXT("Enter a Physical Material name first."); return; }

                            const TSharedPtr<FJsonObject>* PhysMapPtr = nullptr;
                            TSharedPtr<FJsonObject> PhysMap;
                            if (Self->Current->Json->TryGetObjectField(TEXT("PhysicalMaterials"), PhysMapPtr) && PhysMapPtr && PhysMapPtr->IsValid())
                            {
                                PhysMap = *PhysMapPtr;
                            }
                            else
                            {
                                PhysMap = MakeShared<FJsonObject>();
                                Self->Current->Json->SetObjectField(TEXT("PhysicalMaterials"), PhysMap);
                            }
                            if (PhysMap->HasField(Key))
                            {
                                Self->Message = FString::Printf(TEXT("Physical Material '%s' already exists."), *Key);
                                return;
                            }
                            Self->Remember();
                            TSharedPtr<FJsonObject> Entry = V3DProjectEditor::EntryTemplate(TEXT("PhysicalMaterials"));
                            if (!Entry.IsValid()) Entry = MakeShared<FJsonObject>();
                            PhysMap->SetObjectField(Key, Entry);
                            Self->ExpandedSectionStates.Add(TEXT("PhysicalMaterials"), true);
                            Self->ExpandedSectionStates.Add(TEXT("PhysicalMaterials/") + Key, true);
                            Self->Message = FString::Printf(TEXT("Added Physical Material '%s' to scripts/physmaterials.json"), *Key);
                            Self->Changed();
                        })
                    ]
                ]
            ]
        ]
    ];
}

void UProjectEditorWidget::EnsureMaterialsLoaded(const bool bProjectWide, const FString& SourcePath)
{
    const FString ScopeKey = bProjectWide
        ? FString::Printf(TEXT("PROJECT:%s:%d"), *Project, Documents.Num())
        : (TEXT("MODEL:") + SourcePath);
    if (CachedMaterialsScopeKey == ScopeKey)
    {
        return;
    }
    CachedMaterialsScopeKey = ScopeKey;
    CachedMaterials.Reset();

    if (MaterialScanCancellation) MaterialScanCancellation->Store(true);
    const auto Cancelled = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    MaterialScanCancellation = Cancelled;
    TArray<FString> Paths;
    if (bProjectWide)
    {
        for (const TSharedPtr<FV3DEditorDocument>& Doc : Documents)
            if (Doc && !Doc->SourcePath.IsEmpty()) Paths.Add(Doc->SourcePath);
    }
    else Paths.Add(SourcePath);

    // Workers own only paths and native discovery results; Slate and project documents
    // remain on the game thread. The token distinguishes rescans of the same scope.
    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    if (!FSafeFileIO::RunTrackedWorker([Weak, Cancelled, bProjectWide, Paths = MoveTemp(Paths)]
    {
        TMap<FString, TSharedPtr<FV3DMaterialEntry>> Collected;
        for (const FString& Path : Paths)
        {
            if (Cancelled->Load()) return;
            V3DMaterialDiscovery::CollectMaterialsFromSourceFile(Path, Collected);
        }
        TArray<TSharedPtr<FV3DMaterialEntry>> Materials;
        Collected.GenerateValueArray(Materials);
        Materials.Sort([](const TSharedPtr<FV3DMaterialEntry>& A, const TSharedPtr<FV3DMaterialEntry>& B)
        {
            if (A->bIsTerrainLayer != B->bIsTerrainLayer) return A->bIsTerrainLayer;
            if (A->bIsFoliageDefault != B->bIsFoliageDefault) return A->bIsFoliageDefault;
            return A->KeyName.Compare(B->KeyName, ESearchCase::IgnoreCase) < 0;
        });
        FSafeFileIO::DispatchTrackedGameThread([Weak, Cancelled, bProjectWide, Materials = MoveTemp(Materials)]() mutable
        {
            UProjectEditorWidget* Self = Weak.Get();
            if (!Self || Cancelled->Load()) return;
            Self->MaterialScanCancellation.Reset();
            Self->CachedMaterials = MoveTemp(Materials);
            Self->RebuildMaterialSearchResults(bProjectWide);
        });
    }))
    {
        MaterialScanCancellation.Reset();
        CachedMaterialsScopeKey.Reset();
    }
}

void UProjectEditorWidget::RebuildMaterialSearchResults(const bool bProjectWide)
{
    using namespace V3DEditorUI;
    if (!MaterialSearchResultsBox.IsValid() || !Current || !Current->Json) return;

    MaterialSearchResultsBox->ClearChildren();
    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();

    const TSharedPtr<FV3DEditorDocument> SoundsDoc = Current;
    const TSharedPtr<FJsonObject> SoundsJson = SoundsDoc.IsValid() ? SoundsDoc->Json : nullptr;

    const FString Query = MaterialSearchQuery.TrimStartAndEnd();
    TArray<TSharedPtr<FV3DMaterialEntry>> Matches;
    constexpr int32 ResultLimit = 60;
    int32 MatchCount = 0;
    Matches.Reserve(FMath::Min(ResultLimit, CachedMaterials.Num()));
    for (const TSharedPtr<FV3DMaterialEntry>& Entry : CachedMaterials)
    {
        if (!Entry.IsValid() || IsReservedMaterialName(Entry->KeyName)) continue;
        if (Query.IsEmpty() || Entry->SearchText.Contains(Query, ESearchCase::IgnoreCase)
            || Entry->KeyName.Contains(Query, ESearchCase::IgnoreCase))
        {
            ++MatchCount;
            if (Matches.Num() < ResultLimit) Matches.Add(Entry);
        }
    }

    const int32 TotalCount = CachedMaterials.Num();
    const int32 ShowLimit = Matches.Num();

    MaterialSearchResultsBox->AddSlot().AutoHeight().Padding(2, 2, 2, 6)
    [
        SNew(STextBlock)
        .TextStyle(&EditorTextStyle)
        .ColorAndOpacity(FSlateColor(Palette.Muted))
        .Text(Text(MaterialScanCancellation.IsValid() ? FString(TEXT("Reading model materials...")) : TotalCount > 0
            ? FString::Printf(TEXT("Materials found: %d / %d (Terrain: per texture, Foliage: default)"), MatchCount, TotalCount)
            : TEXT("No embedded materials found in scanned 3D models.")))
    ];

    // Shared static dropdown option lists for per-material blend mode and two-sided controls.
    auto ModeOptions = MakeShared<TArray<TSharedPtr<FString>>>();
    for (const TCHAR* Opt : { TEXT("Auto"), TEXT("Opaque"), TEXT("Masked"), TEXT("Translucent") })
        ModeOptions->Add(MakeShared<FString>(Opt));
    auto TwoSidedOptions = MakeShared<TArray<TSharedPtr<FString>>>();
    for (const TCHAR* Opt : { TEXT("Auto"), TEXT("On"), TEXT("Off") })
        TwoSidedOptions->Add(MakeShared<FString>(Opt));

    auto GetOrCreateMaterialEntry = [](const TSharedPtr<FJsonObject>& DocJson, const FString& Key) -> TSharedPtr<FJsonObject>
    {
        if (!DocJson.IsValid()) return nullptr;
        const TSharedPtr<FJsonObject>* ExistingMap = nullptr;
        TSharedPtr<FJsonObject> MaterialsMap;
        if (DocJson->TryGetObjectField(TEXT("Materials"), ExistingMap) && ExistingMap && ExistingMap->IsValid())
        {
            MaterialsMap = *ExistingMap;
        }
        else
        {
            MaterialsMap = MakeShared<FJsonObject>();
            DocJson->SetObjectField(TEXT("Materials"), MaterialsMap);
        }
        const TSharedPtr<FJsonObject>* ExistingEntry = nullptr;
        if (MaterialsMap->TryGetObjectField(Key, ExistingEntry) && ExistingEntry && ExistingEntry->IsValid())
        {
            return *ExistingEntry;
        }
        TSharedPtr<FJsonObject> NewEntry = MakeShared<FJsonObject>();
        NewEntry->SetStringField(TEXT("MaterialMode"), TEXT("Auto"));
        NewEntry->SetStringField(TEXT("TwoSided"), TEXT("Auto"));
        NewEntry->SetStringField(TEXT("PhysicalMaterial"), TEXT(""));
        MaterialsMap->SetObjectField(Key, NewEntry);
        return NewEntry;
    };

    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    for (int32 Idx = 0; Idx < ShowLimit; ++Idx)
    {
        const TSharedPtr<FV3DMaterialEntry>& Entry = Matches[Idx];
        const FString MatKey = Entry->KeyName;
        const FString MappedSurface = V3DMaterialDiscovery::FindMappedSurface(SoundsJson, MatKey);
        const bool bMapped = !MappedSurface.IsEmpty();

        FString CurMode = TEXT("Auto");
        FString CurTwoSided = TEXT("Auto");
        if (SoundsJson.IsValid())
        {
            const TSharedPtr<FJsonObject>* MatsMap = nullptr;
            if (SoundsJson->TryGetObjectField(TEXT("Materials"), MatsMap) && MatsMap && MatsMap->IsValid())
            {
                const TSharedPtr<FJsonObject>* MatObj = nullptr;
                if ((*MatsMap)->TryGetObjectField(MatKey, MatObj) && MatObj && MatObj->IsValid())
                {
                    (*MatObj)->TryGetStringField(TEXT("MaterialMode"), CurMode);
                    (*MatObj)->TryGetStringField(TEXT("TwoSided"), CurTwoSided);
                }
            }
        }
        if (CurMode.IsEmpty()) CurMode = TEXT("Auto");
        if (CurTwoSided.IsEmpty()) CurTwoSided = TEXT("Auto");
        const bool bHasOverride = bMapped || CurMode != TEXT("Auto") || CurTwoSided != TEXT("Auto");

        const FString RowLabel = bMapped
            ? FString::Printf(TEXT("%s  [-> %s]"), *Entry->DisplayLabel, *MappedSurface)
            : Entry->DisplayLabel;

        auto RowBox = SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
            [
                SNew(STextBlock)
                .TextStyle(&EditorTextStyle)
                .ColorAndOpacity(FSlateColor(bHasOverride ? Palette.Text : Palette.Muted))
                .Text(Text(RowLabel))
            ];

        if (!bProjectWide)
        {
            // Per-material MaterialMode dropdown (Auto / Opaque / Masked / Translucent)
            RowBox->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0)
            [
                SNew(SComboBox<TSharedPtr<FString>>)
                .ComboBoxStyle(&EditorComboStyle).ItemStyle(&EditorRowStyle)
                .OptionsSource(&ModeOptions.Get())
                .OnGenerateWidget_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), ModeOptions](TSharedPtr<FString> Opt)
                { const auto* Self = WeakThis.Get(); return Self ? SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(Text(Opt.IsValid() ? *Opt : FString())) : SNew(STextBlock); })
                .OnSelectionChanged_Lambda([WeakSelf, MatKey, GetOrCreateMaterialEntry](TSharedPtr<FString> Opt, ESelectInfo::Type)
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Self->bBusy || !Self->Current || !Self->Current->Json.IsValid() || !Opt.IsValid()) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    Self->Remember();
                    if (TSharedPtr<FJsonObject> MatObj = GetOrCreateMaterialEntry(Self->Current->Json, MatKey))
                    {
                        MatObj->SetStringField(TEXT("MaterialMode"), *Opt);
                    }
                    Self->Current->bDirty = true;
                    Self->bSettingRaw = true;
                    Self->RawDraft = V3DProjectEditor::Serialize(Self->Current->Json);
                    if (Self->Raw) Self->Raw->SetText(Text(Self->RawDraft));
                    Self->bSettingRaw = false;
                    Self->RebuildMaterialSearchResults(false);
                })
                [SNew(SBox).MinDesiredWidth(110.f)[SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(CurMode))]]
            ];

            // Per-material TwoSided dropdown (Auto / On / Off)
            RowBox->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0)
            [
                SNew(SComboBox<TSharedPtr<FString>>)
                .ComboBoxStyle(&EditorComboStyle).ItemStyle(&EditorRowStyle)
                .OptionsSource(&TwoSidedOptions.Get())
                .OnGenerateWidget_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), TwoSidedOptions](TSharedPtr<FString> Opt)
                { const auto* Self = WeakThis.Get(); return Self ? SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(Text(Opt.IsValid() ? *Opt : FString())) : SNew(STextBlock); })
                .OnSelectionChanged_Lambda([WeakSelf, MatKey, GetOrCreateMaterialEntry](TSharedPtr<FString> Opt, ESelectInfo::Type)
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Self->bBusy || !Self->Current || !Self->Current->Json.IsValid() || !Opt.IsValid()) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    Self->Remember();
                    if (TSharedPtr<FJsonObject> MatObj = GetOrCreateMaterialEntry(Self->Current->Json, MatKey))
                    {
                        MatObj->SetStringField(TEXT("TwoSided"), *Opt);
                    }
                    Self->Current->bDirty = true;
                    Self->bSettingRaw = true;
                    Self->RawDraft = V3DProjectEditor::Serialize(Self->Current->Json);
                    if (Self->Raw) Self->Raw->SetText(Text(Self->RawDraft));
                    Self->bSettingRaw = false;
                    Self->RebuildMaterialSearchResults(false);
                })
                [SNew(SBox).MinDesiredWidth(138.f)[SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(TEXT("Two-Sided: ") + CurTwoSided))]]
            ];
        }

        RowBox->AddSlot().AutoWidth().VAlign(VAlign_Center)
        [
            MakeEditorButton(
                bMapped ? TEXT("Remove") : TEXT("+ Map"),
                [WeakSelf, MatKey, bMapped, bProjectWide, GetOrCreateMaterialEntry]
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Self->bBusy || !Self->Current || !Self->Current->Json.IsValid()) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    TSharedPtr<FV3DEditorDocument> TargetDoc = Self->Current;
                    const FString SurfaceToAssign = Self->MaterialTargetSurface.TrimStartAndEnd();
                    if (!bMapped && (SurfaceToAssign.IsEmpty() || SurfaceToAssign == TEXT("SurfaceName")))
                    {
                        Self->Message = TEXT("Define a Physical Material in scripts/physmaterials.json and select it first.");
                        return;
                    }
                    Self->Remember();
                    V3DMaterialDiscovery::SetOrRemoveMaterialMapping(TargetDoc->Json, MatKey, SurfaceToAssign, bMapped);
                    if (!bProjectWide)
                    {
                        if (TSharedPtr<FJsonObject> MatObj = GetOrCreateMaterialEntry(TargetDoc->Json, MatKey))
                        {
                            MatObj->SetStringField(TEXT("PhysicalMaterial"), bMapped ? TEXT("") : SurfaceToAssign);
                        }
                    }
                    TargetDoc->bDirty = true;
                    Self->Message = bMapped
                        ? (TEXT("Removed material mapping: ") + MatKey)
                        : FString::Printf(TEXT("Mapped '%s' -> '%s' in %s"), *MatKey, *SurfaceToAssign, *TargetDoc->Label);
                    Self->Changed();
                })
        ];

        MaterialSearchResultsBox->AddSlot().AutoHeight().Padding(0, 0, 0, 4)
        [
            SNew(SBorder)
            .BorderImage(&EditorCardOuterBrush)
            .BorderBackgroundColor(CardBorderColor(bDarkMode, !bHasOverride))
            .Padding(1.f)
            [
                SNew(SBorder)
                .BorderImage(&EditorCardInnerBrush)
                .BorderBackgroundColor(CardFillColor(Palette, bDarkMode, Idx, !bHasOverride))
                .Padding(FMargin(8.f, 4.f))
                [ RowBox ]
            ]
        ];
    }

    if (MatchCount > ShowLimit)
    {
        MaterialSearchResultsBox->AddSlot().AutoHeight().Padding(2, 4, 2, 2)
        [
            SNew(STextBlock)
            .TextStyle(&EditorTextStyle)
            .ColorAndOpacity(FSlateColor(Palette.Muted))
            .Text(Text(FString::Printf(TEXT("... %d more matches. Refine search to narrow results."), MatchCount - ShowLimit)))
        ];
    }
}

void UProjectEditorWidget::AddMaterialSearchSection(const TSharedRef<SVerticalBox>& Box)
{
    using namespace V3DEditorUI;
    if (!Current || !Current->Json) return;

    const bool bIsSoundsScript = false;
    bool bIsModelDoc = false;
    if (!Current->SourcePath.IsEmpty())
    {
        FString AssetType;
        Current->Json->TryGetStringField(TEXT("AssetType"), AssetType);
        const FString Ext = FPaths::GetExtension(Current->SourcePath).ToLower();
        const bool bModelExt = Ext == TEXT("glb") || Ext == TEXT("gltf") || Ext == TEXT("obj");
        bIsModelDoc = bModelExt && (AssetType.IsEmpty() || AssetType == TEXT("Model"));
    }

    if (!bIsModelDoc) return;

    EnsureMaterialsLoaded(bIsSoundsScript, Current->SourcePath);

    // Collect available PhysicalMaterials surface names from scripts/physmaterials.json (plus legacy sounds.json)
    CachedSurfaceOptions.Reset();
    TArray<FString> SortedSurfaces;
    CollectPhysicalMaterialNames(SortedSurfaces);
    for (const FString& SurfName : SortedSurfaces)
    {
        CachedSurfaceOptions.Add(MakeShared<FString>(SurfName));
    }
    if (MaterialTargetSurface.IsEmpty() && !CachedSurfaceOptions.IsEmpty())
    {
        MaterialTargetSurface = *CachedSurfaceOptions[0];
    }
    else if (MaterialTargetSurface.IsEmpty())
    {
        MaterialTargetSurface = TEXT("SurfaceName");
    }

    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();
    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);

    auto MatSearchBox = SNew(SEditableTextBox)
        .Style(&EditorInputStyle)
        .Text(Text(MaterialSearchQuery))
        .HintText(Text(TEXT("Search material or terrain texture name...")))
        .OnTextChanged_Lambda([WeakSelf, bIsSoundsScript](const FText& NewText)
        {
            if (UProjectEditorWidget* Self = WeakSelf.Get())
            {
                Self->MaterialSearchQuery = NewText.ToString();
                Self->RebuildMaterialSearchResults(bIsSoundsScript);
            }
        });

    auto SurfaceInput = SNew(SEditableTextBox)
        .Style(&EditorInputStyle)
        .Text(Text(MaterialTargetSurface))
        .HintText(Text(TEXT("Target PhysicalMaterial...")))
        .OnTextChanged_Lambda([WeakSelf](const FText& NewText)
        {
            if (UProjectEditorWidget* Self = WeakSelf.Get())
            {
                Self->MaterialTargetSurface = NewText.ToString();
            }
        });

    MaterialSearchResultsBox = SNew(SVerticalBox);
    RebuildMaterialSearchResults(bIsSoundsScript);

    auto SurfaceRow = SNew(SHorizontalBox)
        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
        [
            SNew(STextBlock)
            .TextStyle(&EditorTextStyle)
            .ColorAndOpacity(FSlateColor(Palette.Muted))
            .Text(Text(TEXT("Target Surface:")))
        ]
        + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)[SurfaceInput];

    if (!CachedSurfaceOptions.IsEmpty())
    {
        TSharedPtr<FString> SelectedOpt = CachedSurfaceOptions[0];
        for (const TSharedPtr<FString>& Opt : CachedSurfaceOptions)
        {
            if (Opt.IsValid() && Opt->Equals(MaterialTargetSurface, ESearchCase::IgnoreCase))
            {
                SelectedOpt = Opt;
                break;
            }
        }
        SurfaceRow->AddSlot().AutoWidth().VAlign(VAlign_Center)
        [
            SNew(SComboBox<TSharedPtr<FString>>)
            .ComboBoxStyle(&EditorComboStyle)
            .ItemStyle(&EditorRowStyle)
            .MaxListHeight(260.f)
            .OptionsSource(&CachedSurfaceOptions)
            .InitiallySelectedItem(SelectedOpt)
            .OnGenerateWidget_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](TSharedPtr<FString> Opt)
            {
                const auto* Self = WeakThis.Get();
                return Self ? SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(Text(Opt.IsValid() ? *Opt : FString())) : SNew(STextBlock);
            })
            .OnSelectionChanged_Lambda([WeakSelf, SurfaceInput](TSharedPtr<FString> Opt, ESelectInfo::Type)
            {
                if (UProjectEditorWidget* Self = WeakSelf.Get(); Self && Opt.IsValid())
                {
                    Self->MaterialTargetSurface = *Opt;
                    SurfaceInput->SetText(Text(*Opt));
                }
            })
            [
                SNew(STextBlock).TextStyle(&EditorTextStyle)
                .Text_Lambda([WeakSelf]()
                {
                    if (const UProjectEditorWidget* Self = WeakSelf.Get())
                    {
                        return Text(Self->MaterialTargetSurface);
                    }
                    return FText::GetEmpty();
                })
            ]
        ];
    }

    auto SectionBody = SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
        [
            SNew(STextBlock)
            .TextStyle(&EditorTextStyle)
            .ColorAndOpacity(FSlateColor(Palette.Text))
            .Text(Text(bIsSoundsScript
                ? TEXT("Material Search (MaterialPhysicalMappings — Terrain: per texture, Foliage: default)")
                : TEXT("Model Materials (Terrain: per texture, Foliage: default)")))
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)[SurfaceRow]
        + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)[MatSearchBox]
            + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
            [
                MakeEditorButton(TEXT("+ Map Custom"), [WeakSelf, bIsSoundsScript]
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Self->bBusy || !Self->Current) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    FString CustomMat = Self->MaterialSearchQuery.TrimStartAndEnd();
                    if (CustomMat.IsEmpty())
                    {
                        Self->Message = TEXT("Enter a material name to map.");
                        return;
                    }
                    const FString NormCustom = FV3DMaterialAssetReferences::NormalizeMaterialName(CustomMat);
                    if (NormCustom == TEXT("foliage") || NormCustom.EndsWith(TEXT(".foliage")))
                    {
                        CustomMat = TEXT("foliage");
                    }
                    TSharedPtr<FV3DEditorDocument> TargetDoc = Self->Current;
                    if (!TargetDoc.IsValid() || !TargetDoc->Json.IsValid()) return;
                    const FString SurfaceToAssign = Self->MaterialTargetSurface.TrimStartAndEnd();
                    if (SurfaceToAssign.IsEmpty() || SurfaceToAssign == TEXT("SurfaceName"))
                    {
                        Self->Message = TEXT("Define a Physical Material in scripts/physmaterials.json first.");
                        return;
                    }
                    Self->Remember();
                    V3DMaterialDiscovery::SetOrRemoveMaterialMapping(TargetDoc->Json, CustomMat, SurfaceToAssign, false);
                    TargetDoc->bDirty = true;
                    Self->Message = FString::Printf(TEXT("Mapped '%s' -> '%s' in %s"), *CustomMat, *SurfaceToAssign, *TargetDoc->Label);
                    Self->Changed();
                })
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                MakeEditorButton(TEXT("Rescan"), [WeakSelf, bIsSoundsScript]
                {
                    if (UProjectEditorWidget* Self = WeakSelf.Get())
                    {
                        Self->CachedMaterialsScopeKey.Reset();
                        if (Self->Current) Self->EnsureMaterialsLoaded(bIsSoundsScript, Self->Current->SourcePath);
                        Self->RebuildMaterialSearchResults(bIsSoundsScript);
                    }
                })
            ]
        ]
        + SVerticalBox::Slot().AutoHeight()
        [
            SNew(SBox).MinDesiredHeight(120.f).MaxDesiredHeight(240.f)
            [
                SNew(SScrollBox)
                .ScrollBarVisibility(EVisibility::Visible)
                .ScrollBarAlwaysVisible(true)
                .ScrollBarThickness(FVector2D(10.0f, 10.0f))
                .ConsumeMouseWheel(EConsumeMouseWheel::Always)
                .AllowOverscroll(EAllowOverscroll::No)
                + SScrollBox::Slot()[MaterialSearchResultsBox.ToSharedRef()]
            ]
        ];

    Box->AddSlot().AutoHeight().Padding(0, 0, 0, 10)
    [
        SNew(SBorder)
        .BorderImage(&EditorCardOuterBrush)
        .BorderBackgroundColor(CardBorderColor(bDarkMode, false))
        .Padding(1.f)
        [
            SNew(SBorder)
            .BorderImage(&EditorCardInnerBrush)
            .BorderBackgroundColor(CardFillColor(Palette, bDarkMode, 1, false))
            .Padding(FMargin(10.f, 8.f))
            [
                SectionBody
            ]
        ]
    ];
}

void UProjectEditorWidget::RefreshForm()
{
    using namespace V3DEditorUI;
    bFormRefreshPending = false;
    if (!Form || !Raw || !Current) return;
    const float SavedScrollOffset = FormScrollBox.IsValid() ? FormScrollBox->GetScrollOffset() : 0.0f;
    TGuardValue<bool> RebuildGuard(bRebuildingForm, true);
    Form->ClearChildren();
    NodeSearchResultsBox.Reset();
    MaterialSearchResultsBox.Reset();
    V3SEditorBox.Reset();
    V3SAutocompleteBox.Reset();
    FormRowsRemaining = 1500;
    bSettingRaw = true;
    if (!bRawDirty)
    {
        if (Current->bIsV3SScript) RawDraft = Current->TextContent;
        else RawDraft = Current->Json ? V3DProjectEditor::Serialize(Current->Json) : Current->DiskText;
    }
    Raw->SetText(Text(RawDraft));
    bSettingRaw = false;
    Form->AddSlot().AutoHeight().Padding(4, 4, 4, 10)[SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true).Text(Text(Current->Label +
        (Current->SourcePath.IsEmpty() ? TEXT("") : TEXT("\nSource: ") + FPaths::GetCleanFilename(Current->SourcePath))))];
    if (Current->bIsV3SScript)
    {
        BuildV3SScriptEditor(Form.ToSharedRef());
        return;
    }
    if (!Current->Json) { Message = TEXT("Invalid source JSON: repair it in the advanced editor, then Apply JSON."); return; }
    // A new asset can choose AssetType even if its metadata was incomplete.
    if (!Current->SourcePath.IsEmpty() && !Current->Json->HasField(TEXT("AssetType")))
        Form->AddSlot().AutoHeight().Padding(0, 0, 0, 8)[MakeEditorButton(TEXT("Add AssetType"), [this]
        { Remember(); Current->Json->SetStringField(TEXT("AssetType"), FPaths::GetExtension(Current->SourcePath).Equals(TEXT("wav"), ESearchCase::IgnoreCase) ? TEXT("Sound") : TEXT("Model")); Changed(); })];
    if (Preview) Preview->SetOverlaysFromJson(Current->Json);
    AddNodeSettingsSection(Form.ToSharedRef());
    AddPhysicalMaterialsSection(Form.ToSharedRef());
    AddMaterialSearchSection(Form.ToSharedRef());
    AddObject(Current->Json, V3DProjectEditor::Suggestions(*Current), Form.ToSharedRef(), 0, FString(), Current->Path);
    if (FormScrollBox.IsValid() && SavedScrollOffset > 0.0f)
    {
        FormScrollBox->SetScrollOffset(SavedScrollOffset);
        TWeakObjectPtr<UProjectEditorWidget> WeakScrollSelf(this);
        FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakScrollSelf, SavedScrollOffset](float)
        {
            if (UProjectEditorWidget* Self = WeakScrollSelf.Get(); Self && Self->FormScrollBox.IsValid())
            {
                Self->FormScrollBox->SetScrollOffset(SavedScrollOffset);
            }
            return false;
        }), 0.0f);
    }
}

namespace
{
    TArray<FString> GetColliderKeysForType(EColliderType Type)
    {
        switch (Type)
        {
        case EColliderType::Sphere:
            return {TEXT("Type"), TEXT("X"), TEXT("Y"), TEXT("Z"), TEXT("Radius")};
        case EColliderType::Capsule:
            return {TEXT("Type"), TEXT("X"), TEXT("Y"), TEXT("Z"), TEXT("Radius"), TEXT("Height")};
        case EColliderType::Box:
            return {TEXT("Type"), TEXT("X"), TEXT("Y"), TEXT("Z"), TEXT("DX"), TEXT("DY"), TEXT("DZ")};
        default:
            return {TEXT("Type")};
        }
    }

    FModelCollider DefaultEditorCollider(EColliderType Type)
    {
        FModelCollider Shape;
        Shape.Collider = Type;
        switch (Type)
        {
        case EColliderType::Box: Shape.Size = FVector(100.0); break;
        case EColliderType::Sphere: Shape.Size = FVector(50.0); break;
        case EColliderType::Capsule: Shape.Size = FVector(35.0, 90.0, 90.0); break;
        default: break;
        }
        return Shape;
    }

    void ChangeColliderType(const TSharedPtr<FJsonObject>& Obj, const FString& NewType)
    {
        FModelCollider Old;
        const bool bHasOldShape = Old.Deserialization(Obj) && Old.Collider != EColliderType::None;
        Obj->SetStringField(TEXT("Type"), NewType);
        EColliderType Type = EColliderType::None;
        FJsonHelper::TryGetEnumField(Obj, TEXT("Type"), Type);
        FModelCollider Shape = DefaultEditorCollider(Type);
        if (bHasOldShape)
        {
            Shape.Center = Old.Center;
            // Converting a valid shape is an explicit edit; preserve its useful dimensions.
            if (Type == EColliderType::Sphere)
                Shape.Size = FVector(Old.Collider == EColliderType::Box ? Old.Size.GetMax() : Old.Size.X);
            else if (Type == EColliderType::Capsule)
            {
                const double HalfHeight = Old.Collider == EColliderType::Sphere
                    ? 90.0 : FMath::Max(Old.Size.Y, Old.Size.Z);
                Shape.Size = FVector(Old.Size.X, HalfHeight, HalfHeight);
            }
            else if (Type == EColliderType::Box)
                Shape.Size = Old.Collider == EColliderType::Capsule
                    ? FVector(Old.Size.X, Old.Size.X, Old.Size.Z) : Old.Size;
        }
        // Only replace shape-owned fields; preserve arbitrary author annotations.
        for (const TCHAR* Key : {TEXT("X"), TEXT("Y"), TEXT("Z"), TEXT("DX"), TEXT("DY"),
            TEXT("DZ"), TEXT("Radius"), TEXT("Height"), TEXT("HalfHeight")})
            Obj->RemoveField(Key);
        const TSharedRef<FJsonObject> Fields = Shape.Serialization();
        for (const auto& Pair : Fields->Values) Obj->SetField(FString(Pair.Key), Pair.Value);
    }

    TArray<FString> GetLightKeysForType(const FString& LightType)
    {
        if (LightType.Equals(TEXT("Spot"), ESearchCase::IgnoreCase))
        {
            return {TEXT("Type"), TEXT("X"), TEXT("Y"), TEXT("Z"),
                TEXT("Pitch"), TEXT("Yaw"), TEXT("Roll"),
                TEXT("ColorR"), TEXT("ColorG"), TEXT("ColorB"),
                TEXT("Unit"), TEXT("Intensity"), TEXT("AttenuationRadius"),
                TEXT("InnerConeAngle"), TEXT("OuterConeAngle"),
                TEXT("SourceRadius"), TEXT("SoftSourceRadius"), TEXT("Length")};
        }
        if (LightType.Equals(TEXT("Rect"), ESearchCase::IgnoreCase))
        {
            return {TEXT("Type"), TEXT("X"), TEXT("Y"), TEXT("Z"),
                TEXT("Pitch"), TEXT("Yaw"), TEXT("Roll"),
                TEXT("ColorR"), TEXT("ColorG"), TEXT("ColorB"),
                TEXT("Unit"), TEXT("Intensity"), TEXT("AttenuationRadius"),
                TEXT("SourceWidth"), TEXT("SourceHeight"), TEXT("BarnDoorAngle"), TEXT("BarnDoorLength")};
        }
        return {TEXT("Type"), TEXT("X"), TEXT("Y"), TEXT("Z"),
            TEXT("ColorR"), TEXT("ColorG"), TEXT("ColorB"),
            TEXT("Unit"), TEXT("Intensity"), TEXT("AttenuationRadius"),
            TEXT("SourceRadius"), TEXT("SoftSourceRadius"), TEXT("Length")};
    }

    bool NormalizeLightObject(const TSharedPtr<FJsonObject>& Obj, const FString& RequestedType = FString())
    {
        if (!Obj.IsValid()) return false;
        FString LightType = RequestedType;
        if (LightType.IsEmpty())
        {
            Obj->TryGetStringField(TEXT("Type"), LightType);
        }
        if (LightType.Equals(TEXT("Spot"), ESearchCase::IgnoreCase)) LightType = TEXT("Spot");
        else if (LightType.Equals(TEXT("Rect"), ESearchCase::IgnoreCase)) LightType = TEXT("Rect");
        else LightType = TEXT("Point");
        Obj->SetStringField(TEXT("Type"), LightType);
        auto EnsureNum = [&](const TCHAR* Field, double DefaultVal)
        {
            if (!Obj->HasField(Field)) Obj->SetNumberField(Field, DefaultVal);
        };
        EnsureNum(TEXT("X"), 0.0); EnsureNum(TEXT("Y"), 0.0); EnsureNum(TEXT("Z"), 0.0);
        EnsureNum(TEXT("ColorR"), 1.0); EnsureNum(TEXT("ColorG"), 1.0); EnsureNum(TEXT("ColorB"), 1.0);
        if (!Obj->HasField(TEXT("Unit"))) Obj->SetStringField(TEXT("Unit"), TEXT("Lumens"));
        EnsureNum(TEXT("Intensity"), 1000.0);
        EnsureNum(TEXT("AttenuationRadius"), 1000.0);
        if (LightType == TEXT("Spot"))
        {
            EnsureNum(TEXT("Pitch"), 0.0); EnsureNum(TEXT("Yaw"), 0.0); EnsureNum(TEXT("Roll"), 0.0);
            EnsureNum(TEXT("InnerConeAngle"), 22.0); EnsureNum(TEXT("OuterConeAngle"), 44.0);
            EnsureNum(TEXT("SourceRadius"), 0.0); EnsureNum(TEXT("SoftSourceRadius"), 0.0); EnsureNum(TEXT("Length"), 0.0);
            Obj->RemoveField(TEXT("SourceWidth")); Obj->RemoveField(TEXT("SourceHeight"));
            Obj->RemoveField(TEXT("BarnDoorAngle")); Obj->RemoveField(TEXT("BarnDoorLength"));
        }
        else if (LightType == TEXT("Rect"))
        {
            EnsureNum(TEXT("Pitch"), 0.0); EnsureNum(TEXT("Yaw"), 0.0); EnsureNum(TEXT("Roll"), 0.0);
            EnsureNum(TEXT("SourceWidth"), 64.0); EnsureNum(TEXT("SourceHeight"), 64.0);
            EnsureNum(TEXT("BarnDoorAngle"), 88.0); EnsureNum(TEXT("BarnDoorLength"), 20.0);
            Obj->RemoveField(TEXT("InnerConeAngle")); Obj->RemoveField(TEXT("OuterConeAngle"));
            Obj->RemoveField(TEXT("SourceRadius")); Obj->RemoveField(TEXT("SoftSourceRadius")); Obj->RemoveField(TEXT("Length"));
        }
        else
        {
            EnsureNum(TEXT("SourceRadius"), 0.0); EnsureNum(TEXT("SoftSourceRadius"), 0.0); EnsureNum(TEXT("Length"), 0.0);
            Obj->RemoveField(TEXT("Pitch")); Obj->RemoveField(TEXT("Yaw")); Obj->RemoveField(TEXT("Roll"));
            Obj->RemoveField(TEXT("InnerConeAngle")); Obj->RemoveField(TEXT("OuterConeAngle"));
            Obj->RemoveField(TEXT("SourceWidth")); Obj->RemoveField(TEXT("SourceHeight"));
            Obj->RemoveField(TEXT("BarnDoorAngle")); Obj->RemoveField(TEXT("BarnDoorLength"));
        }
        return true;
    }

    void EnforceColliderConstraints(const TSharedPtr<FJsonObject>& Obj, const FString& EditedKey)
    {
        if (!Obj.IsValid()) return;
        FString ColType;
        Obj->TryGetStringField(TEXT("Type"), ColType);
        if (EditedKey == TEXT("Radius"))
        {
            double R = 1.0;
            if (Obj->TryGetNumberField(TEXT("Radius"), R))
            {
                R = FMath::Max(1.0, FMath::Abs(R));
                Obj->SetNumberField(TEXT("Radius"), R);
                if (ColType.Equals(TEXT("Capsule"), ESearchCase::IgnoreCase))
                {
                    double H = 0.0;
                    if (!Obj->TryGetNumberField(TEXT("Height"), H) || H < R * 2.0)
                    {
                        Obj->SetNumberField(TEXT("Height"), R * 2.0);
                    }
                }
            }
        }
        else if (EditedKey == TEXT("Height") && ColType.Equals(TEXT("Capsule"), ESearchCase::IgnoreCase))
        {
            double R = 35.0;
            Obj->TryGetNumberField(TEXT("Radius"), R);
            R = FMath::Max(1.0, FMath::Abs(R));
            double H = R * 2.0;
            if (Obj->TryGetNumberField(TEXT("Height"), H))
            {
                H = FMath::Max(R * 2.0, FMath::Abs(H));
                Obj->SetNumberField(TEXT("Height"), H);
            }
        }
        else if (EditedKey == TEXT("DX") || EditedKey == TEXT("DY") || EditedKey == TEXT("DZ"))
        {
            double V = 1.0;
            if (Obj->TryGetNumberField(EditedKey, V))
            {
                Obj->SetNumberField(EditedKey, FMath::Max(1.0, FMath::Abs(V)));
            }
        }
    }

    FString BuildArrayItemSummaryLabel(const int32 Index, const FString& ArrayKey, const TSharedPtr<FJsonObject>& Obj, const int32 FieldCount)
    {
        FString PrimaryTag;
        FString SecondaryTag;
        if (Obj.IsValid())
        {
            static const TCHAR* PrimaryKeys[] = {
                TEXT("DisplayName"), TEXT("Name"), TEXT("MaterialName"), TEXT("BoneName"),
                TEXT("NodeName"), TEXT("Key"), TEXT("ID"), TEXT("Surface")
            };
            for (const TCHAR* Candidate : PrimaryKeys)
            {
                FString Found;
                if (Obj->TryGetStringField(Candidate, Found) && !Found.IsEmpty())
                {
                    PrimaryTag = Found;
                    break;
                }
            }

            FString TypeVal;
            if (Obj->TryGetStringField(TEXT("Type"), TypeVal) && !TypeVal.IsEmpty())
            {
                if (PrimaryTag.IsEmpty()) PrimaryTag = TypeVal;
                else if (!PrimaryTag.Equals(TypeVal, ESearchCase::IgnoreCase)) SecondaryTag = TypeVal;
            }
            else if (ArrayKey == TEXT("Biomes") || ArrayKey == TEXT("Waters"))
            {
                FString ShapeVal;
                if (Obj->TryGetStringField(TEXT("Shape"), ShapeVal) && !ShapeVal.IsEmpty()
                    && !PrimaryTag.Equals(ShapeVal, ESearchCase::IgnoreCase))
                {
                    SecondaryTag = ShapeVal;
                }
            }
        }

        FString Summary = FString::Printf(TEXT("[%d]"), Index);
        if (!PrimaryTag.IsEmpty())
        {
            Summary += TEXT(" ") + PrimaryTag;
        }
        if (!SecondaryTag.IsEmpty())
        {
            Summary += TEXT(" / ") + SecondaryTag;
        }
        Summary += FString::Printf(TEXT(" (%d fields)"), FieldCount);
        return Summary;
    }
}

void UProjectEditorWidget::AddObject(const TSharedPtr<FJsonObject>& Object, const TSharedPtr<FJsonObject>& Suggested,
    const TSharedRef<SVerticalBox>& Box, int32 Depth, const FString& Context, const FString& PathPrefix)
{
    using namespace V3DEditorUI;
    if (!Object || Depth > 16) return;
    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();
    TArray<FString> Keys;
    TSharedPtr<FJsonObject> FieldDefaults = Suggested;
    if (Context == TEXT("Colliders"))
    {
        EColliderType Type = EColliderType::None;
        FJsonHelper::TryGetEnumField(Object, TEXT("Type"), Type);
        Keys = GetColliderKeysForType(Type);
        // Rendering the form must not migrate or modify malformed documents. Missing
        // canonical fields appear as explicit Add actions with shape-specific defaults.
        if (Keys.ContainsByPredicate([&](const FString& Key) { return !Object->HasField(Key); }))
            FieldDefaults = DefaultEditorCollider(Type).Serialization();
    }
    else if (Context == TEXT("Lights"))
    {
        NormalizeLightObject(Object);
        FString LightType = TEXT("Point");
        Object->TryGetStringField(TEXT("Type"), LightType);
        Keys = GetLightKeysForType(LightType);
    }
    else
    {
        for (const auto& Pair : Object->Values) Keys.Add(FString(Pair.Key));
        if (Suggested) for (const auto& Pair : Suggested->Values) Keys.AddUnique(FString(Pair.Key));
        // Deterministic hierarchical field ordering: Common metadata -> Type hierarchy -> Sub-structures -> Alphabetical
        auto FieldOrderRank = [](const FString& K) -> int32
        {
            static const TMap<FString, int32> Ranks = {
                // Common fields
                {TEXT("Version"), 1}, {TEXT("ProjectType"), 2}, {TEXT("AssetType"), 3}, {TEXT("UUID"), 4},
                {TEXT("Name"), 5}, {TEXT("DisplayName"), 6}, {TEXT("WorldName"), 7}, {TEXT("GameMode"), 8},
                {TEXT("DefaultGameMode"), 9}, {TEXT("ModelType"), 10}, {TEXT("DynamicType"), 11},
                {TEXT("VehicleType"), 12}, {TEXT("ItemType"), 13}, {TEXT("ShowInItemList"), 14},
                {TEXT("IconPath"), 15}, {TEXT("Shader"), 16}, {TEXT("MaterialMode"), 17}, {TEXT("TwoSided"), 18},
                {TEXT("BuildTextureResolution"), 19}, {TEXT("BuildTerrainTextureResolution"), 20},
                {TEXT("BuildTerrainFlipNormalGreen"), 21},
                // Dynamic / Physics / Transform hierarchy
                {TEXT("Transform"), 30}, {TEXT("EnableCollision"), 31}, {TEXT("SimulatePhysics"), 32},
                {TEXT("EnableBuoyancy"), 33}, {TEXT("MassKg"), 34}, {TEXT("CollisionProfile"), 35},
                // Vehicle / Train / Item / Weapon hierarchy
                {TEXT("VehicleTuning"), 40}, {TEXT("TrainTuning"), 41},
                {TEXT("AttachSocketName"), 42}, {TEXT("HoldTransform"), 43},
                {TEXT("RightHandIK"), 44}, {TEXT("LeftHandIK"), 45}, {TEXT("EquipmentInteraction"), 46},
                {TEXT("CharacterInteraction"), 47}, {TEXT("MuzzleOffset"), 48}, {TEXT("Range"), 49},
                {TEXT("Damage"), 50}, {TEXT("GravityField"), 55},
                // Materials & MeshData
                {TEXT("Materials"), 60}, {TEXT("MaterialPhysicalMappings"), 61}, {TEXT("MeshData"), 62},
                // World / Environment hierarchy
                {TEXT("Latitude"), 70}, {TEXT("Longitude"), 71}, {TEXT("OneDayTime"), 72}, {TEXT("TimeSpeed"), 73},
                {TEXT("bOcean"), 74}, {TEXT("OceanHeightCm"), 75}, {TEXT("Fog"), 76}, {TEXT("Cloud"), 77},
                {TEXT("Weather"), 78}, {TEXT("Audio"), 79}, {TEXT("Waters"), 80}, {TEXT("Biomes"), 81},
            };
            if (const int32* Found = Ranks.Find(K)) return *Found;
            return 1000;
        };
        Keys.Sort([&FieldOrderRank](const FString& A, const FString& B)
        {
            const int32 RA = FieldOrderRank(A), RB = FieldOrderRank(B);
            return RA != RB ? (RA < RB) : (A < B);
        });
    }

    int32 RowIndex = 0;
    for (const auto& Key : Keys)
    {
        if (--FormRowsRemaining < 0)
        {
            Box->AddSlot().AutoHeight()[SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(TEXT("Form limit reached; remaining keys are available in JSON.")))];
            break;
        }
        const auto* Existing = Object->Values.Find(*Key);
        const auto* Hint = FieldDefaults ? FieldDefaults->Values.Find(*Key) : nullptr;
        if (!Existing)
        {
            if (!Hint || !(*Hint).IsValid()) continue;
            const auto DefaultValue = *Hint;
            Box->AddSlot().AutoHeight().Padding(0, 0, 0, 6)
            [
                SNew(SBorder)
                .BorderImage(&EditorCardOuterBrush)
                .BorderBackgroundColor(CardBorderColor(bDarkMode, true))
                .Padding(1.f)
                [
                    SNew(SBorder)
                    .BorderImage(&EditorCardInnerBrush)
                    .BorderBackgroundColor(CardFillColor(Palette, bDarkMode, RowIndex, true))
                    .Padding(FMargin(10.f, 7.f))
                    [
                        SNew(SHorizontalBox)
                        + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
                        [
                            SNew(STextBlock)
                            .TextStyle(&EditorTextStyle)
                            .ColorAndOpacity(FSlateColor(Palette.Muted))
                            .Text(Text(Key + TEXT(" (optional)")))
                        ]
                        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                        [
                            MakeEditorButton(TEXT("Add"), [this, Object, Key, DefaultValue]
                            { if (bRawDirty) { Message = TEXT("Apply JSON first."); return; } Remember(); Object->SetField(Key, FJsonValue::Duplicate(DefaultValue)); Changed(); })
                        ]
                    ]
                ]
            ];
            ++RowIndex;
            continue;
        }
        const auto Value = *Existing;
        if (!Value.IsValid()) continue;

        // For Waters & Biomes, hide irrelevant geometry fields based on the selected Shape.
        if (Context == TEXT("Waters") || Context == TEXT("Biomes"))
        {
            FString ActiveShape;
            Object->TryGetStringField(TEXT("Shape"), ActiveShape);
            if (ActiveShape.Equals(TEXT("Sphere"), ESearchCase::IgnoreCase)
                && (Key == TEXT("Min") || Key == TEXT("Max") || Key == TEXT("ConvexPlanes")))
            {
                continue;
            }
            if (ActiveShape.Equals(TEXT("Box"), ESearchCase::IgnoreCase)
                && (Key == TEXT("Center") || Key == TEXT("Radius") || Key == TEXT("ConvexPlanes")))
            {
                continue;
            }
            if (ActiveShape.Equals(TEXT("Convex"), ESearchCase::IgnoreCase)
                && (Key == TEXT("Center") || Key == TEXT("Radius")))
            {
                continue;
            }
        }

        const bool bReadOnlyInForm = (Key == TEXT("UUID"));
        const bool bIsFogProfileContext = (Context == TEXT("Fog")
            || Context == TEXT("WeatherProfiles") || Context == TEXT("BiomeProfiles")
            || Context == TEXT("clear") || Context == TEXT("rain") || Context == TEXT("snow")
            || PathPrefix.Contains(TEXT("WeatherProfiles/")) || PathPrefix.Contains(TEXT("BiomeProfiles/")));
        auto ResolveDisplayName = [&]() -> FString
        {
            if (Key == TEXT("bAllowProjectAssets")) return TEXT("Allow V3D Modules (.v3dm)");
            if (Depth == 0 && Key == TEXT("MaterialMode")) return TEXT("Global Material Mode");
            if (Depth == 0 && Key == TEXT("TwoSided")) return TEXT("Global Two-Sided");
            if (Key == TEXT("TwoSided")) return TEXT("Two-Sided");
            if (bReadOnlyInForm) return TEXT("UUID (read-only — edit in JSON)");
            if (bIsFogProfileContext)
            {
                if (Key == TEXT("Enabled")) return TEXT("Fog Enabled");
                if (Key == TEXT("Volumetric")) return TEXT("Fog Volumetric");
                if (Key == TEXT("Density")) return TEXT("Fog Density");
                if (Key == TEXT("HeightFalloff")) return TEXT("Fog Height Falloff");
                if (Key == TEXT("StartDistanceCm")) return TEXT("Fog Start Distance (cm)");
                if (Key == TEXT("MaxOpacity")) return TEXT("Fog Max Opacity");
                if (Key == TEXT("ScatteringDistribution")) return TEXT("Fog Scattering Distribution");
                if (Key == TEXT("ExtinctionScale")) return TEXT("Fog Extinction Scale");
                if (Key == TEXT("ViewDistanceCm")) return TEXT("Fog View Distance (cm)");
                if (Key == TEXT("Color")) return TEXT("Fog Color");
                if (Key == TEXT("VolumetricAlbedo")) return TEXT("Fog Volumetric Albedo");
            }
            return Key;
        };
        const FString FieldDisplayName = ResolveDisplayName();

        auto PairCardBody = SNew(SVerticalBox);
        auto HeaderRow = SNew(SHorizontalBox);
        HeaderRow->AddSlot().FillWidth(1).VAlign(VAlign_Center)
        [
            SNew(STextBlock)
            .TextStyle(&EditorTextStyle)
            .ColorAndOpacity(FSlateColor(Palette.Text))
            .Text(Text(FieldDisplayName))
        ];
        const auto IsRequiredField = [&]() -> bool
        {
            if (Depth == 0)
            {
                if (Key == TEXT("UUID") || Key == TEXT("Name") || Key == TEXT("Version")) return true;

                FString ProjectTypeValue;
                const bool bIsProjectConfig = Object->TryGetStringField(TEXT("ProjectType"), ProjectTypeValue)
                    || (Current && Current->Path.EndsWith(TEXT("config.json"), ESearchCase::IgnoreCase));
                if (bIsProjectConfig)
                {
                    if (Key == TEXT("ProjectType")) return true;
                    if (ProjectTypeValue == TEXT("World")
                        && (Key == TEXT("WorldName") || Key == TEXT("bAllowProjectAssets")))
                    {
                        return true;
                    }
                    return false;
                }

                FString AssetTypeValue;
                const bool bIsAssetDoc = Object->TryGetStringField(TEXT("AssetType"), AssetTypeValue)
                    || (Current && !Current->SourcePath.IsEmpty());
                if (bIsAssetDoc)
                {
                    if (Key == TEXT("DisplayName") || Key == TEXT("AssetType")) return true;
                    if (AssetTypeValue != TEXT("Sound"))
                    {
                        if (Key == TEXT("ModelType")) return true;
                        FString ModelTypeValue;
                        Object->TryGetStringField(TEXT("ModelType"), ModelTypeValue);
                        if (ModelTypeValue == TEXT("Dynamic"))
                        {
                            if (Key == TEXT("DynamicType")) return true;
                            FString DynamicTypeValue;
                            Object->TryGetStringField(TEXT("DynamicType"), DynamicTypeValue);
                            if (DynamicTypeValue == TEXT("Item") && Key == TEXT("ItemType")) return true;
                            if (DynamicTypeValue == TEXT("Vehicle") && Key == TEXT("VehicleType")) return true;
                        }
                    }
                }
                return false;
            }

            if (Context == TEXT("Colliders")
                && (Key == TEXT("Type") || Key == TEXT("DX") || Key == TEXT("DY") || Key == TEXT("DZ")
                    || Key == TEXT("Radius") || Key == TEXT("Height"))) return true;
            if (Context == TEXT("Lights") && (Key == TEXT("Type") || Key == TEXT("Unit"))) return true;
            if ((Context == TEXT("Biomes") || Context == TEXT("Waters")) && (Key == TEXT("Name") || Key == TEXT("Shape"))) return true;
            if ((Context == TEXT("EquipmentInteraction") || Context == TEXT("CharacterInteraction"))
                && Key == TEXT("SchemaVersion")) return true;
            if ((Context == TEXT("RightGrip") || Context == TEXT("LeftGrip"))
                && (Key == TEXT("bEnabled") || Key == TEXT("Hand") || Key == TEXT("Role"))) return true;
            if (Key == TEXT("X") || Key == TEXT("Y") || Key == TEXT("Z")
                || Key == TEXT("Pitch") || Key == TEXT("Yaw") || Key == TEXT("Roll")
                || Key == TEXT("ScaleX") || Key == TEXT("ScaleY") || Key == TEXT("ScaleZ")) return true;
            return false;
        };

        if (Context == TEXT("MeshData") && Value->Type == EJson::Object)
        {
            TWeakObjectPtr<UProjectEditorWidget> WeakNodePreviewSelf(this);
            HeaderRow->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
            [
                MakeEditorButton(TEXT("Preview"), [WeakNodePreviewSelf, Key]
                {
                    if (UProjectEditorWidget* Self = WeakNodePreviewSelf.Get())
                    {
                        Self->StartNodePreview(Key);
                    }
                })
            ];
        }

        if (!IsRequiredField())
        {
            HeaderRow->AddSlot().AutoWidth().VAlign(VAlign_Center)
            [
                MakeEditorButton(TEXT("Remove"), [this, Object, Key]
                { if (bRawDirty) { Message = TEXT("Apply JSON first."); return; } Remember(); Object->RemoveField(Key); Changed(); })
            ];
        }
        PairCardBody->AddSlot().AutoHeight().Padding(0, 0, 0, 6)[HeaderRow];

        const FString SectionPath = PathPrefix.IsEmpty() ? Key : (PathPrefix + TEXT("/") + Key);
        TWeakObjectPtr<UProjectEditorWidget> WeakExpandSelf(this);

        if (Value->Type == EJson::Object)
        {
            auto Nested = SNew(SVerticalBox);
            TSharedPtr<FJsonObject> HintObject;
            if (Context == TEXT("WeatherProfiles") || Context == TEXT("BiomeProfiles"))
            {
                // Always supply the full fog profile template so empty {} clear/biome profiles show all editable fields.
                HintObject = V3DProjectEditor::EntryTemplate(Context);
            }
            else if (Hint && (*Hint).IsValid() && (*Hint)->Type == EJson::Object)
            {
                HintObject = (*Hint)->AsObject();
            }
            else
            {
                HintObject = V3DProjectEditor::EntryTemplate(Context);
            }
            AddObject(Value->AsObject(), HintObject, Nested, Depth + 1, Key, SectionPath);
            const bool bDefaultExpandObj = (Key == TEXT("MeshData") && !Value->AsObject()->Values.IsEmpty()) || Context == TEXT("MeshData");
            const bool* SavedExpand = ExpandedSectionStates.Find(SectionPath);
            const bool bExpandObj = SavedExpand ? *SavedExpand : bDefaultExpandObj;
            PairCardBody->AddSlot().AutoHeight().Padding(4, 2, 0, 0)[SNew(SExpandableArea).InitiallyCollapsed(!bExpandObj)
                .OnAreaExpansionChanged_Lambda([WeakExpandSelf, SectionPath](bool bIsExpanded)
                {
                    if (UProjectEditorWidget* Self = WeakExpandSelf.Get())
                    {
                        Self->ExpandedSectionStates.Add(SectionPath, bIsExpanded);
                    }
                })
                .BorderImage(&EditorPanelBrush)
                .BorderBackgroundColor(Palette.Panel)
                .BodyBorderImage(&EditorCardInnerBrush)
                .BodyBorderBackgroundColor(Palette.Background)
                .Padding(FMargin(8.f, 8.f))
                .HeaderContent()[SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(Key + TEXT(" fields")))]
                .BodyContent()[Nested]];
        }
        else if (Value->Type == EJson::Array)
        {
            auto Nested = SNew(SVerticalBox);
            const auto& Array = Value->AsArray();
            const TSharedPtr<FJsonObject> SharedEntryTemplate = V3DProjectEditor::EntryTemplate(Key);
            for (int32 I = 0; I < FMath::Min(Array.Num(), 128); ++I)
            {
                if (--FormRowsRemaining < 0) break;
                auto Entry = Array[I];
                if (!Entry.IsValid()) continue;

                const FString ItemPath = FString::Printf(TEXT("%s[%d]"), *SectionPath, I);
                const auto RemoveItemButton = MakeEditorButton(*FString::Printf(TEXT("Remove [%d]"), I), [this, Object, Key, I, SectionPath]
                {
                    if (bRawDirty) return;
                    const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
                    if (!Object->TryGetArrayField(Key, ExistingArr) || !ExistingArr) return;
                    Remember(); TArray<TSharedPtr<FJsonValue>> Values = *ExistingArr;
                    const int32 OldCount = Values.Num();
                    if (Values.IsValidIndex(I))
                    {
                        Values.RemoveAt(I);
                        // Keep per-item expand states aligned after removing an index.
                        for (int32 ShiftIdx = I; ShiftIdx + 1 < OldCount; ++ShiftIdx)
                        {
                            const FString CurPath = FString::Printf(TEXT("%s[%d]"), *SectionPath, ShiftIdx);
                            const FString NextPath = FString::Printf(TEXT("%s[%d]"), *SectionPath, ShiftIdx + 1);
                            if (const bool* NextState = ExpandedSectionStates.Find(NextPath))
                            {
                                ExpandedSectionStates.Add(CurPath, *NextState);
                            }
                            else
                            {
                                ExpandedSectionStates.Remove(CurPath);
                            }
                        }
                        ExpandedSectionStates.Remove(FString::Printf(TEXT("%s[%d]"), *SectionPath, OldCount - 1));
                    }
                    Object->SetArrayField(Key, Values); Changed();
                });

                TSharedPtr<SWidget> ItemContent;
                if (Entry->Type == EJson::Object)
                {
                    const TSharedPtr<FJsonObject> EntryObj = Entry->AsObject();
                    const int32 EffectiveFieldCount = FMath::Max(
                        EntryObj.IsValid() ? EntryObj->Values.Num() : 0,
                        SharedEntryTemplate.IsValid() ? SharedEntryTemplate->Values.Num() : 0);

                    if (EffectiveFieldCount > 1)
                    {
                        // Multi-field array element (e.g., Lights, Colliders, Biomes): wrap in its own
                        // collapsible SExpandableArea with a compact summary header and Remove button.
                        auto EntryFieldsBox = SNew(SVerticalBox);
                        AddObject(EntryObj, SharedEntryTemplate, EntryFieldsBox, Depth + 1, Key, ItemPath);
                        const bool* SavedItemExpand = ExpandedSectionStates.Find(ItemPath);
                        const bool bExpandItem = SavedItemExpand ? *SavedItemExpand : false;
                        const FString ItemLabel = BuildArrayItemSummaryLabel(I, Key, EntryObj, EffectiveFieldCount);

                        ItemContent = SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Top)
                            [
                                SNew(SExpandableArea)
                                .InitiallyCollapsed(!bExpandItem)
                                .OnAreaExpansionChanged_Lambda([WeakExpandSelf, ItemPath](bool bIsExpanded)
                                {
                                    if (UProjectEditorWidget* Self = WeakExpandSelf.Get())
                                    {
                                        Self->ExpandedSectionStates.Add(ItemPath, bIsExpanded);
                                    }
                                })
                                .BorderImage(&EditorPanelBrush)
                                .BorderBackgroundColor(Palette.Panel)
                                .BodyBorderImage(&EditorCardInnerBrush)
                                .BodyBorderBackgroundColor(Palette.Background)
                                .Padding(FMargin(8.f, 6.f))
                                .HeaderContent()
                                [
                                    SNew(STextBlock)
                                    .TextStyle(&EditorTextStyle)
                                    .ColorAndOpacity(FSlateColor(Palette.Text))
                                    .Text(Text(ItemLabel))
                                ]
                                .BodyContent()
                                [
                                    EntryFieldsBox
                                ]
                            ]
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Top).Padding(6.f, 2.f, 0.f, 0.f)
                            [
                                RemoveItemButton
                            ];
                    }
                    else
                    {
                        auto ItemBody = SNew(SVerticalBox);
                        ItemBody->AddSlot().AutoHeight().Padding(0, 0, 0, 6)[RemoveItemButton];
                        AddObject(EntryObj, SharedEntryTemplate, ItemBody, Depth + 1, Key, ItemPath);
                        ItemContent = ItemBody;
                    }
                }
                else
                {
                    auto ItemBody = SNew(SVerticalBox);
                    ItemBody->AddSlot().AutoHeight().Padding(0, 0, 0, 6)[RemoveItemButton];
                    ItemBody->AddSlot().AutoHeight()[SNew(SEditableTextBox).Style(&EditorInputStyle).Text(Text(ValueText(Entry)))
                        .OnTextCommitted_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), Object, Key, I, Entry](const FText& T, ETextCommit::Type)
                        {
                            auto* Self = WeakThis.Get();
                            if (!Self || Self->bBusy || Self->bRawDirty || Self->bRebuildingForm || Self->bFormRefreshPending) return;
                            if (T.ToString() == ValueText(Entry)) return;
                            TSharedPtr<FJsonValue> Updated;
                            if (Entry->Type == EJson::String) Updated = MakeShared<FJsonValueString>(T.ToString());
                            else
                            {
                                const auto P = FSafeFileIO::ParseJsonText(TEXT("{\"v\":") + T.ToString() + TEXT("}"), TEXT("Array item"));
                                if (!P.IsSuccess() || !P.JsonObject.IsValid()) { Self->Message = P.Error; return; }
                                const auto* Found = P.JsonObject->Values.Find(TEXT("v"));
                                if (!Found || !Found->IsValid()) { Self->Message = TEXT("Invalid array item value."); return; }
                                Updated = *Found;
                            }
                            const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
                            if (!Object->TryGetArrayField(Key, ExistingArr) || !ExistingArr) return;
                            Self->Remember(); TArray<TSharedPtr<FJsonValue>> Values = *ExistingArr;
                            if (Values.IsValidIndex(I)) Values[I] = Updated;
                            Object->SetArrayField(Key, Values); Self->Changed();
                        })];
                    ItemContent = ItemBody;
                }

                Nested->AddSlot().AutoHeight().Padding(0, 0, 0, 8)
                [
                    SNew(SBorder)
                    .BorderImage(&EditorCardOuterBrush)
                    .BorderBackgroundColor(CardBorderColor(bDarkMode, false))
                    .Padding(1.f)
                    [
                        SNew(SBorder)
                        .BorderImage(&EditorCardInnerBrush)
                        .BorderBackgroundColor(CardFillColor(Palette, bDarkMode, I, false))
                        .Padding(FMargin(8.f, 6.f))
                        [
                            ItemContent.ToSharedRef()
                        ]
                    ]
                ];
            }
            if (Key == TEXT("Biomes") || Key == TEXT("Waters"))
            {
                const bool bIsWaterArray = (Key == TEXT("Waters"));
                const TCHAR* SyncLabel = bIsWaterArray
                    ? TEXT("Sync ;WATER Nodes from 3D Files")
                    : TEXT("Sync ;BIOME Nodes from 3D Files");
                auto AddTypedRegion = [this, Object, Key, SectionPath, bIsWaterArray](const TCHAR* ShapeName)
                {
                    if (bRawDirty) { Message = TEXT("Apply JSON first."); return; }
                    const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
                    TArray<TSharedPtr<FJsonValue>> Values;
                    if (Object->TryGetArrayField(Key, ExistingArr) && ExistingArr) Values = *ExistingArr;
                    Remember();
                    const int32 NewIndex = Values.Num();
                    TSharedPtr<FJsonObject> EntryObj = V3DProjectEditor::EntryTemplate(Key);
                    if (!EntryObj.IsValid()) EntryObj = MakeShared<FJsonObject>();
                    EntryObj->SetStringField(TEXT("Name"),
                        FString::Printf(TEXT("%s_%d"), bIsWaterArray ? TEXT("WaterRegion") : TEXT("BiomeRegion"), NewIndex + 1));
                    EntryObj->SetStringField(TEXT("Shape"), ShapeName);
                    Values.Add(MakeShared<FJsonValueObject>(EntryObj));
                    Object->SetArrayField(Key, Values);
                    ExpandedSectionStates.Add(SectionPath, true);
                    ExpandedSectionStates.Add(FString::Printf(TEXT("%s[%d]"), *SectionPath, NewIndex), true);
                    Changed();
                };

                Nested->AddSlot().AutoHeight().Padding(0, 2, 0, 4)
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
                    [
                        MakeEditorButton(bIsWaterArray ? TEXT("+ Box Water") : TEXT("+ Box Biome"),
                            [AddTypedRegion]() { AddTypedRegion(TEXT("Box")); })
                    ]
                    + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
                    [
                        MakeEditorButton(bIsWaterArray ? TEXT("+ Sphere Water") : TEXT("+ Sphere Biome"),
                            [AddTypedRegion]() { AddTypedRegion(TEXT("Sphere")); })
                    ]
                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        MakeEditorButton(SyncLabel, [this]
                        {
                            if (bRawDirty) { Message = TEXT("Apply JSON first."); return; }
                            Remember();
                            Message = V3DNodeDiscovery::SyncModelNodes(Documents);
                            Changed();
                        })
                    ]
                ];
            }
            Nested->AddSlot().AutoHeight().Padding(0, 2, 0, 0)[MakeEditorButton(TEXT("Append item"), [this, Object, Key, SectionPath]
            {
                if (bRawDirty) return;
                const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
                if (!Object->TryGetArrayField(Key, ExistingArr) || !ExistingArr) return;
                Remember(); TArray<TSharedPtr<FJsonValue>> Values = *ExistingArr;
                const int32 NewIndex = Values.Num();
                if (Key == TEXT("Sounds") || Key == TEXT("WheelMeshNames")) Values.Add(MakeShared<FJsonValueString>(TEXT("")));
                else if (Key == TEXT("WheelHeightOffsets")) Values.Add(MakeShared<FJsonValueNumber>(0));
                else
                {
                    Values.Add(MakeShared<FJsonValueObject>(V3DProjectEditor::EntryTemplate(Key)));
                    // Auto-expand newly appended multi-field item for immediate editing.
                    ExpandedSectionStates.Add(FString::Printf(TEXT("%s[%d]"), *SectionPath, NewIndex), true);
                }
                Object->SetArrayField(Key, Values); Changed();
            })];
            const bool* SavedArrExpand = ExpandedSectionStates.Find(SectionPath);
            const bool bDefaultExpandArr = (Key == TEXT("Biomes") || Key == TEXT("Waters")) && !Array.IsEmpty();
            const bool bExpandArr = SavedArrExpand ? *SavedArrExpand : bDefaultExpandArr;
            PairCardBody->AddSlot().AutoHeight().Padding(4, 2, 0, 0)[SNew(SExpandableArea).InitiallyCollapsed(!bExpandArr)
                .OnAreaExpansionChanged_Lambda([WeakExpandSelf, SectionPath](bool bIsExpanded)
                {
                    if (UProjectEditorWidget* Self = WeakExpandSelf.Get())
                    {
                        Self->ExpandedSectionStates.Add(SectionPath, bIsExpanded);
                    }
                })
                .BorderImage(&EditorPanelBrush)
                .BorderBackgroundColor(Palette.Panel)
                .BodyBorderImage(&EditorCardInnerBrush)
                .BodyBorderBackgroundColor(Palette.Background)
                .Padding(FMargin(8.f, 8.f))
                .HeaderContent()[SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(FString::Printf(TEXT("%s [%d items]"), *Key, Array.Num())))]
                .BodyContent()[Nested]];
        }
        else if (Value->Type == EJson::Boolean)
        {
            const bool bChecked = Value->AsBool();
            const FLinearColor IndicatorBorder = bChecked
                ? FLinearColor(0.95f, 0.98f, 1.0f, 1.f)
                : (bDarkMode ? FLinearColor(0.55f, 0.62f, 0.74f, 1.f) : FLinearColor(0.38f, 0.46f, 0.58f, 1.f));
            const FLinearColor IndicatorFill = bChecked
                ? FLinearColor(0.08f, 0.30f, 0.62f, 1.f)
                : Palette.Background;
            const FLinearColor StateTextColor = bChecked
                ? FLinearColor(0.98f, 0.99f, 1.0f, 1.f)
                : Palette.Muted;

            PairCardBody->AddSlot().AutoHeight().HAlign(HAlign_Left).Padding(0, 2, 0, 0)
            [
                SNew(SCheckBox)
                .Style(&EditorCheckStyle)
                .IsChecked(bChecked ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
                .OnCheckStateChanged_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), Object, Key](ECheckBoxState State)
                { auto* Self = WeakThis.Get(); if (!Self || Self->bBusy || Self->bRawDirty || Self->bRebuildingForm || Self->bFormRefreshPending) return; Self->Remember(); Object->SetBoolField(Key, State == ECheckBoxState::Checked); Self->Changed(); })
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
                    [
                        SNew(SBorder)
                        .BorderImage(&EditorSwatchOuterBrush)
                        .BorderBackgroundColor(IndicatorBorder)
                        .Padding(2.f)
                        [
                            SNew(SBox).WidthOverride(18.f).HeightOverride(18.f)
                            [
                                SNew(SBorder)
                                .BorderImage(&EditorSwatchInnerBrush)
                                .BorderBackgroundColor(IndicatorFill)
                                .HAlign(HAlign_Center)
                                .VAlign(VAlign_Center)
                                .Padding(0.f)
                                [
                                    SNew(STextBlock)
                                    .TextStyle(&EditorTextStyle)
                                    .ColorAndOpacity(FSlateColor(FLinearColor(1.f, 1.f, 1.f, 1.f)))
                                    .Text(Text(bChecked ? TEXT("✓") : TEXT("")))
                                ]
                            ]
                        ]
                    ]
                    + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                    [
                        SNew(STextBlock)
                        .TextStyle(&EditorTextStyle)
                        .ColorAndOpacity(FSlateColor(StateTextColor))
                        .Text(Text(bChecked ? TEXT("ON (true)") : TEXT("OFF (false)")))
                    ]
                ]
            ];
        }
        else if (Key == TEXT("Shader") || Key == TEXT("MaterialMode") || Key == TEXT("TwoSided") || Key == TEXT("AssetType") || Key == TEXT("GameMode") || Key == TEXT("DefaultGameMode") || Key == TEXT("Preset") || Key == TEXT("WeatherPreset") || Key == TEXT("Match") || Key == TEXT("Operator") || Key == TEXT("Target") || Key == TEXT("Music") || Key == TEXT("Water") || Key == TEXT("Underwater") || Key == TEXT("EnvironmentMusic") || Key == TEXT("DefaultFootstep") || Key == TEXT("SoundList") || Key == TEXT("SoundEvent") || Key == TEXT("ModelType")
            || Key == TEXT("DynamicType") || Key == TEXT("ItemType") || Key == TEXT("VehicleType") || Key == TEXT("ProjectType")
            || Key == TEXT("DominantHand") || Key == TEXT("PrimaryHandOverride") || Key == TEXT("Hand")
            || Key == TEXT("Role") || Key == TEXT("Falloff") || Key == TEXT("Shape")
            || Key == TEXT("FrictionCombineMode") || Key == TEXT("RestitutionCombineMode") || Key == TEXT("CollisionProfile") || Key == TEXT("DefaultPhysicalMaterial") || Key == TEXT("PhysicalMaterial")
            || (Context == TEXT("Colliders") && Key == TEXT("Type")) || (Context == TEXT("Lights") && (Key == TEXT("Type") || Key == TEXT("Unit"))))
        {
            auto Options = MakeShared<TArray<TSharedPtr<FString>>>();
            FString DisplayValue = ValueText(Value);
            TArray<FString> Names;
            if (Key == TEXT("Shader")) Names = {TEXT("Default"), TEXT("Toon")};
            else if (Key == TEXT("MaterialMode")) Names = {TEXT("Auto"), TEXT("Opaque"), TEXT("Masked"), TEXT("Translucent")};
            else if (Key == TEXT("TwoSided")) Names = {TEXT("Auto"), TEXT("On"), TEXT("Off")};
            else if (Key == TEXT("GameMode") || Key == TEXT("DefaultGameMode")) Names = {TEXT("Creative"), TEXT("Survival")};
            else if (Key == TEXT("Preset") || Key == TEXT("WeatherPreset")) Names = {TEXT("clear"), TEXT("rain"), TEXT("snow")};
            else if (Key == TEXT("Match")) Names = {TEXT("All"), TEXT("Any")};
            else if (Key == TEXT("Operator")) Names = {TEXT("=="), TEXT("!="), TEXT(">"), TEXT(">="), TEXT("<"), TEXT("<=")};
            else if (Key == TEXT("Target")) Names = {TEXT("self"), TEXT("all")};
            else if (Key == TEXT("Music") || Key == TEXT("Water") || Key == TEXT("Underwater") || Key == TEXT("EnvironmentMusic")
                || Key == TEXT("DefaultFootstep") || Key == TEXT("SoundList") || Key == TEXT("SoundEvent"))
            {
                Names.Add(TEXT(""));
                TArray<FString> SoundEvents;
                CollectSoundEventNames(SoundEvents);
                for (const FString& Ev : SoundEvents) Names.AddUnique(Ev);
                if (!DisplayValue.IsEmpty()) Names.AddUnique(DisplayValue);
            }
            else if (Key == TEXT("AssetType")) Names = {TEXT("Model"), TEXT("Sound")};
            else if (Key == TEXT("ModelType")) Names = {TEXT("Static"), TEXT("Dynamic")};
            else if (Key == TEXT("DynamicType")) Names = {TEXT("Humanoid"), TEXT("Vehicle"), TEXT("Prop"), TEXT("Creature"), TEXT("Item")};
            else if (Key == TEXT("ItemType")) Names = {TEXT("Weapon"), TEXT("Tool"), TEXT("Misc")};
            else if (Key == TEXT("VehicleType")) Names = {TEXT("Car"), TEXT("Train")};
            else if (Key == TEXT("ProjectType")) Names = {TEXT("World"), TEXT("Module")};
            else if (Key == TEXT("DominantHand") || Key == TEXT("PrimaryHandOverride") || Key == TEXT("Hand")) Names = {TEXT("Right"), TEXT("Left")};
            else if (Key == TEXT("Role")) Names = {TEXT("Disabled"), TEXT("Primary"), TEXT("Secondary"), TEXT("Support")};
            else if (Key == TEXT("Falloff")) Names = {TEXT("Constant"), TEXT("Linear"), TEXT("InverseSquare")};
            else if (Key == TEXT("Shape")) Names = {TEXT("Box"), TEXT("Sphere"), TEXT("Convex")};
            else if (Key == TEXT("FrictionCombineMode") || Key == TEXT("RestitutionCombineMode")) Names = {TEXT("Average"), TEXT("Min"), TEXT("Multiply"), TEXT("Max")};
            else if (Key == TEXT("DefaultPhysicalMaterial") || Key == TEXT("PhysicalMaterial"))
            {
                if (Key == TEXT("DefaultPhysicalMaterial")) Names.Add(TEXT(""));
                TArray<FString> PhysList;
                CollectPhysicalMaterialNames(PhysList);
                for (const FString& PName : PhysList) Names.AddUnique(PName);
                if (!DisplayValue.IsEmpty()) Names.AddUnique(DisplayValue);
            }
            else if (Context == TEXT("Colliders") && Key == TEXT("Type")) Names = {TEXT("None"), TEXT("Sphere"), TEXT("Capsule"), TEXT("Box")};
            else if (Context == TEXT("Lights") && Key == TEXT("Type")) Names = {TEXT("Point"), TEXT("Spot"), TEXT("Rect")};
            else if (Context == TEXT("Lights") && Key == TEXT("Unit")) Names = {TEXT("Unitless"), TEXT("Candelas"), TEXT("Lumens"), TEXT("EV")};
            else if (Key == TEXT("CollisionProfile"))
            {
                if (const UCollisionProfile* Profiles = UCollisionProfile::Get())
                {
                    TArray<TSharedPtr<FName>> ProfileNames;
                    Profiles->GetProfileNames(ProfileNames);
                    for (const TSharedPtr<FName>& ProfileName : ProfileNames)
                    {
                        if (ProfileName.IsValid() && !ProfileName->IsNone())
                        {
                            Names.AddUnique(ProfileName->ToString());
                        }
                    }
                }
                if (Names.IsEmpty())
                {
                    Names = {TEXT("NoCollision"), TEXT("BlockAll"), TEXT("BlockAllDynamic"), TEXT("OverlapAll"),
                        TEXT("OverlapAllDynamic"), TEXT("IgnoreOnlyPawn"), TEXT("OverlapOnlyPawn"), TEXT("Pawn"),
                        TEXT("CharacterMesh"), TEXT("PhysicsActor"), TEXT("Vehicle"), TEXT("Trigger"), TEXT("Ragdoll")};
                }
                if (!DisplayValue.IsEmpty()) Names.AddUnique(DisplayValue);
            }
            for (const auto& Name : Names) Options->Add(MakeShared<FString>(Name));
            PairCardBody->AddSlot().AutoHeight()[SNew(SComboBox<TSharedPtr<FString>>).ComboBoxStyle(&EditorComboStyle).ItemStyle(&EditorRowStyle).OptionsSource(&Options.Get())
                .OnGenerateWidget_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), Options](TSharedPtr<FString> Item) { const auto* Self = WeakThis.Get(); return Self ? SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(Item.IsValid() ? Text(*Item) : FText::GetEmpty()) : SNew(STextBlock); })
                .OnSelectionChanged_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), Object, Key, Context, Options](TSharedPtr<FString> Item, ESelectInfo::Type Info)
                {
                    auto* Self = WeakThis.Get();
                    if (!Self || !Item || Self->bBusy || Self->bRawDirty || Self->bRebuildingForm || Self->bFormRefreshPending || Info == ESelectInfo::Direct) return;
                    Self->Remember();
                    if (Context == TEXT("Colliders") && Key == TEXT("Type"))
                    {
                        ChangeColliderType(Object, *Item);
                        Self->Changed();
                        return;
                    }
                    Object->SetStringField(Key, *Item);
                    if (Context == TEXT("Lights") && Key == TEXT("Type"))
                    {
                        NormalizeLightObject(Object, *Item);
                        Self->Changed();
                        return;
                    }
                    // Keep mutually exclusive discriminators and sub-configs consistent.
                    if (Key == TEXT("AssetType") && *Item == TEXT("Sound")) Object->RemoveField(TEXT("ModelType"));
                    if (Key == TEXT("ModelType") && *Item != TEXT("Dynamic"))
                    {
                        Object->RemoveField(TEXT("DynamicType"));
                        Object->RemoveField(TEXT("ItemType"));
                        Object->RemoveField(TEXT("VehicleType"));
                        Object->RemoveField(TEXT("Bones"));
                        Object->RemoveField(TEXT("VehicleTuning"));
                        Object->RemoveField(TEXT("TrainTuning"));
                    }
                    else if (Key == TEXT("DynamicType"))
                    {
                        if (*Item != TEXT("Item")) Object->RemoveField(TEXT("ItemType"));
                        else if (!Object->HasField(TEXT("ItemType"))) Object->SetStringField(TEXT("ItemType"), TEXT("Misc"));

                        if (*Item != TEXT("Vehicle"))
                        {
                            Object->RemoveField(TEXT("VehicleType"));
                            Object->RemoveField(TEXT("VehicleTuning"));
                            Object->RemoveField(TEXT("TrainTuning"));
                        }
                        else if (!Object->HasField(TEXT("VehicleType")))
                        {
                            Object->SetStringField(TEXT("VehicleType"), TEXT("Car"));
                        }

                        if (*Item == TEXT("Humanoid"))
                        {
                            Object->RemoveField(TEXT("GravityField"));
                        }
                        else
                        {
                            Object->RemoveField(TEXT("Bones"));
                        }
                    }
                    else if (Key == TEXT("VehicleType"))
                    {
                        if (*Item == TEXT("Train"))
                        {
                            Object->RemoveField(TEXT("VehicleTuning"));
                        }
                        else
                        {
                            Object->RemoveField(TEXT("TrainTuning"));
                        }
                    }
                    Self->Changed();
                })[SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(DisplayValue))]];
        }
        else if (bReadOnlyInForm)
        {
            PairCardBody->AddSlot().AutoHeight()
            [
                SNew(SEditableTextBox)
                .Style(&EditorInputStyle)
                .IsReadOnly(true)
                .Text(Text(ValueText(Value)))
                .ToolTipText(Text(TEXT("UUID is read-only in the form UI. Edit it in the Raw JSON panel if needed.")))
            ];
        }
        else
        {
            const EJson ExpectedType = Value->Type;
            const bool IsString = ExpectedType == EJson::String;
            TWeakObjectPtr<UProjectEditorWidget> WeakInputSelf(this);
            auto InputWidget = SNew(SEditableTextBox).Style(&EditorInputStyle).Text(Text(ValueText(Value)))
                .OnTextCommitted_Lambda([WeakInputSelf, Object, Key, Context, IsString, ExpectedType](const FText& TextValue, ETextCommit::Type)
                {
                    UProjectEditorWidget* Self = WeakInputSelf.Get();
                    if (!IsValid(Self)) return;
                    if (Self->bBusy || Self->bRawDirty || Self->bRebuildingForm || Self->bFormRefreshPending) { Self->Message = TEXT("Apply pending JSON before editing fields."); return; }
                    if (IsString)
                    {
                        FString ExistingStr;
                        if (Object->TryGetStringField(Key, ExistingStr) && ExistingStr == TextValue.ToString()) return;
                        Self->Remember(); Object->SetStringField(Key, TextValue.ToString()); Self->Changed(); return;
                    }
                    const auto Parsed = FSafeFileIO::ParseJsonText(TEXT("{\"v\":") + TextValue.ToString() + TEXT("}"), TEXT("Field"));
                    if (!Parsed.IsSuccess() || !Parsed.JsonObject.IsValid())
                    { Self->Message = TEXT("Invalid value/type for ") + Key + TEXT(". Use advanced JSON to change types."); return; }
                    const auto* Found = Parsed.JsonObject->Values.Find(TEXT("v"));
                    if (!Found || !Found->IsValid() || (*Found)->Type != ExpectedType)
                    { Self->Message = TEXT("Invalid value/type for ") + Key + TEXT(". Use advanced JSON to change types."); return; }
                    if (ExpectedType == EJson::Number)
                    {
                        double ExistingNum = 0.0;
                        if (Object->TryGetNumberField(Key, ExistingNum) && FMath::IsNearlyEqual(ExistingNum, (*Found)->AsNumber(), 1e-6))
                        {
                            return;
                        }
                    }
                    Self->Remember(); Object->SetField(Key, *Found);
                    if (Context == TEXT("Colliders")) EnforceColliderConstraints(Object, Key);
                    Self->Changed();
                });

            if (ExpectedType == EJson::Number)
            {
                double StepSize = 1.0;
                if (Key == TEXT("ScaleX") || Key == TEXT("ScaleY") || Key == TEXT("ScaleZ")) StepSize = 0.1;
                else if (Key == TEXT("Intensity")) StepSize = 100.0;
                else if (Key == TEXT("AttenuationRadius") || Key == TEXT("RadiusCm") || Key == TEXT("Range")) StepSize = 50.0;
                else if (Key == TEXT("X") || Key == TEXT("Y") || Key == TEXT("Z")
                    || Key == TEXT("DX") || Key == TEXT("DY") || Key == TEXT("DZ")
                    || Key == TEXT("Radius") || Key == TEXT("Height")
                    || Key == TEXT("Pitch") || Key == TEXT("Yaw") || Key == TEXT("Roll")
                    || Key == TEXT("SourceRadius") || Key == TEXT("SoftSourceRadius") || Key == TEXT("Length")
                    || Key == TEXT("InnerConeAngle") || Key == TEXT("OuterConeAngle")
                    || Key == TEXT("SourceWidth") || Key == TEXT("SourceHeight")
                    || Key == TEXT("BarnDoorAngle") || Key == TEXT("BarnDoorLength")) StepSize = 5.0;

                TWeakObjectPtr<UProjectEditorWidget> WeakNudgeSelf(this);
                auto MakeNudge = [WeakNudgeSelf, Object, Key, Context](const double Delta)
                {
                    return [WeakNudgeSelf, Object, Key, Context, Delta]
                    {
                        UProjectEditorWidget* Self = WeakNudgeSelf.Get();
                        if (!Self || Self->bBusy || Self->bRawDirty || Self->bRebuildingForm || Self->bFormRefreshPending) return;
                        double CurVal = 0.0;
                        if (!Object->TryGetNumberField(Key, CurVal) || !FMath::IsFinite(CurVal)) return;
                        Self->Remember();
                        Object->SetNumberField(Key, FMath::RoundToDouble((CurVal + Delta) * 1000.0) / 1000.0);
                        if (Context == TEXT("Colliders")) EnforceColliderConstraints(Object, Key);
                        Self->Changed();
                    };
                };

                PairCardBody->AddSlot().AutoHeight()
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 4, 0)[MakeEditorButton(TEXT("-"), MakeNudge(-StepSize))]
                    + SHorizontalBox::Slot().FillWidth(1)[InputWidget]
                    + SHorizontalBox::Slot().AutoWidth().Padding(4, 0, 0, 0)[MakeEditorButton(TEXT("+"), MakeNudge(StepSize))]
                ];
            }
            else
            {
                PairCardBody->AddSlot().AutoHeight()[InputWidget];
            }
        }

        Box->AddSlot().AutoHeight().Padding(0, 0, 0, 8)
        [
            SNew(SBorder)
            .BorderImage(&EditorCardOuterBrush)
            .BorderBackgroundColor(CardBorderColor(bDarkMode, false))
            .Padding(1.f)
            [
                SNew(SBorder)
                .BorderImage(&EditorCardInnerBrush)
                .BorderBackgroundColor(CardFillColor(Palette, bDarkMode, RowIndex, false))
                .Padding(FMargin(10.f, 8.f))
                [
                    PairCardBody
                ]
            ]
        ];
        ++RowIndex;
    }

    if (Context == TEXT("Colliders")) return;
    if (Depth == 0 && Current.IsValid() && Current->Path.EndsWith(TEXT("scripts/physmaterials.json"), ESearchCase::IgnoreCase)) return;

    // Context-aware smart pickers (PhysicalMaterials, FootstepMappings, WeatherOverrides) so users select from
    // project 3D files/materials/physical materials/weather presets instead of typing custom keys manually.
    if (Context == TEXT("PhysicalMaterials"))
    {
        // Adding PhysicalMaterials is handled by the dedicated top AddPhysicalMaterialsSection card
        // in scripts/physmaterials.json; material-to-physical mapping lives in each model JSON.
        return;
    }

    if (Context == TEXT("FootstepMappings"))
    {
        auto PhysOptions = MakeShared<TArray<TSharedPtr<FString>>>();
        TArray<FString> AllPhysNames;
        CollectPhysicalMaterialNames(AllPhysNames);
        for (const FString& Name : AllPhysNames)
        {
            if (!Object->HasField(Name)) PhysOptions->Add(MakeShared<FString>(Name));
        }
        auto SelectedPhys = MakeShared<FString>(PhysOptions->IsEmpty() ? FString() : *(*PhysOptions)[0]);
        Box->AddSlot().AutoHeight().Padding(0, 4, 0, 8)
        [
            SNew(SBorder).BorderImage(&EditorCardOuterBrush).BorderBackgroundColor(CardBorderColor(bDarkMode, true)).Padding(1.f)
            [
                SNew(SBorder).BorderImage(&EditorCardInnerBrush).BorderBackgroundColor(Palette.Panel).Padding(FMargin(10.f, 8.f))
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)
                    [
                        SNew(SComboBox<TSharedPtr<FString>>)
                        .ComboBoxStyle(&EditorComboStyle).ItemStyle(&EditorRowStyle)
                        .OptionsSource(&PhysOptions.Get())
                        .OnGenerateWidget_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), PhysOptions](TSharedPtr<FString> Item)
                        { const auto* Self = WeakThis.Get(); return Self ? SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(Item.IsValid() ? Text(*Item) : FText::GetEmpty()) : SNew(STextBlock); })
                        .OnSelectionChanged_Lambda([SelectedPhys](TSharedPtr<FString> Item, ESelectInfo::Type)
                        { if (Item.IsValid()) *SelectedPhys = *Item; })
                        [SNew(STextBlock).TextStyle(&EditorTextStyle).Text_Lambda([SelectedPhys]
                        { return SelectedPhys->IsEmpty() ? Text(TEXT("(Define PhysicalMaterials in scripts/physmaterials.json first)")) : Text(*SelectedPhys); })]
                    ]
                    + SHorizontalBox::Slot().AutoWidth()[MakeEditorButton(TEXT("+ Add Footstep"), [this, Object, SelectedPhys]
                    {
                        if (SelectedPhys->IsEmpty() || Object->HasField(*SelectedPhys) || bRawDirty)
                        { Message = TEXT("Select an available PhysicalMaterial first; Apply JSON first."); return; }
                        Remember();
                        Object->SetObjectField(*SelectedPhys, V3DProjectEditor::EntryTemplate(TEXT("FootstepMappings")));
                        Changed();
                    })]
                ]
            ]
        ];
        return;
    }

    if (Context == TEXT("WeatherOverrides"))
    {
        auto EnvOptions = MakeShared<TArray<TSharedPtr<FString>>>();
        for (const TCHAR* Preset : { TEXT("Rain"), TEXT("Snow") })
        {
            if (!Object->HasField(Preset)) EnvOptions->Add(MakeShared<FString>(Preset));
        }
        // Also offer configured biome names from config.json as custom environment options
        for (const auto& Doc : Documents)
        {
            if (Doc.IsValid() && Doc->Json.IsValid()
                && FPaths::GetCleanFilename(Doc->Path).Equals(TEXT("config.json"), ESearchCase::IgnoreCase))
            {
                const TArray<TSharedPtr<FJsonValue>>* BiomesArr = nullptr;
                if (Doc->Json->TryGetArrayField(TEXT("Biomes"), BiomesArr) && BiomesArr)
                {
                    for (const TSharedPtr<FJsonValue>& BVal : *BiomesArr)
                    {
                        FString BName;
                        if (BVal.IsValid() && BVal->Type == EJson::Object && BVal->AsObject()->TryGetStringField(TEXT("Name"), BName)
                            && !BName.IsEmpty() && !Object->HasField(BName))
                        {
                            EnvOptions->Add(MakeShared<FString>(BName));
                        }
                    }
                }
                break;
            }
        }
        EnvOptions->Add(MakeShared<FString>(TEXT("Custom...")));
        auto SelectedEnv = MakeShared<FString>(*(*EnvOptions)[0]);
        auto CustomEnvBox = SNew(SEditableTextBox).Style(&EditorInputStyle).HintText(Text(TEXT("Custom environment name")));

        Box->AddSlot().AutoHeight().Padding(0, 4, 0, 8)
        [
            SNew(SBorder).BorderImage(&EditorCardOuterBrush).BorderBackgroundColor(CardBorderColor(bDarkMode, true)).Padding(1.f)
            [
                SNew(SBorder).BorderImage(&EditorCardInnerBrush).BorderBackgroundColor(Palette.Panel).Padding(FMargin(10.f, 8.f))
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
                    [
                        SNew(SComboBox<TSharedPtr<FString>>)
                        .ComboBoxStyle(&EditorComboStyle).ItemStyle(&EditorRowStyle)
                        .OptionsSource(&EnvOptions.Get())
                        .OnGenerateWidget_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), EnvOptions](TSharedPtr<FString> Item)
                        { const auto* Self = WeakThis.Get(); return Self ? SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(Item.IsValid() ? Text(*Item) : FText::GetEmpty()) : SNew(STextBlock); })
                        .OnSelectionChanged_Lambda([SelectedEnv](TSharedPtr<FString> Item, ESelectInfo::Type)
                        { if (Item.IsValid()) *SelectedEnv = *Item; })
                        [SNew(STextBlock).TextStyle(&EditorTextStyle).Text_Lambda([SelectedEnv] { return Text(*SelectedEnv); })]
                    ]
                    + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)[CustomEnvBox]
                    + SHorizontalBox::Slot().AutoWidth()[MakeEditorButton(TEXT("+ Add Weather Sound"), [this, Object, SelectedEnv, CustomEnvBox]
                    {
                        const FString Key = (*SelectedEnv == TEXT("Custom..."))
                            ? CustomEnvBox->GetText().ToString().TrimStartAndEnd()
                            : *SelectedEnv;
                        if (Key.IsEmpty() || Object->HasField(Key) || bRawDirty)
                        { Message = TEXT("Choose Rain, Snow, or enter a new custom environment name."); return; }
                        Remember();
                        TSharedPtr<FJsonObject> Entry = V3DProjectEditor::EntryTemplate(TEXT("FootstepMappings"));
                        if (!Entry.IsValid()) Entry = MakeShared<FJsonObject>();
                        Entry->RemoveField(TEXT("WeatherOverrides"));
                        Object->SetObjectField(Key, Entry);
                        Changed();
                    })]
                ]
            ]
        ];
        return;
    }

    auto NewType = MakeShared<FString>(TEXT("String"));
    auto Types = MakeShared<TArray<TSharedPtr<FString>>>();
    for (const TCHAR* T : {TEXT("String"), TEXT("Number"), TEXT("Boolean"), TEXT("Object"), TEXT("Array")}) Types->Add(MakeShared<FString>(T));
    auto TypePicker = SNew(SComboBox<TSharedPtr<FString>>).ComboBoxStyle(&EditorComboStyle).ItemStyle(&EditorRowStyle).OptionsSource(&Types.Get())
        .OnGenerateWidget_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), Types](TSharedPtr<FString> T) { const auto* Self = WeakThis.Get(); return Self ? SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(T.IsValid() ? Text(*T) : FText::GetEmpty()) : SNew(STextBlock); })
        .OnSelectionChanged_Lambda([NewType, Types](TSharedPtr<FString> T, ESelectInfo::Type) { if (T) *NewType = *T; })
        [SNew(STextBlock).TextStyle(&EditorTextStyle).Text_Lambda([NewType] { return Text(*NewType); })];
    auto NewKey = SNew(SEditableTextBox).Style(&EditorInputStyle).HintText(Text(TEXT("New key (including custom keys)")));
    Box->AddSlot().AutoHeight().Padding(0, 4, 0, 8)
    [
        SNew(SBorder)
        .BorderImage(&EditorCardOuterBrush)
        .BorderBackgroundColor(CardBorderColor(bDarkMode, true))
        .Padding(1.f)
        [
            SNew(SBorder)
            .BorderImage(&EditorCardInnerBrush)
            .BorderBackgroundColor(Palette.Panel)
            .Padding(FMargin(10.f, 8.f))
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)[NewKey]
                + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)[TypePicker]
                + SHorizontalBox::Slot().AutoWidth()[MakeEditorButton(TEXT("Add key"), [this, Object, NewKey, NewType, Context]
                {
                    const FString Key = NewKey->GetText().ToString().TrimStartAndEnd();
                    if (Key.IsEmpty() || Object->HasField(Key) || bRawDirty) { Message = TEXT("Use a new non-empty key; Apply JSON first."); return; }
                    Remember();
                    const auto EntryDefaults = V3DProjectEditor::EntryTemplate(Context);
                    if (!EntryDefaults->Values.IsEmpty()) Object->SetObjectField(Key, EntryDefaults);
                    else if (*NewType == TEXT("Number")) Object->SetNumberField(Key, 0);
                    else if (*NewType == TEXT("Boolean")) Object->SetBoolField(Key, false);
                    else if (*NewType == TEXT("Object")) Object->SetObjectField(Key, MakeShared<FJsonObject>());
                    else if (*NewType == TEXT("Array")) Object->SetArrayField(Key, TArray<TSharedPtr<FJsonValue>>());
                    else Object->SetStringField(Key, TEXT(""));
                    Changed();
                })]
            ]
        ]
    ];
}

void UProjectEditorWidget::SaveAll(bool bBuild, bool bClose)
{
    if (bBusy || !ApplyRaw()) return;
    if (PreviewBuilder) { Message = TEXT("Wait for the preview to finish before Save/Build."); return; }
    bBusy = true; Message = TEXT("Validating and saving JSON...");
    // Detached snapshots only. UI is disabled for the whole transaction.
    TArray<FV3DEditorDocument> Copies;
    for (const auto& Doc : Documents) if (Doc.IsValid() && Doc->bDirty)
    {
        FV3DEditorDocument Copy;
        Copy.Path = Doc->Path; Copy.SourcePath = Doc->SourcePath; Copy.Label = Doc->Label;
        Copy.DiskText = Doc->DiskText; Copy.TextContent = Doc->TextContent;
        Copy.bIsV3SScript = Doc->bIsV3SScript; Copy.bDirty = true; Copy.bNewFile = Doc->bNewFile;
        Copy.Json = Doc->bIsV3SScript ? nullptr : V3DProjectEditor::CloneObject(Doc->Json);
        Copies.Add(MoveTemp(Copy));
    }
    const FString Name = Project; const uint64 Token = RequestGeneration;
    TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    const bool Queued = FSafeFileIO::RunTrackedWorker([Weak, Token, Name, Copies = MoveTemp(Copies), bBuild, bClose]() mutable
    {
        FString Error; bool Success = true;
        // Reject schema errors before writing any file.
        for (auto& Doc : Copies) if (!V3DProjectEditor::Validate(Doc, Name, Error, &Copies)) { Success = false; break; }
        if (Success) for (auto& Doc : Copies) if (!V3DProjectEditor::Save(Doc, Name, Error, &Copies)) { Success = false; break; }
        TMap<FString, FString> SavedText;
        for (auto& Doc : Copies)
            if (!Doc.bDirty) SavedText.Add(MoveTemp(Doc.Path), MoveTemp(Doc.DiskText));
        FSafeFileIO::DispatchTrackedGameThread([Weak, Token, SavedText = MoveTemp(SavedText), Error, Success, bBuild, bClose]() mutable
        {
            auto* Self = Weak.Get(); if (!Self || Self->RequestGeneration != Token) return;
            Self->bBusy = false;
            for (auto& Doc : Self->Documents)
            {
                if (!Doc) continue;
                if (FString* Text = SavedText.Find(Doc->Path))
                {
                    Doc->DiskText = MoveTemp(*Text);
                    Doc->bDirty = Doc->bNewFile = false;
                }
            }
            Self->Message = Success ? TEXT("Saved. Existing built worlds are replaced only when Build succeeds.") : Error;
            if (Success && bBuild) Self->StartBuild();
            else if (Success && bClose) Self->Close();
        });
    });
    if (!Queued) { bBusy = false; Message = TEXT("Save queue is unavailable. Changes remain in Editor."); }
}

void UProjectEditorWidget::StartBuild()
{
    auto* Manager = UGameManagerSubSystem::GetSubSystem(this);
    if (!Manager || Manager->IsProjectBuildInProgress()) { Message = TEXT("A build is already running."); return; }
    BuildStatus = CreateWidget<UBuildStatusWidget>(GetOwningPlayer());
    if (!BuildStatus) { Message = TEXT("Cannot create Build status."); return; }
    BuildStatus->OnConfirmed.AddDynamic(this, &UProjectEditorWidget::BuildConfirmed);
    BuildStatus->AddToPlayerScreen(60);
    BuildStatus->BeginObservingBuild(Project);
    SetVisibility(ESlateVisibility::Collapsed);
    if (!Manager->BuildProjectByName(Project)) BuildStatus->ReportBuildRejected(Manager->GetLastMessage());
}
void UProjectEditorWidget::BuildConfirmed()
{
    if (IsValid(BuildStatus))
    {
        BuildStatus->OnConfirmed.RemoveDynamic(this, &UProjectEditorWidget::BuildConfirmed);
        BuildStatus->StopObservingBuild();
        BuildStatus->RemoveFromParent();
    }
    BuildStatus = nullptr;
    SetVisibility(ESlateVisibility::Visible);
}
bool UProjectEditorWidget::HasUnsavedChanges() const
{
    if (bRawDirty) return true;
    for (const auto& Document : Documents) if (Document && Document->bDirty) return true;
    return false;
}
void UProjectEditorWidget::RequestBack()
{
    if (bBusy || BuildStatus) return;
    if (HasUnsavedChanges()) bConfirmBack = true;
    else Close();
}
void UProjectEditorWidget::HandleEscapeKey()
{
    if (bShowFileBrowser) CloseFileBrowser(); else if (bConfirmBack) bConfirmBack = false; else RequestBack();
}
FReply UProjectEditorWidget::NativeOnKeyDown(const FGeometry& Geometry, const FKeyEvent& Event)
{
    if (!Event.IsRepeat() && Event.GetKey() == EKeys::Escape)
    {
        HandleEscapeKey();
        return FReply::Handled();
    }
    return Super::NativeOnKeyDown(Geometry, Event);
}
void UProjectEditorWidget::Close()
{
    if (bBusy) return;
    RemoveFromParent(); OnClosed.ExecuteIfBound();
}
void UProjectEditorWidget::NativeDestruct()
{
    ++RequestGeneration;
    bBusy = false; bFormRefreshPending = false;
    CloseFileBrowser();
    ResetDiscoveryCaches();
    InvalidatePreview();
    if (IsValid(BuildStatus))
    {
        BuildStatus->OnConfirmed.RemoveDynamic(this, &UProjectEditorWidget::BuildConfirmed);
        BuildStatus->StopObservingBuild();
        BuildStatus->RemoveFromParent();
    }
    BuildStatus = nullptr;
    Super::NativeDestruct();
}
void UProjectEditorWidget::ReleaseSlateResources(bool bReleaseChildren)
{
    Super::ReleaseSlateResources(bReleaseChildren);
    bFormRefreshPending = false;
    List.Reset(); FormScrollBox.Reset(); Form.Reset(); Raw.Reset(); Preview.Reset(); JsonHighlighter.Reset(); V3SHighlighter.Reset(); V3SEditorBox.Reset(); V3SAutocompleteBox.Reset(); BrowserPathBox.Reset(); BrowserFilterBox.Reset(); BrowserListView.Reset(); NodeSearchResultsBox.Reset(); MaterialSearchResultsBox.Reset();
}

void UProjectEditorWidget::StartNodePreview(const FString& NodeName)
{
    if (bBusy || !Current || !ApplyRaw()) return;
    if (Current->SourcePath.IsEmpty() || FPaths::GetExtension(Current->SourcePath).Equals(TEXT("wav"), ESearchCase::IgnoreCase))
    { Message = TEXT("Select a model resource for per-node geometry preview."); return; }

    const FString CleanNode = NodeName.TrimStartAndEnd();
    if (CleanNode.IsEmpty()) return;

    if (PreviewBuilder)
    {
        PreviewBuilder->OnFinished.RemoveAll(this);
        PreviewBuilder->Cancel();
        PreviewBuilder = nullptr;
    }

    FString DynamicType;
    if (Current->Json.IsValid())
    {
        Current->Json->TryGetStringField(TEXT("DynamicType"), DynamicType);
    }
    const bool bIsHumanoid = DynamicType.Equals(TEXT("Humanoid"), ESearchCase::IgnoreCase);

    bPreviewAfterNodeScan = false;
    const uint64 Gen = ++NodePreviewGeneration;
    bNodePreviewLoading = true;
    FocusedPreviewNode = CleanNode;
    PreviewDocument = Current->Path;
    const FString SourcePath = Current->SourcePath;
    const FString DocPath = Current->Path;
    Message = FString::Printf(TEXT("Loading streaming node preview for '%s'..."), *CleanNode);
    RebuildNodeSearchResults();

    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakSelf, Gen, SourcePath, DocPath, CleanNode, bIsHumanoid]()
        {
            V3DNodeDiscovery::FNodePreviewGeometry Geom;
            FString Error;
            const bool bOk = V3DNodeDiscovery::ExtractSingleNodeMesh(SourcePath, CleanNode, bIsHumanoid, Geom, Error);

            FSafeFileIO::DispatchTrackedGameThread(
                [WeakSelf, Gen, DocPath, CleanNode, bOk, Geom = MoveTemp(Geom), Error = MoveTemp(Error)]() mutable
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Gen != Self->NodePreviewGeneration) return;
                    Self->bNodePreviewLoading = false;
                    if (!Self->Current || Self->Current->Path != DocPath || !Self->Preview.IsValid()) return;

                    if (bOk)
                    {
                        Self->Preview->SetSingleNodeGeometry(CleanNode, MoveTemp(Geom.Edges), Geom.Bounds);
                        Self->Preview->SetOverlaysFromJson(Self->Current->Json);
                        Self->Message = FString::Printf(
                            TEXT("Node preview ready: '%s' (%d verts, %d tris, local space). LMB: Orbit, RMB: Pan, Wheel: Zoom."),
                            *CleanNode, Geom.VertexCount, Geom.TriangleCount);
                    }
                    else
                    {
                        Self->FocusedPreviewNode.Reset();
                        Self->Message = Error;
                    }
                    Self->RebuildNodeSearchResults();
                });
        });

    if (!bQueued)
    {
        bNodePreviewLoading = false;
        Message = TEXT("Preview worker queue is unavailable.");
    }
}

void UProjectEditorWidget::StartPreview()
{
    if (bBusy || !Current || !ApplyRaw()) return;
    if (auto* M = UGameManagerSubSystem::GetSubSystem(this); M && M->IsProjectBuildInProgress()) return;
    if (PreviewBuilder) { Message = TEXT("A model preview is already loading."); return; }
    if (Current->SourcePath.IsEmpty() || FPaths::GetExtension(Current->SourcePath).Equals(TEXT("wav"), ESearchCase::IgnoreCase))
    { Message = TEXT("Select a model resource for geometry preview."); return; }
    if (IFileManager::Get().FileSize(*Current->SourcePath) > 32ll * 1024 * 1024)
    {
        // Large 3D model (> 32 MiB): automatically stream a single node instead of loading the entire asset.
        FString TargetNode = FocusedPreviewNode;
        if (TargetNode.IsEmpty() && Current->Json.IsValid())
        {
            const TSharedPtr<FJsonObject>* MeshDataPtr = nullptr;
            if (Current->Json->TryGetObjectField(TEXT("MeshData"), MeshDataPtr) && MeshDataPtr && MeshDataPtr->IsValid())
            {
                for (const auto& Pair : (*MeshDataPtr)->Values)
                {
                    if (!Pair.Key.IsEmpty()) { TargetNode = Pair.Key; break; }
                }
            }
        }
        if (TargetNode.IsEmpty())
        {
            EnsureModelNodeNamesLoaded(Current->SourcePath);
            if (bLoadingNodeNames)
            {
                bPreviewAfterNodeScan = true;
                Message = TEXT("Reading model node names for preview...");
                return;
            }
            if (!CachedModelNodeNames.IsEmpty())
            {
                TargetNode = CachedModelNodeNames[0];
            }
        }
        if (!TargetNode.IsEmpty())
        {
            StartNodePreview(TargetNode);
            return;
        }
        Message = TEXT("Large model (> 32 MiB): select or add a node in Node Settings to preview it individually.");
        return;
    }
    ++NodePreviewGeneration;
    bPreviewAfterNodeScan = false;
    bNodePreviewLoading = false;
    FocusedPreviewNode.Reset();
    FModelDefinition Definition; FString Error;
    if (!ModelDefinitionJson::ValidateDefinition(Current->Json, Current->Path, Current->SourcePath, Definition, Error))
    { Message = Error; return; }
    PreviewBuilder = NewObject<UProjectSourceModelBuilder>(this);
    if (auto* R = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this); R && Definition.IsHumanoid())
    {
        PreviewBuilder->SetCharacterSkeletonOverride(R->DefaultCharacterSkeleton.LoadSynchronous());
    }
    PreviewDocument = Current->Path;
    PreviewBuilder->OnFinished.AddUObject(this, &UProjectEditorWidget::PreviewFinished);
    Message = TEXT("Loading read-only wireframe preview...");
    bool bAutoDetectLinkedInstances = false;
    const FString ConfigPath = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ConfigPath(Project));
    for (const auto& Doc : Documents)
    {
        if (Doc && Doc->Path == ConfigPath && Doc->Json)
        {
            Doc->Json->TryGetBoolField(V3DSimulatorJsonMetadata::AutoDetectLinkedInstances, bAutoDetectLinkedInstances);
            break;
        }
    }
    if (!PreviewBuilder->Start(Definition, V3DProjectEditor::Serialize(Current->Json), bAutoDetectLinkedInstances) && PreviewBuilder)
    { Message = PreviewBuilder->GetError(); PreviewBuilder = nullptr; }
}
void UProjectEditorWidget::PreviewFinished(UProjectSourceModelBuilder* Builder, bool bSuccess)
{
    if (Builder != PreviewBuilder) return;
    if (bSuccess && Preview && Current && Current->Path == PreviewDocument)
    {
        const auto Model = Builder->TakeBuildModel();
        Preview->SetModel(Model);
        Preview->SetOverlaysFromJson(Current->Json);
        const int32 AnimCount = Preview->GetAnimationCount();
        Message = AnimCount > 0
            ? FString::Printf(TEXT("Live preview ready with %d animation(s) playing (%s). Use Play/Pause/Prev/Next below preview."),
                AnimCount, *Preview->GetActiveAnimationName())
            : TEXT("Live preview ready (wireframe + Collider/Light/Transform/Hand overlays). LMB: Orbit, RMB: Pan, Wheel: Zoom.");
    }
    else if (!bSuccess && IsValid(Builder)) Message = Builder->GetError();
    PreviewBuilder = nullptr;
}


void UProjectEditorWidget::CreateNewV3SScript(const FString& PreferredRelPath)
{
    if (bBusy || Project.IsEmpty() || !ApplyRaw()) return;
    const FString Root = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project));
    FString RelPath = PreferredRelPath;
    if (RelPath.IsEmpty())
    {
        RelPath = TEXT("scripts/main.v3s");
        int32 Suffix = 1;
        auto ExistsRel = [&](const FString& Candidate)
        {
            const FString Full = FSafeFileIO::NormalizeFilePath(FPaths::Combine(Root, Candidate));
            for (const auto& Doc : Documents)
            {
                if (Doc && Doc->Path.Equals(Full, ESearchCase::IgnoreCase)) return true;
            }
            return IFileManager::Get().FileExists(*Full);
        };
        while (ExistsRel(RelPath))
        {
            RelPath = FString::Printf(TEXT("scripts/script_%d.v3s"), Suffix++);
        }
    }

    const FString FullPath = FSafeFileIO::NormalizeFilePath(FPaths::Combine(Root, RelPath));
    for (const auto& Doc : Documents)
    {
        if (Doc && Doc->Path.Equals(FullPath, ESearchCase::IgnoreCase))
        {
            InvalidatePreview();
            Current = Doc;
            bRawDirty = false;
            RefreshFiles();
            RefreshForm();
            if (List) List->SetSelection(Current, ESelectInfo::Direct);
            Message = TEXT("Opened V3S script: ") + Doc->Label;
            return;
        }
    }

    auto NewDoc = MakeShared<FV3DEditorDocument>();
    NewDoc->Path = FullPath;
    NewDoc->Label = RelPath;
    NewDoc->bIsV3SScript = true;
    NewDoc->bNewFile = true;
    NewDoc->bDirty = true;
    NewDoc->TextContent = FString();
    Documents.Add(NewDoc);

    InvalidatePreview();
    Current = NewDoc;
    bRawDirty = false;
    RefreshFiles();
    RefreshForm();
    if (List) List->SetSelection(Current, ESelectInfo::Direct);
    Message = TEXT("Created new V3S script: ") + NewDoc->Label + TEXT(" (press Save to write to disk).");
}

void UProjectEditorWidget::DeleteCurrentV3SScript()
{
    if (bBusy || !Current || !Current->bIsV3SScript) return;
    FString Err;
    if (!V3DProjectEditor::DeleteV3S(*Current, Project, Err))
    {
        Message = Err;
        return;
    }

    const FString DeletedLabel = Current->Label;
    const int32 RemovedIdx = Documents.IndexOfByKey(Current);
    Documents.Remove(Current);
    InvalidatePreview();
    bRawDirty = false;
    V3SCompileSummary.Reset();

    if (Documents.Num() > 0)
    {
        const int32 NextIdx = FMath::Clamp(RemovedIdx, 0, Documents.Num() - 1);
        Current = Documents[NextIdx];
    }
    else
    {
        Current.Reset();
    }

    RefreshFiles();
    RefreshForm();
    if (List && Current.IsValid()) List->SetSelection(Current, ESelectInfo::Direct);
    Message = TEXT("Deleted V3S script: ") + DeletedLabel;
}

bool UProjectEditorWidget::CompileCurrentV3SScript(bool bShowSuccessMessage)
{
    if (!Current || !Current->bIsV3SScript) return false;

    TArray<FV3DEditorDocument> Batch;
    Batch.Reserve(Documents.Num());
    for (const auto& Doc : Documents)
    {
        if (Doc && Doc->bIsV3SScript) Batch.Add(*Doc);
    }
    const auto Resolver = V3DProjectEditor::MakeV3SImportResolver(Project, Current->Path, &Batch);

    const FTCHARToUTF8 Utf8(*Current->TextContent);
    v3d::v3s::program Program;
    std::string Err;
    if (!v3d::v3s::compile(std::string(Utf8.Get(), static_cast<std::size_t>(Utf8.Length())), Program, Err, false, Resolver))
    {
        V3SCompileSummary = FString::Printf(TEXT("Compile error: %s"), UTF8_TO_TCHAR(Err.c_str()));
        Message = V3SCompileSummary;
        return false;
    }
    v3d::bytes Encoded;
    if (!v3d::encode(Program, Encoded, Err))
    {
        V3SCompileSummary = FString::Printf(TEXT("Encode error: %s"), UTF8_TO_TCHAR(Err.c_str()));
        Message = V3SCompileSummary;
        return false;
    }

    int32 FuncCount = 0;
    TArray<FString> EventLabels;
    for (const auto& Ep : Program.entries)
    {
        switch (Ep.kind)
        {
        case v3d::v3s::event_kind::function:    ++FuncCount; break;
        case v3d::v3s::event_kind::on_init:     EventLabels.Add(TEXT("init")); break;
        case v3d::v3s::event_kind::on_start:    EventLabels.Add(TEXT("on start")); break;
        case v3d::v3s::event_kind::on_tick:     EventLabels.Add(TEXT("on tick")); break;
        case v3d::v3s::event_kind::on_interact: EventLabels.Add(TEXT("on interact")); break;
        case v3d::v3s::event_kind::on_enter:    EventLabels.Add(TEXT("on enter")); break;
        case v3d::v3s::event_kind::on_exit:     EventLabels.Add(TEXT("on exit")); break;
        case v3d::v3s::event_kind::on_event:
            {
                const FString EvName = (Ep.name_id < Program.strings.size())
                    ? UTF8_TO_TCHAR(Program.strings[Ep.name_id].c_str())
                    : TEXT("");
                EventLabels.Add(FString::Printf(TEXT("on event(\"%s\")"), *EvName));
            }
            break;
        }
    }
    const FString EventsJoined = EventLabels.IsEmpty() ? TEXT("(none)") : FString::Join(EventLabels, TEXT(", "));
    V3SCompileSummary = FString::Printf(
        TEXT("V3S OK (v%s) · %d globals · %d functions · %d ops · %d bytes · Entries: %s"),
        UTF8_TO_TCHAR(v3d::v3s::spec_version_string),
        static_cast<int32>(Program.globals.size()),
        FuncCount,
        static_cast<int32>(Program.code.size()),
        static_cast<int32>(Encoded.size()),
        *EventsJoined);
    if (bShowSuccessMessage)
    {
        Message = V3SCompileSummary;
    }
    return true;
}

void UProjectEditorWidget::RefreshV3SProjectGlbIndex()
{
    V3SProjectGlbPaths.Reset();
    for (const auto& Doc : Documents)
    {
        if (!Doc || Doc->SourcePath.IsEmpty() || !V3DSourceModelImport::IsModelSource(Doc->SourcePath)) continue;
        const FString GlbName = FPaths::GetBaseFilename(Doc->SourcePath);
        if (!GlbName.IsEmpty())
        {
            V3SProjectGlbPaths.Add(GlbName, Doc->SourcePath);
        }
    }
    if (!Project.IsEmpty())
    {
        const FString Resources = FPaths::Combine(V3DSimulatorProjectWorkspace::ProjectRoot(Project), TEXT("resources"));
        if (IFileManager::Get().DirectoryExists(*Resources))
        {
            TArray<FString> FoundModels;
            IFileManager::Get().FindFilesRecursive(FoundModels, *Resources, TEXT("*.glb"), true, false);
            TArray<FString> FoundGltf;
            IFileManager::Get().FindFilesRecursive(FoundGltf, *Resources, TEXT("*.gltf"), true, false);
            FoundModels.Append(FoundGltf);
            for (const FString& Path : FoundModels)
            {
                const FString GlbName = FPaths::GetBaseFilename(Path);
                if (!GlbName.IsEmpty() && !V3SProjectGlbPaths.Contains(GlbName))
                {
                    V3SProjectGlbPaths.Add(GlbName, FSafeFileIO::NormalizeFilePath(Path));
                }
            }
        }
    }
}

void UProjectEditorWidget::EnsureV3SGlbMeshesLoaded(const FString& GlbName)
{
    const FString Key = GlbName.TrimStartAndEnd().ToLower();
    if (Key.IsEmpty() || V3SGlbMeshCache.Contains(Key) || V3SGlbMeshLoading.Contains(Key)) return;

    FString SourcePath;
    for (const TPair<FString, FString>& Pair : V3SProjectGlbPaths)
    {
        if (Pair.Key.Equals(GlbName, ESearchCase::IgnoreCase))
        {
            SourcePath = Pair.Value;
            break;
        }
    }
    if (SourcePath.IsEmpty()) return;

    V3SGlbMeshLoading.Add(Key);
    const uint64 Gen = V3SAutocompleteGen;
    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker([Weak, Gen, Key, SourcePath]()
    {
        TArray<FString> Names;
        V3DNodeDiscovery::ExtractModelNodeNames(SourcePath, Names);
        FSafeFileIO::DispatchTrackedGameThread([Weak, Gen, Key, Names = MoveTemp(Names)]() mutable
        {
            UProjectEditorWidget* Self = Weak.Get();
            if (!Self || Self->V3SAutocompleteGen != Gen) return;
            Self->V3SGlbMeshLoading.Remove(Key);
            Self->V3SGlbMeshCache.Add(Key, MoveTemp(Names));
            Self->UpdateV3SAutocomplete();
        });
    });
    if (!bQueued)
    {
        V3SGlbMeshLoading.Remove(Key);
    }
}

void UProjectEditorWidget::ApplyV3SCompletion(int32 ReplaceStartOffset, int32 ReplaceEndOffset, const FString& InsertText)
{
    if (!Current || !Current->bIsV3SScript) return;
    FString& TextRef = Current->TextContent;
    const int32 SafeStart = FMath::Clamp(ReplaceStartOffset, 0, TextRef.Len());
    const int32 SafeEnd = FMath::Clamp(ReplaceEndOffset, SafeStart, TextRef.Len());
    TextRef = TextRef.Left(SafeStart) + InsertText + TextRef.Mid(SafeEnd);
    Current->bDirty = true;
    bRawDirty = false;

    const int32 NewOffset = SafeStart + InsertText.Len();
    int32 LineIdx = 0;
    int32 ColIdx = 0;
    for (int32 I = 0; I < NewOffset && I < TextRef.Len(); ++I)
    {
        if (TextRef[I] == TEXT('\n')) { ++LineIdx; ColIdx = 0; }
        else if (TextRef[I] != TEXT('\r')) { ++ColIdx; }
    }
    V3SCursorLine = LineIdx;
    V3SCursorColumn = ColIdx;

    if (V3SEditorBox.IsValid())
    {
        TGuardValue<bool> Guard(bSettingV3SText, true);
        V3SEditorBox->SetText(V3DEditorUI::Text(TextRef));
        V3SEditorBox->GoTo(FTextLocation(LineIdx, ColIdx));
    }
    if (Raw.IsValid())
    {
        TGuardValue<bool> RawGuard(bSettingRaw, true);
        RawDraft = TextRef;
        Raw->SetText(V3DEditorUI::Text(RawDraft));
    }
    UpdateV3SAutocomplete();
}

void UProjectEditorWidget::UpdateV3SAutocomplete()
{
    using namespace V3DEditorUI;
    if (!V3SAutocompleteBox.IsValid() || !Current || !Current->bIsV3SScript) return;
    V3SAutocompleteBox->ClearChildren();

    const FString& FullText = Current->TextContent;
    // Convert (V3SCursorLine, V3SCursorColumn) into linear offset in FullText.
    int32 CursorOffset = FullText.Len();
    {
        int32 CurLine = 0;
        int32 CurCol = 0;
        for (int32 I = 0; I <= FullText.Len(); ++I)
        {
            if (CurLine == V3SCursorLine && CurCol == V3SCursorColumn)
            {
                CursorOffset = I;
                break;
            }
            if (I == FullText.Len()) { CursorOffset = I; break; }
            if (FullText[I] == TEXT('\n'))
            {
                if (CurLine == V3SCursorLine) { CursorOffset = I; break; }
                ++CurLine;
                CurCol = 0;
            }
            else if (FullText[I] != TEXT('\r'))
            {
                ++CurCol;
            }
        }
    }

    int32 LineStart = CursorOffset;
    while (LineStart > 0 && FullText[LineStart - 1] != TEXT('\n')) --LineStart;
    const FString LinePrefix = FullText.Mid(LineStart, CursorOffset - LineStart);

    struct FCompletionItem
    {
        FString Label;
        FString Insert;
        int32 ReplaceStart = 0;
        int32 ReplaceEnd = 0;
    };
    TArray<FCompletionItem> Items;
    V3SAutocompleteHeader.Reset();

    auto AddFiltered = [&](const TArray<FString>& Pool, const FString& FilterPrefix,
                           int32 RStart, int32 REnd, const FString& PrefixWrap, const FString& SuffixWrap)
    {
        for (const FString& Cand : Pool)
        {
            if (!FilterPrefix.IsEmpty() && !Cand.Contains(FilterPrefix, ESearchCase::IgnoreCase)) continue;
            Items.Add({Cand, PrefixWrap + Cand + SuffixWrap, RStart, REnd});
            if (Items.Num() >= 24) break;
        }
    };

    // Context 1: `find(` -> 1st arg (GLB names) or 2nd arg (Mesh names inside selected GLB)
    const int32 FindIdx = LinePrefix.Find(TEXT("find("), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
    bool bHandled = false;
    if (FindIdx != INDEX_NONE)
    {
        const FString AfterFind = LinePrefix.Mid(FindIdx + 5);
        // Ensure we haven't already closed this find(...) call.
        if (!AfterFind.Contains(TEXT(")")))
        {
            bHandled = true;
            const int32 CommaIdx = AfterFind.Find(TEXT(","));
            if (CommaIdx == INDEX_NONE)
            {
                // 1st argument: GLB name
                int32 ArgStartInLine = FindIdx + 5;
                while (ArgStartInLine < LinePrefix.Len() && FChar::IsWhitespace(LinePrefix[ArgStartInLine])) ++ArgStartInLine;
                FString Partial = LinePrefix.Mid(ArgStartInLine);
                Partial.RemoveFromStart(TEXT("\""));
                Partial.RemoveFromEnd(TEXT("\""));

                TArray<FString> GlbNames;
                V3SProjectGlbPaths.GetKeys(GlbNames);
                GlbNames.Sort();
                V3SAutocompleteHeader = GlbNames.IsEmpty()
                    ? TEXT("Autocomplete · find(glb, mesh): no .glb/.gltf models in project")
                    : FString::Printf(TEXT("Autocomplete · GLB models (%d) — select 1st arg of find(...)"), GlbNames.Num());
                AddFiltered(GlbNames, Partial, LineStart + ArgStartInLine, CursorOffset, TEXT("\""), TEXT("\", \""));
            }
            else
            {
                // 2nd argument: Mesh name inside the selected GLB
                FString FirstArg = AfterFind.Left(CommaIdx).TrimStartAndEnd();
                FirstArg.RemoveFromStart(TEXT("\""));
                FirstArg.RemoveFromEnd(TEXT("\""));
                FirstArg.RemoveFromStart(TEXT("'"));
                FirstArg.RemoveFromEnd(TEXT("'"));

                int32 Arg2StartInLine = FindIdx + 5 + CommaIdx + 1;
                while (Arg2StartInLine < LinePrefix.Len() && FChar::IsWhitespace(LinePrefix[Arg2StartInLine])) ++Arg2StartInLine;
                FString PartialMesh = LinePrefix.Mid(Arg2StartInLine);
                PartialMesh.RemoveFromStart(TEXT("\""));
                PartialMesh.RemoveFromEnd(TEXT("\""));

                const FString Key = FirstArg.ToLower();
                if (!V3SGlbMeshCache.Contains(Key))
                {
                    EnsureV3SGlbMeshesLoaded(FirstArg);
                    V3SAutocompleteHeader = FString::Printf(TEXT("Autocomplete · Loading meshes from \"%s\"..."), *FirstArg);
                }
                else
                {
                    const TArray<FString>& Meshes = V3SGlbMeshCache[Key];
                    V3SAutocompleteHeader = Meshes.IsEmpty()
                        ? FString::Printf(TEXT("Autocomplete · No meshes found in \"%s\""), *FirstArg)
                        : FString::Printf(TEXT("Autocomplete · Meshes in \"%s\" (%d)"), *FirstArg, Meshes.Num());
                    AddFiltered(Meshes, PartialMesh, LineStart + Arg2StartInLine, CursorOffset, TEXT("\""), TEXT("\")"));
                }
            }
        }
    }

    // Context 2: `import "` -> project .v3s files
    if (!bHandled)
    {
        const FString Trimmed = LinePrefix.TrimStart();
        if (Trimmed.StartsWith(TEXT("import ")))
        {
            const int32 QuoteIdx = LinePrefix.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
            if (QuoteIdx != INDEX_NONE)
            {
                const FString Partial = LinePrefix.Mid(QuoteIdx + 1);
                if (!Partial.Contains(TEXT("\"")))
                {
                    bHandled = true;
                    TArray<FString> ScriptFiles;
                    for (const auto& Doc : Documents)
                    {
                        if (!Doc || !Doc->bIsV3SScript || Doc == Current) continue;
                        ScriptFiles.AddUnique(FPaths::GetCleanFilename(Doc->Path));
                    }
                    ScriptFiles.Sort();
                    V3SAutocompleteHeader = ScriptFiles.IsEmpty()
                        ? TEXT("Autocomplete · import: no other .v3s files in project")
                        : TEXT("Autocomplete · import (.v3s files)");
                    AddFiltered(ScriptFiles, Partial, LineStart + QuoteIdx, CursorOffset, TEXT("\""), TEXT("\""));
                }
            }
        }
    }

    // Context 3: `<model>.` -> model properties & methods
    if (!bHandled)
    {
        int32 WordEnd = LinePrefix.Len();
        int32 WordStart = WordEnd;
        while (WordStart > 0 && (FChar::IsAlnum(LinePrefix[WordStart - 1]) || LinePrefix[WordStart - 1] == TEXT('_'))) --WordStart;
        if (WordStart > 0 && LinePrefix[WordStart - 1] == TEXT('.'))
        {
            bHandled = true;
            const FString PartialMember = LinePrefix.Mid(WordStart);
            static const TArray<FString> ModelMembers = {
                TEXT("pos"), TEXT("rot"), TEXT("scale"), TEXT("visible"), TEXT("collision"), TEXT("forward"),
                TEXT("tick("), TEXT("start("), TEXT("interact("), TEXT("enter("), TEXT("exit("), TEXT("on(\""),
                TEXT("spawn("), TEXT("move("), TEXT("rotate("), TEXT("set_pos("), TEXT("set_rot("), TEXT("set_scale("),
                TEXT("set_visible("), TEXT("set_collision("), TEXT("set_material("), TEXT("set_material_scalar("),
                TEXT("set_material_color("), TEXT("play_anim("), TEXT("stop_anim()"), TEXT("set_anim_rate("),
                TEXT("add_impulse("), TEXT("destroy()"), TEXT("exists()")
            };
            V3SAutocompleteHeader = TEXT("Autocomplete · Model properties & methods");
            AddFiltered(ModelMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
        }
        else if (WordEnd - WordStart >= 2)
        {
            // Context 4: General keyword / builtin prefix
            const FString Prefix = LinePrefix.Mid(WordStart);
            static const TArray<FString> GeneralTokens = {
                TEXT("model "), TEXT("import \""), TEXT("fn "), TEXT("if ("), TEXT("else"), TEXT("while ("),
                TEXT("return "), TEXT("true"), TEXT("false"),
                TEXT("find(\""), TEXT("vec3("), TEXT("get_player_pos()"), TEXT("get_time()"),
                TEXT("in_axis_range("), TEXT("axis_dist("), TEXT("distance("), TEXT("length("),
                TEXT("normalize("), TEXT("dot("), TEXT("cross("), TEXT("lerp("), TEXT("clamp("),
                TEXT("abs("), TEXT("min("), TEXT("max("), TEXT("sin("), TEXT("cos("), TEXT("sqrt("),
                TEXT("play_sound("), TEXT("emit_event("), TEXT("log(")
            };
            for (const FString& Tok : GeneralTokens)
            {
                if (Tok.StartsWith(Prefix, ESearchCase::IgnoreCase) && !Tok.Equals(Prefix, ESearchCase::CaseSensitive))
                {
                    Items.Add({Tok.TrimEnd(), Tok, LineStart + WordStart, CursorOffset});
                    if (Items.Num() >= 16) break;
                }
            }
            if (!Items.IsEmpty())
            {
                V3SAutocompleteHeader = TEXT("Autocomplete · V3S keywords & functions");
            }
        }
    }

    if (V3SAutocompleteHeader.IsEmpty() && Items.IsEmpty()) return;

    auto Wrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4, 4));
    for (const FCompletionItem& Item : Items)
    {
        Wrap->AddSlot()
        [
            MakeEditorButton(*Item.Label, [this, RStart = Item.ReplaceStart, REnd = Item.ReplaceEnd, Ins = Item.Insert]()
            {
                ApplyV3SCompletion(RStart, REnd, Ins);
            })
        ];
    }

    V3SAutocompleteBox->AddSlot().AutoHeight().Padding(0, 0, 0, 4)
    [
        SNew(SBorder)
        .BorderImage(&EditorPanelBrush)
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Panel) : FSlateColor::UseForeground(); })
        .Padding(6)
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)
            [
                SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true)
                .Text(Text(V3SAutocompleteHeader))
            ]
            + SVerticalBox::Slot().AutoHeight()[Wrap]
        ]
    ];
}

void UProjectEditorWidget::BuildV3SScriptEditor(const TSharedRef<SVerticalBox>& Box)
{
    using namespace V3DEditorUI;
    if (!Current || !Current->bIsV3SScript) return;
    if (!V3SHighlighter.IsValid())
    {
        V3SHighlighter = FV3DScriptSyntaxHighlighter::Create(bDarkMode, EditorTextStyle.Font);
    }

    RefreshV3SProjectGlbIndex();
    CompileCurrentV3SScript(false);

    auto ActionRow = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(6, 6));
    ActionRow->AddSlot()[MakeEditorButton(TEXT("Compile / Check V3S"), [this]
    {
        CompileCurrentV3SScript(true);
    })];
    ActionRow->AddSlot()[MakeEditorButton(TEXT("Delete V3S"), [this]
    {
        DeleteCurrentV3SScript();
    })];

    Box->AddSlot().AutoHeight().Padding(0, 0, 0, 8)[ActionRow];

    Box->AddSlot().AutoHeight().Padding(0, 0, 0, 8)
    [
        SNew(SBorder)
        .BorderImage(&EditorPanelBrush)
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Panel) : FSlateColor::UseForeground(); })
        .Padding(8)
        [
            SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true)
            .Text_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? V3DEditorUI::Text(Self->V3SCompileSummary) : FText::GetEmpty(); })
        ]
    ];

    Box->AddSlot().AutoHeight().Padding(0, 0, 0, 6)
    [
        SAssignNew(V3SAutocompleteBox, SVerticalBox)
    ];

    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    Box->AddSlot().AutoHeight().Padding(0, 0, 0, 8)
    [
        SNew(SBox).MinDesiredHeight(420.f)
        [
            SAssignNew(V3SEditorBox, SMultiLineEditableTextBox)
            .Style(&EditorInputStyle)
            .Font(EditorTextStyle.Font)
            .Marshaller(V3SHighlighter)
            .AutoWrapText(false)
            .OnCursorMoved_Lambda([WeakSelf](const FTextLocation& NewLoc)
            {
                UProjectEditorWidget* Self = WeakSelf.Get();
                if (!Self || Self->bSettingV3SText) return;
                Self->V3SCursorLine = NewLoc.GetLineIndex();
                Self->V3SCursorColumn = NewLoc.GetOffset();
                Self->UpdateV3SAutocomplete();
            })
            .OnTextChanged_Lambda([WeakSelf](const FText& NewVal)
            {
                UProjectEditorWidget* Self = WeakSelf.Get();
                if (!Self || Self->bSettingV3SText || !Self->Current || !Self->Current->bIsV3SScript) return;
                Self->Current->TextContent = NewVal.ToString();
                Self->Current->bDirty = true;
                Self->bRawDirty = false;
                if (Self->Raw.IsValid())
                {
                    TGuardValue<bool> RawGuard(Self->bSettingRaw, true);
                    Self->RawDraft = Self->Current->TextContent;
                    Self->Raw->SetText(V3DEditorUI::Text(Self->RawDraft));
                }
                Self->UpdateV3SAutocomplete();
            })
        ]
    ];

    if (V3SEditorBox.IsValid())
    {
        TGuardValue<bool> Guard(bSettingV3SText, true);
        V3SEditorBox->SetText(V3DEditorUI::Text(Current->TextContent));
    }
    V3SCursorLine = 0;
    V3SCursorColumn = 0;
    UpdateV3SAutocomplete();
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DEditorPreviewAccessorTest,
    "V3DSimulator.Editor.PreviewAccessorBounds",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FV3DEditorPreviewAccessorTest::RunTest(const FString&)
{
    using namespace V3DNodeDiscovery;
    // A node-less, non-indexed triangle; the first vertex has a one-byte view offset.
    // This also exercises the fallback name shown in the editor's search results.
    const auto Loaded = FSafeFileIO::ParseJsonText(TEXT(R"({"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"accessors":[{"bufferView":0,"componentType":5121,"count":3,"type":"VEC3"}],"bufferViews":[{"buffer":0,"byteOffset":1,"byteLength":11,"byteStride":4}]})"), TEXT("Preview fixture"));
    if (!TestTrue(TEXT("Fixture parsed"), Loaded.IsSuccess())) return false;
    TArray<uint8> Bytes = {42, 0,0,0,0, 1,0,0,0, 0,1,0};
    FMemoryReader Reader(Bytes);
    FGltfBufferSource Source;
    Source.GlbReader = &Reader;
    Source.GlbBinLength = Bytes.Num();
    FNodePreviewGeometry Geometry;
    FString Error;
    if (!TestTrue(TEXT("Preview unnamed mesh"), ExtractGltfNodeFromRoot(
        Loaded.JsonObject, Source, TEXT("MeshFile"), TEXT("MeshFile"), true, Geometry, Error))) return false;
    TestEqual(TEXT("All strided vertices counted"), Geometry.VertexCount, 3);
    TestEqual(TEXT("One closed triangle"), Geometry.Edges.Num(), 3);
    if (Geometry.Edges.Num() == 3)
    {
        TestTrue(TEXT("Triangle closes exactly"), Geometry.Edges[0].Key.Equals(Geometry.Edges[2].Value));
        TestTrue(TEXT("Coordinates converted to centimetres"),
            FMath::IsNearlyEqual((Geometry.Edges[0].Value - Geometry.Edges[0].Key).Size(), 100.0));
    }
    // Although the bytes still exist in the buffer, a view that omits the last byte
    // must not authorize a read into the next view.
    Loaded.JsonObject->GetArrayField(TEXT("bufferViews"))[0]->AsObject()->SetNumberField(TEXT("byteLength"), 10);
    Geometry = FNodePreviewGeometry();
    TestFalse(TEXT("Short declared view rejected"), ExtractGltfNodeFromRoot(
        Loaded.JsonObject, Source, TEXT("MeshFile"), TEXT("MeshFile"), true, Geometry, Error));
    return true;
}
#endif
