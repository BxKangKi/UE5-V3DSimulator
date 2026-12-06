// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "UI/ProjectEditorWidget.h"
#include "Script/V3DLuaVM.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SLeafWidget.h"
#include "Rendering/DrawElements.h"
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
#include "System/V3DRuntimeCustomNodes.h"
#include "System/V3DTagSubsystem.h"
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
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Images/SImage.h"
#include "Engine/Texture2D.h"
#include "TextureResource.h"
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
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Modules/ModuleManager.h"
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
        switch (V->Type)
        {
        case EJson::String:
            return V->AsString();
        case EJson::Boolean:
            return V->AsBool() ? TEXT("true") : TEXT("false");
        case EJson::Null:
            return TEXT("null");
        case EJson::Number:
        {
            const double Num = V->AsNumber();
            if (!FMath::IsFinite(Num)) return TEXT("0");
            const double Rounded = FMath::RoundToDouble(Num);
            if (FMath::Abs(Num - Rounded) < 1e-9 && FMath::Abs(Rounded) < 9007199254740992.0)
            {
                return FString::Printf(TEXT("%lld"), static_cast<int64>(Rounded));
            }
            return FString::SanitizeFloat(Num);
        }
        default:
        {
            auto Wrapper = MakeShared<FJsonObject>();
            Wrapper->SetField(TEXT("v"), V);
            FString S;
            FJsonSerializer::Serialize(Wrapper, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&S));
            const int32 Colon = S.Find(TEXT(":"));
            return Colon != INDEX_NONE && S.Len() > Colon + 2 ? S.Mid(Colon + 1, S.Len() - Colon - 2) : FString();
        }
        }
    }

    FSlateBrush MakeOutlinedBrush(const FLinearColor& FillColor, const FLinearColor& OutlineColor,
        const float CornerRadius = 5.f, const float OutlineWidth = 2.f)
    {
        return V3DHUDStyle::MakeRoundedPanelBrush(
            FillColor, FVector4(CornerRadius, CornerRadius, CornerRadius, CornerRadius),
            OutlineColor, OutlineWidth);
    }

    FLinearColor CardBorderColor(const bool bDarkMode, const bool bOptional = false)
    {
        if (bDarkMode)
        {
            return bOptional
                ? FLinearColor(0.20f, 0.24f, 0.32f, 1.f)
                : FLinearColor(0.26f, 0.33f, 0.44f, 1.f);
        }
        return bOptional
            ? FLinearColor(0.76f, 0.81f, 0.88f, 1.f)
            : FLinearColor(0.68f, 0.75f, 0.85f, 1.f);
    }

    FLinearColor HierarchyRailColor(const bool bDarkMode, const int32 Depth)
    {
        static const FLinearColor DarkRails[] = {
            FLinearColor(0.24f, 0.56f, 0.96f, 0.90f),
            FLinearColor(0.18f, 0.72f, 0.68f, 0.88f),
            FLinearColor(0.58f, 0.46f, 0.94f, 0.86f),
            FLinearColor(0.86f, 0.62f, 0.26f, 0.84f),
        };
        static const FLinearColor LightRails[] = {
            FLinearColor(0.16f, 0.44f, 0.88f, 0.85f),
            FLinearColor(0.10f, 0.58f, 0.54f, 0.82f),
            FLinearColor(0.46f, 0.34f, 0.82f, 0.80f),
            FLinearColor(0.76f, 0.50f, 0.14f, 0.78f),
        };
        const int32 Idx = FMath::Clamp(Depth, 0, 3);
        return bDarkMode ? DarkRails[Idx] : LightRails[Idx];
    }

    FLinearColor CardFillColor(const V3DHUDStyle::FAuthoringPalette& Palette, const bool bDarkMode,
        const int32 RowIndex, const bool bOptional = false, const int32 Depth = 0)
    {
        if (bOptional)
        {
            return Palette.Background;
        }
        const float DepthShift = static_cast<float>(FMath::Clamp(Depth, 0, 4)) * (bDarkMode ? 0.012f : -0.016f);
        if (bDarkMode)
        {
            const FLinearColor Base = (RowIndex % 2 == 0)
                ? FLinearColor(0.068f, 0.082f, 0.110f, 1.f)
                : FLinearColor(0.088f, 0.104f, 0.138f, 1.f);
            return FLinearColor(
                FMath::Clamp(Base.R + DepthShift, 0.02f, 0.22f),
                FMath::Clamp(Base.G + DepthShift, 0.025f, 0.24f),
                FMath::Clamp(Base.B + DepthShift * 1.2f, 0.035f, 0.28f), 1.f);
        }
        const FLinearColor Base = (RowIndex % 2 == 0)
            ? FLinearColor(0.955f, 0.968f, 0.988f, 1.f)
            : FLinearColor(0.918f, 0.940f, 0.972f, 1.f);
        return FLinearColor(
            FMath::Clamp(Base.R + DepthShift, 0.80f, 0.99f),
            FMath::Clamp(Base.G + DepthShift, 0.83f, 0.99f),
            FMath::Clamp(Base.B + DepthShift * 0.7f, 0.88f, 1.00f), 1.f);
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
 * Slate syntax-highlighting marshaller for Lua (Virtual 3D Script) files.
 * Highlights keywords, event hooks, 3D/math builtins, comments, strings, numbers, and braces.
 */
struct FV3DExplorerRow
{
    bool bIsFolder = false;
    FString FolderKey;
    FString RelPath;
    FString ParentFolderKey;
    FString DisplayName;
    int32 Depth = 0;
    int32 FileCount = 0;
    TSharedPtr<FV3DEditorDocument> Document;
};

class FV3DLuaSyntaxHighlighter : public FBaseTextLayoutMarshaller
{
public:
    static TSharedRef<FV3DLuaSyntaxHighlighter> Create(const bool bInDarkMode, const FSlateFontInfo& InFont)
    {
        return MakeShareable(new FV3DLuaSyntaxHighlighter(bInDarkMode, InFont));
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
    FV3DLuaSyntaxHighlighter(const bool bInDarkMode, const FSlateFontInfo& InFont)
    {
        SetTheme(bInDarkMode, InFont);
    }

    static bool IsIdentStart(const TCHAR Ch) { return FChar::IsAlpha(Ch) || Ch == TEXT('_'); }
    static bool IsIdentChar(const TCHAR Ch)  { return FChar::IsAlnum(Ch) || Ch == TEXT('_'); }

    static bool IsKeyword(const FString& Tok)
    {
        static const TSet<FString> Keywords = {
            TEXT("and"), TEXT("break"), TEXT("do"), TEXT("else"), TEXT("elseif"), TEXT("end"),
            TEXT("false"), TEXT("for"), TEXT("function"), TEXT("global"), TEXT("goto"), TEXT("if"),
            TEXT("in"), TEXT("local"), TEXT("nil"), TEXT("not"), TEXT("or"), TEXT("repeat"),
            TEXT("return"), TEXT("then"), TEXT("true"), TEXT("until"), TEXT("while")
        };
        return Keywords.Contains(Tok);
    }

    static bool IsBuiltin(const FString& Tok)
    {
        static const TSet<FString> Builtins = {
            TEXT("model"), TEXT("findModel"), TEXT("system"), TEXT("player"), TEXT("world"),
            TEXT("sound"), TEXT("input"), TEXT("hud"), TEXT("chat"), TEXT("state"),
            TEXT("timer"), TEXT("parallel"), TEXT("tag"), TEXT("tags"), TEXT("nav"),
            TEXT("ai"), TEXT("camera"), TEXT("storage"), TEXT("physics"), TEXT("vec3"),
            TEXT("expose"), TEXT("registerFunction"), TEXT("onEvent"), TEXT("require"),
            TEXT("Start"), TEXT("Tick"), TEXT("Destroy"),
            TEXT("main"), TEXT("awake"), TEXT("start"), TEXT("tick"), TEXT("exit"),
            TEXT("quit"), TEXT("loadWorld"), TEXT("dt"), TEXT("time"), TEXT("fps"),
            TEXT("transform"), TEXT("material"), TEXT("anim"),
            TEXT("translate"), TEXT("setPosition"), TEXT("getPosition"), TEXT("teleport"), TEXT("move"),
            TEXT("rotate"), TEXT("setRotation"), TEXT("getRotation"), TEXT("scale"),
            TEXT("setScale"), TEXT("getScale"), TEXT("getForward"), TEXT("lookAt"),
            TEXT("spawn"), TEXT("destroy"), TEXT("kill"), TEXT("exists"),
            TEXT("setVisible"), TEXT("isVisible"), TEXT("onTick"), TEXT("onInteract"),
            TEXT("onEnter"), TEXT("onExit"), TEXT("addImpulse"), TEXT("setVelocity"),
            TEXT("getVelocity"), TEXT("setEnabled"), TEXT("setSimulate"), TEXT("setCollision"), TEXT("getCollision"),
            TEXT("raycast"), TEXT("overlapSphere"), TEXT("emit"), TEXT("broadcast"),
            TEXT("moveTo"), TEXT("findPath"), TEXT("isMoving"),
            TEXT("infer"), TEXT("encode"), TEXT("decode"), TEXT("backend"),
            TEXT("getFOV"), TEXT("setFOV"), TEXT("shake"),
            TEXT("getHealth"), TEXT("setHealth"), TEXT("getMaxHealth"), TEXT("setMaxHealth"),
            TEXT("heal"), TEXT("damage"), TEXT("respawn"), TEXT("isPaused"), TEXT("setPaused"),
            TEXT("setScalar"), TEXT("setColor"), TEXT("play"), TEXT("stop"), TEXT("setRate"),
            TEXT("forChunks"), TEXT("distanceBatch"), TEXT("raycastBatch"), TEXT("threadCount"),
            TEXT("print"), TEXT("log"), TEXT("pairs"), TEXT("ipairs"), TEXT("next"),
            TEXT("tonumber"), TEXT("tostring"), TEXT("type"), TEXT("pcall"), TEXT("xpcall"),
            TEXT("select"), TEXT("assert"), TEXT("error"), TEXT("math"), TEXT("string"),
            TEXT("table"), TEXT("utf8"), TEXT("coroutine")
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
            if (Ch == TEXT('-') && Index + 1 < Len && Str[Index + 1] == TEXT('-'))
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
            if (Ch == TEXT('"') || Ch == TEXT('\''))
            {
                const TCHAR Quote = Ch;
                const int32 Start = Index++;
                bool bEscaped = false;
                while (Index < Len)
                {
                    const TCHAR C = Str[Index++];
                    if (bEscaped) { bEscaped = false; continue; }
                    if (C == TEXT('\\')) { bEscaped = true; continue; }
                    if (C == Quote) break;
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
                const bool bSupportedAsset = V3DSourceModelImport::IsModelSource(Name)
                    || V3DSimulatorAssetTypes::IsImageExtension(Name)
                    || FPaths::GetExtension(Name).Equals(TEXT("wav"), ESearchCase::IgnoreCase);
                return Name.StartsWith(TEXT(".")) || (!bDirectories && !bSupportedAsset);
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

class SV3DPencilIcon : public SLeafWidget
{
public:
    SLATE_BEGIN_ARGS(SV3DPencilIcon)
        : _IconSize(13.0f)
        , _ColorAndOpacity(FSlateColor::UseForeground())
    {}
        SLATE_ARGUMENT(float, IconSize)
        SLATE_ATTRIBUTE(FSlateColor, ColorAndOpacity)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs)
    {
        IconSize = FMath::Max(8.0f, InArgs._IconSize);
        ColorAndOpacity = InArgs._ColorAndOpacity;
    }

    virtual FVector2D ComputeDesiredSize(float) const override
    {
        return FVector2D(IconSize, IconSize);
    }

    virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry,
        const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements,
        int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
    {
        const bool bEnabled = ShouldBeEnabled(bParentEnabled);
        const ESlateDrawEffect DrawEffects = bEnabled ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect;
        FLinearColor Color = ColorAndOpacity.Get().GetColor(InWidgetStyle);
        if (!bEnabled) Color.A *= 0.45f;

        const FVector2f Size = AllottedGeometry.GetLocalSize();
        const float S = FMath::Min(Size.X, Size.Y);
        const FVector2f Origin((Size.X - S) * 0.5f, (Size.Y - S) * 0.5f);
        auto Pt = [&](float Ux, float Uy) -> FVector2f
        {
            return Origin + FVector2f(Ux * S, Uy * S);
        };

        // Crisp diagonal pencil outline: nib at bottom-left, body + eraser at top-right.
        const TArray<FVector2f> Outline = {
            Pt(0.14f, 0.86f), // tip
            Pt(0.24f, 0.58f), // nib top-left
            Pt(0.70f, 0.12f), // shaft top-left
            Pt(0.88f, 0.30f), // shaft top-right
            Pt(0.42f, 0.76f), // nib bottom-right
            Pt(0.14f, 0.86f)  // back to tip
        };
        FSlateDrawElement::MakeLines(OutDrawElements, LayerId, AllottedGeometry.ToPaintGeometry(),
            Outline, DrawEffects, Color, true, 1.4f);

        // Eraser ferrule divider line
        const TArray<FVector2f> Ferrule = { Pt(0.58f, 0.24f), Pt(0.76f, 0.42f) };
        FSlateDrawElement::MakeLines(OutDrawElements, LayerId, AllottedGeometry.ToPaintGeometry(),
            Ferrule, DrawEffects, Color, true, 1.3f);

        // Nib collar divider line
        const TArray<FVector2f> Collar = { Pt(0.24f, 0.58f), Pt(0.42f, 0.76f) };
        FSlateDrawElement::MakeLines(OutDrawElements, LayerId, AllottedGeometry.ToPaintGeometry(),
            Collar, DrawEffects, Color, true, 1.2f);

        return LayerId + 1;
    }

private:
    float IconSize = 13.0f;
    TAttribute<FSlateColor> ColorAndOpacity;
};

UProjectEditorWidget::UProjectEditorWidget(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    ApplyEditorTheme();
}

void UProjectEditorWidget::ApplyEditorTheme()
{
    if (!IsValid(FontObject))
    {
        FontObject = V3DHUDStyle::FindFontRuntime();
    }
    CachedPalette = V3DHUDStyle::GetAuthoringPalette(bDarkMode);
    const V3DHUDStyle::FAuthoringPalette& Palette = CachedPalette;

    EditorTextStyle = FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText");
    V3DHUDStyle::ApplyFont(EditorTextStyle.Font, FontObject, 16, 0);
    EditorTextStyle.ColorAndOpacity = FSlateColor(Palette.Text);

    EditorDangerTextStyle = EditorTextStyle;
    EditorDangerTextStyle.ColorAndOpacity = FSlateColor(Palette.DangerText);

    EditorBadgeTextStyle = EditorTextStyle;
    V3DHUDStyle::ApplyFont(EditorBadgeTextStyle.Font, FontObject, 13, 0);
    EditorBadgeTextStyle.ColorAndOpacity = FSlateColor(Palette.Muted);

    TitleFont = EditorTextStyle.Font;
    V3DHUDStyle::ApplyFont(TitleFont, FontObject, 36, 0);

    EditorPanelBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(8.f, 8.f, 8.f, 8.f), FLinearColor::Transparent, 0.f);
    EditorCardOuterBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(8.f, 8.f, 8.f, 8.f), FLinearColor::Transparent, 0.f);
    EditorCardInnerBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(7.f, 7.f, 7.f, 7.f), FLinearColor::Transparent, 0.f);
    EditorSwatchOuterBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(4.f, 4.f, 4.f, 4.f), FLinearColor::Transparent, 0.f);
    EditorSwatchInnerBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(3.f, 3.f, 3.f, 3.f), FLinearColor::Transparent, 0.f);
    EditorHierarchyRailBrush = V3DHUDStyle::MakeRoundedPanelBrush(FLinearColor::White, FVector4(2.f, 2.f, 2.f, 2.f), FLinearColor::Transparent, 0.f);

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

    EditorDangerButtonStyle = EditorButtonStyle;
    EditorDangerButtonStyle.Normal = V3DHUDStyle::MakeRoundedPanelBrush(Palette.Danger, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorDangerButtonStyle.Hovered = V3DHUDStyle::MakeRoundedPanelBrush(Palette.DangerHover, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorDangerButtonStyle.Pressed = V3DHUDStyle::MakeRoundedPanelBrush(Palette.DangerPressed, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorDangerButtonStyle.Disabled = V3DHUDStyle::MakeRoundedPanelBrush(
        FLinearColor(Palette.Danger.R * 0.5f, Palette.Danger.G * 0.5f, Palette.Danger.B * 0.5f, 0.55f),
        FVector4(6.f, 6.f, 6.f, 6.f));
    EditorDangerButtonStyle.NormalForeground = EditorDangerButtonStyle.HoveredForeground =
        EditorDangerButtonStyle.PressedForeground = FSlateColor(Palette.DangerText);

    const FLinearColor SectionNormal = bDarkMode
        ? FLinearColor(0.095f, 0.118f, 0.158f, 1.f)
        : FLinearColor(0.875f, 0.910f, 0.960f, 1.f);
    const FLinearColor SectionHover = bDarkMode
        ? FLinearColor(0.145f, 0.185f, 0.255f, 1.f)
        : FLinearColor(0.790f, 0.855f, 0.945f, 1.f);
    const FLinearColor SectionPressed = bDarkMode
        ? FLinearColor(0.070f, 0.092f, 0.130f, 1.f)
        : FLinearColor(0.710f, 0.790f, 0.910f, 1.f);
    EditorSectionHeaderButtonStyle = EditorButtonStyle;
    EditorSectionHeaderButtonStyle.Normal = V3DHUDStyle::MakeRoundedPanelBrush(SectionNormal, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorSectionHeaderButtonStyle.Hovered = V3DHUDStyle::MakeRoundedPanelBrush(SectionHover, FVector4(6.f, 6.f, 6.f, 6.f));
    EditorSectionHeaderButtonStyle.Pressed = V3DHUDStyle::MakeRoundedPanelBrush(SectionPressed, FVector4(6.f, 6.f, 6.f, 6.f));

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
    if (!LuaHighlighter.IsValid())
    {
        LuaHighlighter = FV3DLuaSyntaxHighlighter::Create(bDarkMode, EditorTextStyle.Font);
    }
    else
    {
        LuaHighlighter->SetTheme(bDarkMode, EditorTextStyle.Font);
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

TSharedRef<SWidget> UProjectEditorWidget::MakeEditorButton(const TCHAR* Label, TFunction<void()> Action, const FMargin& InPadding)
{
    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    return SNew(SButton).ButtonStyle(&EditorButtonStyle).ContentPadding(InPadding)
        .OnClicked_Lambda([WeakSelf, Action = MoveTemp(Action)]()
        {
            if (WeakSelf.IsValid() && Action) Action();
            return FReply::Handled();
        })
        [SNew(STextBlock).TextStyle(&EditorTextStyle).Text(FText::FromString(Label))];
}

TSharedRef<SWidget> UProjectEditorWidget::MakeDangerButton(const TCHAR* Label, TFunction<void()> Action, const FMargin& InPadding)
{
    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    return SNew(SButton).ButtonStyle(&EditorDangerButtonStyle).ContentPadding(InPadding)
        .OnClicked_Lambda([WeakSelf, Action = MoveTemp(Action)]()
        {
            if (WeakSelf.IsValid() && Action) Action();
            return FReply::Handled();
        })
        [SNew(STextBlock).TextStyle(&EditorDangerTextStyle).Text(FText::FromString(Label))];
}

bool UProjectEditorWidget::IsFormSectionExpanded(const FString& SectionPath, const bool bDefaultExpanded) const
{
    if (const bool* Saved = ExpandedSectionStates.Find(SectionPath))
    {
        return *Saved;
    }
    return bDefaultExpanded;
}

void UProjectEditorWidget::SetFormSectionExpanded(const FString& SectionPath, const bool bExpanded)
{
    if (ExpandedSectionStates.Num() > 2048)
    {
        ExpandedSectionStates.Reset();
    }
    ExpandedSectionStates.Add(SectionPath, bExpanded);
}

void UProjectEditorWidget::SetAllFormSectionsExpanded(const bool bExpand)
{
    for (const FString& Path : ActiveFormSectionPaths)
    {
        ExpandedSectionStates.Add(Path, bExpand);
    }
}

void UProjectEditorWidget::ScrollToFormSection(const FString& ParentSectionPath, const FString& ChildSectionPath)
{
    const FString DocPrefix = (Current.IsValid() && !Current->Path.IsEmpty())
        ? (Current->Path + TEXT("/"))
        : FString();
    auto QualifyPath = [&DocPrefix](const FString& InPath) -> FString
    {
        if (InPath.IsEmpty() || DocPrefix.IsEmpty() || InPath.StartsWith(DocPrefix))
        {
            return InPath;
        }
        return DocPrefix + InPath;
    };

    const FString FullParentPath = QualifyPath(ParentSectionPath);
    const FString FullChildPath = QualifyPath(ChildSectionPath);

    if (!FullParentPath.IsEmpty())
    {
        SetFormSectionExpanded(FullParentPath, true);
    }
    if (!FullChildPath.IsEmpty())
    {
        SetFormSectionExpanded(FullChildPath, true);
    }
    if (!FormScrollBox.IsValid())
    {
        return;
    }

    if (FormScrollRestoreHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(FormScrollRestoreHandle);
        FormScrollRestoreHandle.Reset();
    }

    // Invalidate layout now so newly expanded section bodies are measured before scrolling.
    FormScrollBox->Invalidate(EInvalidateWidgetReason::Layout);
    if (Form.IsValid())
    {
        Form->Invalidate(EInvalidateWidgetReason::Layout);
    }

    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    FormScrollRestoreHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateLambda([WeakSelf, FullParentPath, FullChildPath](float)
        {
            if (UProjectEditorWidget* Self = WeakSelf.Get())
            {
                Self->FormScrollRestoreHandle.Reset();
                if (Self->FormScrollBox.IsValid())
                {
                    const TWeakPtr<SWidget>* Found = !FullChildPath.IsEmpty()
                        ? Self->FormSectionWidgets.Find(FullChildPath)
                        : nullptr;
                    if (!Found && !FullParentPath.IsEmpty())
                    {
                        Found = Self->FormSectionWidgets.Find(FullParentPath);
                    }
                    if (Found)
                    {
                        if (const TSharedPtr<SWidget> TargetWidget = Found->Pin())
                        {
                            Self->FormScrollBox->ScrollDescendantIntoView(
                                TargetWidget,
                                true,
                                EDescendantScrollDestination::TopOrLeft,
                                12.0f);
                        }
                    }
                }
            }
            return false;
        }), 0.0f);
}

TSharedRef<SWidget> UProjectEditorWidget::MakeCollapsibleSection(
    const FString& SectionPath,
    const FString& Title,
    const FString& CountBadge,
    const bool bDefaultExpanded,
    const int32 Depth,
    const TSharedRef<SWidget>& BodyContent,
    const TSharedPtr<SWidget>& ExtraHeaderActions)
{
    using namespace V3DEditorUI;
    ActiveFormSectionPaths.Add(SectionPath);
    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    const FLinearColor RailColor = HierarchyRailColor(bDarkMode, Depth);
    const FLinearColor BadgeFill = bDarkMode
        ? FLinearColor(0.055f, 0.068f, 0.095f, 0.90f)
        : FLinearColor(0.975f, 0.985f, 1.0f, 0.95f);

    auto HeaderButtonContent = SNew(SHorizontalBox)
        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
        [
            SNew(SBox).WidthOverride(22.f).HeightOverride(22.f).HAlign(HAlign_Center).VAlign(VAlign_Center)
            [
                SNew(STextBlock)
                .TextStyle(&EditorTextStyle)
                .ColorAndOpacity_Lambda([WeakSelf, SectionPath, bDefaultExpanded]() -> FSlateColor
                {
                    const auto* Self = WeakSelf.Get();
                    if (!Self) return FSlateColor::UseForeground();
                    const bool bOpen = Self->IsFormSectionExpanded(SectionPath, bDefaultExpanded);
                    return FSlateColor(bOpen ? Self->CachedPalette.Selection : Self->CachedPalette.Muted);
                })
                .Text_Lambda([WeakSelf, SectionPath, bDefaultExpanded]() -> FText
                {
                    const auto* Self = WeakSelf.Get();
                    const bool bOpen = Self ? Self->IsFormSectionExpanded(SectionPath, bDefaultExpanded) : bDefaultExpanded;
                    return Text(bOpen ? TEXT("v") : TEXT(">"));
                })
            ]
        ]
        + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
        [
            SNew(STextBlock)
            .TextStyle(&EditorTextStyle)
            .ColorAndOpacity(FSlateColor(CachedPalette.Text))
            .Text(Text(Title))
        ];

    if (!CountBadge.IsEmpty())
    {
        HeaderButtonContent->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(8.f, 0.f, 2.f, 0.f)
        [
            SNew(SBorder)
            .BorderImage(&EditorSwatchInnerBrush)
            .BorderBackgroundColor(BadgeFill)
            .Padding(FMargin(7.f, 2.f))
            [
                SNew(STextBlock)
                .TextStyle(&EditorBadgeTextStyle)
                .Text(Text(CountBadge))
            ]
        ];
    }

    auto HeaderRow = SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
        [
            SNew(SButton)
            .ButtonStyle(&EditorSectionHeaderButtonStyle)
            .ContentPadding(FMargin(10.f, 8.f))
            .ToolTipText(Text(TEXT("Click to expand or collapse this section")))
            .OnClicked_Lambda([WeakSelf, SectionPath, bDefaultExpanded]() -> FReply
            {
                if (auto* Self = WeakSelf.Get())
                {
                    const bool bNowOpen = Self->IsFormSectionExpanded(SectionPath, bDefaultExpanded);
                    Self->SetFormSectionExpanded(SectionPath, !bNowOpen);
                }
                return FReply::Handled();
            })
            [
                HeaderButtonContent
            ]
        ];

    if (ExtraHeaderActions.IsValid())
    {
        HeaderRow->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(6.f, 0.f, 0.f, 0.f)
        [
            ExtraHeaderActions.ToSharedRef()
        ];
    }

    TSharedRef<SWidget> SectionWidget = SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight()
        [
            HeaderRow
        ]
        + SVerticalBox::Slot().AutoHeight()
        [
            SNew(SBox)
            .Visibility_Lambda([WeakSelf, SectionPath, bDefaultExpanded]() -> EVisibility
            {
                const auto* Self = WeakSelf.Get();
                const bool bOpen = Self ? Self->IsFormSectionExpanded(SectionPath, bDefaultExpanded) : bDefaultExpanded;
                return bOpen ? EVisibility::Visible : EVisibility::Collapsed;
            })
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().AutoWidth().Padding(10.f, 6.f, 10.f, 4.f)
                [
                    SNew(SBox).WidthOverride(3.f)
                    [
                        SNew(SBorder)
                        .BorderImage(&EditorHierarchyRailBrush)
                        .BorderBackgroundColor(RailColor)
                    ]
                ]
                + SHorizontalBox::Slot().FillWidth(1.f).Padding(0.f, 6.f, 0.f, 2.f)
                [
                    BodyContent
                ]
            ]
        ];

    FormSectionWidgets.Add(SectionPath, SectionWidget);
    return SectionWidget;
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

    const TWeakObjectPtr<UProjectEditorWidget> WeakToolbarSelf(this);
    auto Toolbar = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8.0, 8.0));
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Save"), [WeakToolbarSelf] { if (auto* Self = WeakToolbarSelf.Get()) Self->SaveAll(false); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Save + Build"), [WeakToolbarSelf] { if (auto* Self = WeakToolbarSelf.Get()) Self->SaveAll(true); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Undo"), [WeakToolbarSelf]
    {
        auto* Self = WeakToolbarSelf.Get();
        if (!Self || !Self->ApplyRaw() || !Self->Current || Self->Current->Undo.IsEmpty()) return;
        const FString Prev = Self->Current->Undo.Pop();
        if (Self->Current->bIsLuaScript)
        {
            Self->Current->TextContent = Prev;
            Self->Changed();
            return;
        }
        const auto Parsed = FSafeFileIO::ParseJsonText(Prev, TEXT("Undo"));
        if (Parsed.IsSuccess()) { Self->Current->Json = Parsed.JsonObject; Self->Changed(); }
    })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Apply JSON"), [WeakToolbarSelf] { if (auto* Self = WeakToolbarSelf.Get()) Self->ApplyRaw(); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Reload file (discard)"), [WeakToolbarSelf]
    {
        auto* Self = WeakToolbarSelf.Get();
        if (!Self || Self->bBusy || !Self->Current) return;
        Self->Remember(); Self->bBusy = true;
        const uint64 Token = Self->RequestGeneration; const FString Path = Self->Current->Path;
        const bool Queued = FSafeFileIO::RunTrackedWorker([Weak = WeakToolbarSelf, Token, Path]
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
                auto* InnerSelf = Weak.Get(); if (!InnerSelf || InnerSelf->RequestGeneration != Token) return;
                InnerSelf->bBusy = false;
                const auto Doc = InnerSelf->Current;
                if (!Doc || Doc->Path != Path) return;
                if (Read)
                {
                    Doc->DiskText = MoveTemp(TextOnDisk);
                    if (Doc->bIsLuaScript)
                    {
                        Doc->TextContent = Doc->DiskText;
                        Doc->bDirty = Doc->bNewFile = false;
                        InnerSelf->InvalidatePreview(); InnerSelf->bRawDirty = false; InnerSelf->RefreshForm();
                        InnerSelf->Message = TEXT("Reloaded Lua script from disk.");
                    }
                    else
                    {
                        Doc->Json = Loaded.JsonObject; Doc->bDirty = Doc->bNewFile = false;
                        InnerSelf->InvalidatePreview(); InnerSelf->bRawDirty = false; InnerSelf->RefreshForm();
                        InnerSelf->Message = Loaded.IsSuccess()
                            ? TEXT("Reloaded from disk. Undo can restore the previous in-memory version.") : Loaded.Error;
                    }
                }
                else InnerSelf->Message = TEXT("Reload failed. Unsaved changes were retained.");
            });
        });
        if (!Queued) { Self->bBusy = false; Self->Message = TEXT("Reload queue unavailable."); }
    })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Refresh"), [WeakToolbarSelf] { if (auto* Self = WeakToolbarSelf.Get()) Self->RefreshProjectDocuments(); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Import 3D Asset"), [WeakToolbarSelf] { if (auto* Self = WeakToolbarSelf.Get()) Self->OpenFileBrowser(); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("+ New Lua"), [WeakToolbarSelf] { if (auto* Self = WeakToolbarSelf.Get()) Self->CreateNewLuaScript(); })];
    Toolbar->AddSlot()[MakeEditorButton(TEXT("Back"), [WeakToolbarSelf] { if (auto* Self = WeakToolbarSelf.Get()) Self->RequestBack(); })];

    auto Left = SNew(SVerticalBox);
    Left->AddSlot().AutoHeight().Padding(0,0,0,8)
    [
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
            [SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(TEXT("Project Explorer")))]
        + SHorizontalBox::Slot().AutoWidth().Padding(4,0,0,0)
            [MakeEditorButton(TEXT("+ Folder"), [WeakToolbarSelf] { if (auto* Self = WeakToolbarSelf.Get()) Self->OpenNewFolderModal(); })]
        + SHorizontalBox::Slot().AutoWidth().Padding(4,0,0,0)
            [MakeDangerButton(TEXT("Delete"), [WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { if (auto* S = WeakThis.Get()) S->RequestDeleteSelected(); })]
    ];
    Left->AddSlot().AutoHeight().Padding(0,0,0,10)[SNew(SEditableTextBox).Style(&EditorInputStyle).HintText(Text(TEXT("Filter files...")))
        .OnTextChanged_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](const FText& T) { if (auto* Self = WeakThis.Get()) { Self->Filter = T.ToString(); Self->RefreshFiles(); } })];
    Left->AddSlot().FillHeight(1)[SAssignNew(List, SListView<TSharedPtr<FV3DExplorerRow>>)
        .ListViewStyle(&EditorListStyle).ListItemsSource(&VisibleExplorerRows).SelectionMode(ESelectionMode::Single)
        .OnGenerateRow_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](TSharedPtr<FV3DExplorerRow> Row, const TSharedRef<STableViewBase>& Owner)
        {
            const auto* Self = WeakThis.Get();
            if (!Self || !Row.IsValid()) return SNew(STableRow<TSharedPtr<FV3DExplorerRow>>, Owner);
            return SNew(STableRow<TSharedPtr<FV3DExplorerRow>>, Owner).Style(&Self->EditorRowStyle)
                [SNew(SBox)
                    .Clipping(EWidgetClipping::ClipToBounds)
                    .HeightOverride_Lambda([WeakThis, Row]() -> FOptionalSize
                    {
                        const auto* S = WeakThis.Get();
                        if (!S || !Row.IsValid() || Row->Depth == 0) return FOptionalSize(32.0f);
                        const float Alpha = S->GetExplorerRowAnimAlpha(Row);
                        return FOptionalSize(FMath::Max(1.0f, 32.0f * Alpha));
                    })
                    .VAlign(VAlign_Center)
                    [SNew(SHorizontalBox)
                        + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
                        [SNew(STextBlock).TextStyle(&Self->EditorTextStyle)
                            .ColorAndOpacity_Lambda([WeakThis, Row]() -> FSlateColor
                            {
                                const auto* S = WeakThis.Get();
                                if (!S) return FSlateColor::UseForeground();
                                FLinearColor Col = S->GetThemePalette().Text;
                                if (Row.IsValid() && Row->Depth > 0)
                                {
                                    Col.A *= S->GetExplorerRowAnimAlpha(Row);
                                }
                                return FSlateColor(Col);
                            })
                            .RenderTransform_Lambda([WeakThis, Row]() -> TOptional<FSlateRenderTransform>
                            {
                                const auto* S = WeakThis.Get();
                                if (!S || !Row.IsValid() || Row->Depth == 0) return TOptional<FSlateRenderTransform>();
                                const float Alpha = S->GetExplorerRowAnimAlpha(Row);
                                return FSlateRenderTransform(FVector2f(-8.0f * (1.0f - Alpha), 0.0f));
                            })
                            .Text_Lambda([WeakThis, Row]()
                            {
                                if (!Row.IsValid()) return FText::GetEmpty();
                                const auto* S = WeakThis.Get();
                                if (Row->bIsFolder)
                                {
                                    const bool bOpen = S && S->ExpandedFolders.Contains(Row->FolderKey);
                                    return Text(FString::Printf(TEXT("%s %s/ (%d)"), bOpen ? TEXT("v") : TEXT(">"), *Row->DisplayName, Row->FileCount));
                                }
                                if (!Row->Document.IsValid()) return FText::GetEmpty();
                                return Text((Row->Document->bDirty ? TEXT("* ") : TEXT("")) + Row->DisplayName);
                            })
                            .Margin_Lambda([Row]()
                            {
                                const float Indent = Row.IsValid() ? (6.0f + static_cast<float>(Row->Depth) * 14.0f) : 6.0f;
                                return FMargin(Indent, 4.0f, 4.0f, 4.0f);
                            })]
                        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.0f, 0.0f, 2.0f, 0.0f)
                        [SNew(SButton)
                            .ButtonStyle(&Self->EditorButtonStyle)
                            .ContentPadding(FMargin(5.0f, 4.0f))
                            .Visibility_Lambda([WeakThis, Row]() -> EVisibility
                            {
                                const auto* S = WeakThis.Get();
                                if (!S || !Row.IsValid() || Row->bIsFolder || !Row->Document.IsValid()) return EVisibility::Collapsed;
                                return Row->Document->bIsLuaScript ? EVisibility::Visible : EVisibility::Collapsed;
                            })
                            .ToolTipText(Text(TEXT("Rename Lua script")))
                            .OnClicked_Lambda([WeakThis, Row]() -> FReply
                            {
                                auto* S = WeakThis.Get();
                                if (!S || S->bBusy || !Row.IsValid() || Row->bIsFolder || !Row->Document.IsValid()) return FReply::Handled();
                                if (Row->Document->bIsLuaScript)
                                {
                                    S->OpenRenameLuaModal(Row->Document);
                                }
                                return FReply::Handled();
                            })
                            [SNew(SV3DPencilIcon)
                                .IconSize(13.0f)
                                .ColorAndOpacity_Lambda([WeakThis]() -> FSlateColor
                                {
                                    const auto* S = WeakThis.Get();
                                    return S ? FSlateColor(S->GetThemePalette().Text) : FSlateColor::UseForeground();
                                })]]
                        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.0f, 0.0f, 4.0f, 0.0f)
                        [SNew(SButton)
                            .ButtonStyle(&Self->EditorDangerButtonStyle)
                            .ContentPadding(FMargin(7.0f, 2.0f))
                            .Visibility_Lambda([WeakThis, Row]() -> EVisibility
                            {
                                const auto* S = WeakThis.Get();
                                if (!S || !Row.IsValid()) return EVisibility::Collapsed;
                                const FString Rel = Row->bIsFolder
                                    ? (Row->RelPath.IsEmpty() ? Row->FolderKey : Row->RelPath)
                                    : (Row->Document.IsValid() ? Row->Document->Label : FString());
                                if (Rel.IsEmpty() || S->IsProtectedProjectItem(Rel, Row->bIsFolder))
                                {
                                    return EVisibility::Collapsed;
                                }
                                return EVisibility::Visible;
                            })
                            .ToolTipText_Lambda([Row]()
                            {
                                if (Row.IsValid() && !Row->bIsFolder && Row->Document.IsValid()
                                    && !Row->Document->SourcePath.IsEmpty()
                                    && V3DSourceModelImport::IsModelSource(Row->Document->SourcePath))
                                {
                                    return Text(TEXT("Delete 3D model and JSON file"));
                                }
                                return Text(TEXT("Delete item"));
                            })
                            .OnClicked_Lambda([WeakThis, Row]() -> FReply
                            {
                                auto* S = WeakThis.Get();
                                if (!S || S->bBusy || !Row.IsValid()) return FReply::Handled();
                                if (Row->bIsFolder)
                                {
                                    const FString RootPath = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(S->Project));
                                    const FString Rel = Row->RelPath.IsEmpty() ? Row->FolderKey : Row->RelPath;
                                    S->RequestDeleteTarget(Rel, FSafeFileIO::NormalizeFilePath(FPaths::Combine(RootPath, Rel)), true);
                                }
                                else if (Row->Document.IsValid())
                                {
                                    S->RequestDeleteTarget(Row->Document->Label, Row->Document->Path, false);
                                }
                                return FReply::Handled();
                            })
                            [SNew(STextBlock).TextStyle(&Self->EditorDangerTextStyle).Text(Text(TEXT("X")))]]]];
        })
        .OnMouseButtonClick_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](TSharedPtr<FV3DExplorerRow> Row)
        {
            auto* Self = WeakThis.Get();
            if (!Self || Self->bBusy || !Row.IsValid()) return;
            if (Row->bIsFolder)
            {
                Self->SelectedFolderKey = Row->FolderKey;
                Self->ToggleFolderExpanded(Row->FolderKey);
            }
        })
        .OnSelectionChanged_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](TSharedPtr<FV3DExplorerRow> Row, ESelectInfo::Type Info)
        {
            auto* Self = WeakThis.Get();
            if (!Self || Self->bBusy || !Row.IsValid() || Info == ESelectInfo::Direct) return;
            if (Row->bIsFolder)
            {
                Self->SelectedFolderKey = Row->FolderKey;
                return;
            }
            Self->SelectedFolderKey = Row->ParentFolderKey;
            const TSharedPtr<FV3DEditorDocument> Doc = Row->Document;
            if (!Doc || Doc == Self->Current) return;
            if (!Self->ApplyRaw()) { Self->SelectCurrentDocumentInExplorer(); return; }
            Self->InvalidatePreview(); Self->Current = Doc; Self->bRawDirty = false; Self->RefreshForm();
        })];
    auto Right = SNew(SVerticalBox);
    TWeakObjectPtr<UProjectEditorWidget> WeakPreviewSelf(this);
    Right->AddSlot().AutoHeight().Padding(0,0,0,6)
    [
        SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1).Padding(0,0,6,0)[MakeEditorButton(TEXT("Preview model + overlays"), [WeakPreviewSelf] { if (auto* Self = WeakPreviewSelf.Get()) Self->StartPreview(); })]
        + SHorizontalBox::Slot().AutoWidth().Padding(0,0,6,0)[MakeEditorButton(TEXT("Reset View"), [WeakPreviewSelf] { if (auto* Self = WeakPreviewSelf.Get(); Self && Self->Preview) Self->Preview->ResetCamera(); })]
        + SHorizontalBox::Slot().AutoWidth()
        [SNew(SButton).ButtonStyle(&EditorDangerButtonStyle).ContentPadding(FMargin(12, 7))
            .Visibility_Lambda([WeakPreviewSelf]() -> EVisibility
            {
                const auto* Self = WeakPreviewSelf.Get();
                if (!Self || !Self->Current.IsValid() || Self->IsProtectedProjectItem(Self->Current->Label, false))
                {
                    return EVisibility::Collapsed;
                }
                return EVisibility::Visible;
            })
            .OnClicked_Lambda([WeakPreviewSelf]() -> FReply
            {
                if (auto* Self = WeakPreviewSelf.Get(); Self && Self->Current.IsValid())
                {
                    Self->RequestDeleteTarget(Self->Current->Label, Self->Current->Path, false);
                }
                return FReply::Handled();
            })
            [SNew(STextBlock).TextStyle(&EditorDangerTextStyle).Text_Lambda([WeakPreviewSelf]()
            {
                const auto* Self = WeakPreviewSelf.Get();
                if (Self && Self->Current.IsValid() && !Self->Current->SourcePath.IsEmpty())
                {
                    if (V3DSourceModelImport::IsModelSource(Self->Current->SourcePath))
                    {
                        return V3DEditorUI::Text(TEXT("Delete Model + JSON"));
                    }
                    if (V3DSimulatorAssetTypes::IsImageExtension(Self->Current->SourcePath))
                    {
                        return V3DEditorUI::Text(TEXT("Delete Image + JSON"));
                    }
                }
                return V3DEditorUI::Text(TEXT("Delete File"));
            })]]
    ];
    Right->AddSlot().AutoHeight()[SNew(SBorder).BorderImage(&EditorPanelBrush)
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Panel) : FSlateColor::UseForeground(); }).Padding(8)
        [SNew(SBox).HeightOverride(320)
        [
            SNew(SOverlay)
            + SOverlay::Slot()
            [
                SAssignNew(Preview, SV3DModelPreview)
                .Visibility_Lambda([WeakPreviewSelf]()
                {
                    const auto* Self = WeakPreviewSelf.Get();
                    return (Self && Self->bShowingImagePreview) ? EVisibility::Collapsed : EVisibility::Visible;
                })
            ]
            + SOverlay::Slot()
            .HAlign(HAlign_Center)
            .VAlign(VAlign_Center)
            [
                SNew(SVerticalBox)
                .Visibility_Lambda([WeakPreviewSelf]()
                {
                    const auto* Self = WeakPreviewSelf.Get();
                    return (Self && Self->bShowingImagePreview) ? EVisibility::Visible : EVisibility::Collapsed;
                })
                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 6)
                [
                    SNew(SImage)
                    .Image(&PreviewImageBrush)
                ]
                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
                [
                    SNew(STextBlock)
                    .TextStyle(&EditorTextStyle)
                    .ColorAndOpacity_Lambda([WeakPreviewSelf]()
                    {
                        const auto* Self = WeakPreviewSelf.Get();
                        return Self ? FSlateColor(Self->GetThemePalette().Muted) : FSlateColor::UseForeground();
                    })
                    .Text_Lambda([WeakPreviewSelf]()
                    {
                        const auto* Self = WeakPreviewSelf.Get();
                        return Self ? V3DEditorUI::Text(Self->PreviewImageInfoText) : FText::GetEmpty();
                    })
                ]
            ]
        ]]];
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
    Right->AddSlot().AutoHeight().Padding(0,8)[SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true)
        .Text_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)]
        {
            const auto* Self = WeakThis.Get();
            const bool bLua = Self && Self->Current && Self->Current->bIsLuaScript;
            return Text(bLua ? TEXT("Lua 5.5 Autocomplete · Click to insert") : TEXT("JSON / advanced edit · Apply JSON to update fields"));
        })];
    Right->AddSlot().FillHeight(1)
    [
        SNew(SWidgetSwitcher)
        .WidgetIndex_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)]
        {
            const auto* Self = WeakThis.Get();
            return (Self && Self->Current && Self->Current->bIsLuaScript) ? 1 : 0;
        })
        + SWidgetSwitcher::Slot()
        [
            SAssignNew(Raw, SMultiLineEditableTextBox).Style(&EditorInputStyle).Font(EditorTextStyle.Font).Marshaller(JsonHighlighter).AutoWrapText(false)
            .OnTextChanged_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](const FText& Value)
            { if (auto* Self = WeakThis.Get(); Self && !Self->bSettingRaw) { Self->bRawDirty = true; Self->RawDraft = Value.ToString(); } })
        ]
        + SWidgetSwitcher::Slot()
        [
            SNew(SScrollBox)
            .ScrollBarStyle(&EditorScrollBarStyle)
            .ScrollBarVisibility(EVisibility::Visible)
            .ScrollBarAlwaysVisible(true)
            .ScrollBarThickness(FVector2f(12.0f, 12.0f))
            .AllowOverscroll(EAllowOverscroll::No)
            + SScrollBox::Slot().Padding(4)
            [
                SAssignNew(LuaAutocompleteBox, SVerticalBox)
            ]
        ]
    ];
    auto Body = SNew(SSplitter)
        + SSplitter::Slot().Value(.2f)[Left]
        + SSplitter::Slot().Value(.45f)[SAssignNew(FormScrollBox, SScrollBox).ScrollBarStyle(&EditorScrollBarStyle).ScrollBarVisibility(EVisibility::Visible).ScrollBarAlwaysVisible(true).ScrollBarThickness(FVector2f(12.0f, 12.0f)).AllowOverscroll(EAllowOverscroll::No) + SScrollBox::Slot().Padding(8, 0)[SAssignNew(Form, SVerticalBox)]]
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
                                || Self->Message.Contains(TEXT("could not"), ESearchCase::IgnoreCase)
                                || Self->Message.Contains(TEXT("unavailable"), ESearchCase::IgnoreCase)
                                || Self->Message.Contains(TEXT("refused"), ESearchCase::IgnoreCase)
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
    SelectCurrentDocumentInExplorer();
    auto Choices = SNew(SHorizontalBox);
    Choices->AddSlot().AutoWidth().Padding(6)[MakeEditorButton(TEXT("Save"), [WeakToolbarSelf] { if (auto* S = WeakToolbarSelf.Get()) { S->bConfirmBack = false; S->SaveAll(false, true); } })];
    Choices->AddSlot().AutoWidth().Padding(6)[MakeDangerButton(TEXT("Discard"), [WeakToolbarSelf] { if (auto* S = WeakToolbarSelf.Get()) { S->bConfirmBack = false; S->Close(); } })];
    Choices->AddSlot().AutoWidth().Padding(6)[MakeEditorButton(TEXT("Cancel"), [WeakToolbarSelf] { if (auto* S = WeakToolbarSelf.Get()) S->bConfirmBack = false; })];
    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    auto QuickBar = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8.0, 6.0));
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
                                    .Text(Text(TEXT("Import 3D Assets (.glb, .gltf)")))]
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                                [MakeEditorButton(TEXT("Close"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->CloseFileBrowser(); })]]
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
                                [MakeEditorButton(TEXT("Go"), [WeakSelf]
                                {
                                    if (auto* S = WeakSelf.Get(); S && S->BrowserPathBox.IsValid())
                                    {
                                        S->NavigateFileBrowser(S->BrowserPathBox->GetText().ToString().TrimStartAndEnd());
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
                                                    if (Self->BrowserSelectedFiles.Remove(Entry->FullPath) == 0)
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
                                [MakeEditorButton(TEXT("Cancel"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->CloseFileBrowser(); })]
                            + SHorizontalBox::Slot().AutoWidth()
                                [MakeEditorButton(TEXT("Import Selected"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->ConfirmFileBrowserImport(); })]]]]];

    auto NewFolderModal = SNew(SBorder)
        .Visibility_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return (Self && Self->bShowNewFolderModal) ? EVisibility::Visible : EVisibility::Collapsed; })
        .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().ModalScrim) : FSlateColor::UseForeground(); })
        .HAlign(HAlign_Center).VAlign(VAlign_Center)
        [SNew(SBox).WidthOverride(460.f)
            [SNew(SBorder).Padding(24).BorderImage(&EditorPanelBrush)
                .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Background) : FSlateColor::UseForeground(); })
                [SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight().Padding(0,0,0,8)
                        [SNew(STextBlock).TextStyle(&EditorTextStyle).Text_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)]
                        {
                            const auto* Self = WeakThis.Get();
                            return Text(Self ? FString::Printf(TEXT("Create subfolder inside: %s/"), *Self->NewFolderParentRelPath) : TEXT("Create subfolder"));
                        })]
                    + SVerticalBox::Slot().AutoHeight().Padding(0,0,0,14)
                        [SAssignNew(NewFolderNameInput, SEditableTextBox).Style(&EditorInputStyle).HintText(Text(TEXT("Subfolder name (e.g. gameplay)")))
                            .OnTextCommitted_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](const FText&, ETextCommit::Type CommitType)
                            {
                                if (CommitType == ETextCommit::OnEnter)
                                {
                                    if (auto* Self = WeakThis.Get()) Self->ConfirmCreateNewFolder();
                                }
                            })]
                    + SVerticalBox::Slot().AutoHeight()
                        [SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1)[SNullWidget::NullWidget]
                            + SHorizontalBox::Slot().AutoWidth().Padding(0,0,8,0)[MakeEditorButton(TEXT("Cancel"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->bShowNewFolderModal = false; })]
                            + SHorizontalBox::Slot().AutoWidth()[MakeEditorButton(TEXT("Create"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->ConfirmCreateNewFolder(); })]]]]];

    auto RenameLuaModal = SNew(SBorder)
        .Visibility_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return (Self && Self->bShowRenameLuaModal) ? EVisibility::Visible : EVisibility::Collapsed; })
        .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().ModalScrim) : FSlateColor::UseForeground(); })
        .HAlign(HAlign_Center).VAlign(VAlign_Center)
        [SNew(SBox).WidthOverride(460.f)
            [SNew(SBorder).Padding(24).BorderImage(&EditorPanelBrush)
                .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Background) : FSlateColor::UseForeground(); })
                [SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight().Padding(0,0,0,8)
                        [SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true).Text_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)]
                        {
                            const auto* Self = WeakThis.Get();
                            if (!Self || !Self->PendingRenameLuaDoc.IsValid()) return Text(TEXT("Rename Lua script"));
                            return Text(FString::Printf(TEXT("Rename Lua script: %s"), *Self->PendingRenameLuaDoc->Label));
                        })]
                    + SVerticalBox::Slot().AutoHeight().Padding(0,0,0,14)
                        [SAssignNew(RenameLuaNameInput, SEditableTextBox).Style(&EditorInputStyle).HintText(Text(TEXT("Script filename (e.g. player_controller.lua)")))
                            .OnTextCommitted_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)](const FText&, ETextCommit::Type CommitType)
                            {
                                if (CommitType == ETextCommit::OnEnter)
                                {
                                    if (auto* Self = WeakThis.Get()) Self->ConfirmRenameLuaScript();
                                }
                            })]
                    + SVerticalBox::Slot().AutoHeight()
                        [SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1)[SNullWidget::NullWidget]
                            + SHorizontalBox::Slot().AutoWidth().Padding(0,0,8,0)[MakeEditorButton(TEXT("Cancel"), [WeakSelf] { if (auto* S = WeakSelf.Get()) { S->bShowRenameLuaModal = false; S->PendingRenameLuaDoc.Reset(); } })]
                            + SHorizontalBox::Slot().AutoWidth()[MakeEditorButton(TEXT("Rename"), [WeakSelf] { if (auto* S = WeakSelf.Get()) S->ConfirmRenameLuaScript(); })]]]]];

    auto DeleteConfirmModal = SNew(SBorder)
        .Visibility_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return (Self && Self->bConfirmDelete) ? EVisibility::Visible : EVisibility::Collapsed; })
        .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
        .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().ModalScrim) : FSlateColor::UseForeground(); })
        .HAlign(HAlign_Center).VAlign(VAlign_Center)
        [SNew(SBox).WidthOverride(480.f)
            [SNew(SBorder).Padding(24).BorderImage(&EditorPanelBrush)
                .BorderBackgroundColor_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? FSlateColor(Self->GetThemePalette().Background) : FSlateColor::UseForeground(); })
                [SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight().Padding(0,0,0,10)
                        [SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true).Text_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)]
                        {
                            const auto* Self = WeakThis.Get();
                            if (!Self) return FText::GetEmpty();
                            if (Self->bPendingDeleteIsFolder)
                            {
                                return Text(FString::Printf(TEXT("WARNING: Delete folder \"%s/\" and all files inside it? This cannot be undone."), *Self->PendingDeleteRelPath));
                            }
                            if (!Self->PendingDeletePairedModelRelPath.IsEmpty())
                            {
                                return Text(FString::Printf(TEXT("WARNING: Deleting \"%s\" will permanently delete BOTH the JSON file and its 3D model file \"%s\". This cannot be undone."), *Self->PendingDeleteRelPath, *Self->PendingDeletePairedModelRelPath));
                            }
                            return Text(FString::Printf(TEXT("WARNING: Delete file \"%s\"? This cannot be undone."), *Self->PendingDeleteRelPath));
                        })]
                    + SVerticalBox::Slot().AutoHeight().Padding(0,6,0,0)
                        [SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1)[SNullWidget::NullWidget]
                            + SHorizontalBox::Slot().AutoWidth().Padding(0,0,8,0)[MakeEditorButton(TEXT("Cancel"), [WeakSelf] { if (auto* S = WeakSelf.Get()) { S->bConfirmDelete = false; S->PendingDeletePairedModelPath.Reset(); S->PendingDeletePairedModelRelPath.Reset(); } })]
                            + SHorizontalBox::Slot().AutoWidth()[MakeDangerButton(TEXT("Delete"), [WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { if (auto* S = WeakThis.Get()) S->ConfirmDeleteTarget(); })]]]]];

    return SNew(SOverlay)
        + SOverlay::Slot()[SNew(SBox).IsEnabled_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self && !Self->bConfirmBack && !Self->bShowFileBrowser && !Self->bShowNewFolderModal && !Self->bShowRenameLuaModal && !Self->bConfirmDelete; })[Root]]
        + SOverlay::Slot()[BrowserModal]
        + SOverlay::Slot()[NewFolderModal]
        + SOverlay::Slot()[RenameLuaModal]
        + SOverlay::Slot()[DeleteConfirmModal]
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
    Current.Reset(); Documents.Reset(); VisibleExplorerRows.Reset(); ExplorerRowCache.Reset(); ExpandedFolders.Reset(); FolderExpandAlpha.Reset(); SelectedFolderKey.Reset(); ExpandedSectionStates.Reset(); ActiveFormSectionPaths.Reset(); FormSectionWidgets.Reset(); bExplorerAnimating = false; bShowNewFolderModal = false; bShowRenameLuaModal = false; PendingRenameLuaDoc.Reset(); bConfirmDelete = false; PendingDeletePairedModelPath.Reset(); PendingDeletePairedModelRelPath.Reset(); bRawDirty = false; RawDraft.Reset();
    if (Form) Form->ClearChildren();
    if (Raw) { TGuardValue<bool> Guard(bSettingRaw, true); Raw->SetText(FText::GetEmpty()); }
    RefreshFiles();
    Project = ProjectName; bBusy = true; Message = TEXT("Reading resources and preparing JSON definitions...");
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
            Self->Message = Success ? TEXT("Choose a file. Use the top Supported Fields selector to add optional fields. Changes are saved only with Save.") : Error;
            Self->RefreshFiles();
            if (!Self->Documents.IsEmpty())
            {
                Self->Current = Self->Documents[0]; Self->RefreshForm();
                Self->SelectCurrentDocumentInExplorer();
            }
        });
    });
    if (!Queued) { bBusy = false; Message = TEXT("Editor file queue is unavailable."); }
}

void UProjectEditorWidget::SelectCurrentDocumentInExplorer()
{
    if (!List.IsValid()) return;
    if (!Current.IsValid())
    {
        List->ClearSelection();
        return;
    }
    for (const TSharedPtr<FV3DExplorerRow>& Row : VisibleExplorerRows)
    {
        if (Row.IsValid() && !Row->bIsFolder && Row->Document == Current)
        {
            List->SetSelection(Row, ESelectInfo::Direct);
            return;
        }
    }
    List->ClearSelection();
}

void UProjectEditorWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
    Super::NativeTick(MyGeometry, InDeltaTime);
    if (!bExplorerAnimating) return;

    bool bStillAnimating = false;
    bool bNeedsListPrune = false;
    const float Speed = 14.0f;

    for (auto It = FolderExpandAlpha.CreateIterator(); It; ++It)
    {
        const bool bTargetOpen = ExpandedFolders.Contains(It.Key());
        const float Target = bTargetOpen ? 1.0f : 0.0f;
        const float Cur = It.Value();
        if (!FMath::IsNearlyEqual(Cur, Target, 0.005f))
        {
            const float Next = FMath::FInterpTo(Cur, Target, InDeltaTime, Speed);
            It.Value() = FMath::Clamp(Next, 0.0f, 1.0f);
            if (!FMath::IsNearlyEqual(It.Value(), Target, 0.005f))
            {
                bStillAnimating = true;
            }
            else
            {
                It.Value() = Target;
                if (!bTargetOpen) bNeedsListPrune = true;
            }
        }
        else if (!bTargetOpen && Cur > 0.0f)
        {
            It.Value() = 0.0f;
            bNeedsListPrune = true;
        }
    }

    bExplorerAnimating = bStillAnimating;
    if (bNeedsListPrune)
    {
        RefreshFiles();
    }
}

void UProjectEditorWidget::ToggleFolderExpanded(const FString& FolderKey)
{
    if (FolderKey.IsEmpty()) return;
    if (ExpandedFolders.Remove(FolderKey) > 0)
    {
        if (!FolderExpandAlpha.Contains(FolderKey))
        {
            FolderExpandAlpha.Add(FolderKey, 1.0f);
        }
        bExplorerAnimating = true;
    }
    else
    {
        ExpandedFolders.Add(FolderKey);
        if (!FolderExpandAlpha.Contains(FolderKey))
        {
            FolderExpandAlpha.Add(FolderKey, 0.0f);
        }
        bExplorerAnimating = true;
        RefreshFiles();
    }
}

float UProjectEditorWidget::GetExplorerRowAnimAlpha(const TSharedPtr<FV3DExplorerRow>& Row) const
{
    if (!Row.IsValid() || Row->Depth == 0 || !Filter.IsEmpty()) return 1.0f;
    float Alpha = 1.0f;
    FString CurParent = Row->ParentFolderKey;
    while (!CurParent.IsEmpty())
    {
        const float* Found = FolderExpandAlpha.Find(CurParent);
        const float ParentAlpha = Found ? *Found : (ExpandedFolders.Contains(CurParent) ? 1.0f : 0.0f);
        Alpha *= FMath::SmoothStep(0.0f, 1.0f, ParentAlpha);
        int32 SlashIdx = INDEX_NONE;
        if (CurParent.FindLastChar(TEXT('/'), SlashIdx))
        {
            CurParent = CurParent.Left(SlashIdx);
        }
        else
        {
            break;
        }
    }
    return FMath::Clamp(Alpha, 0.0f, 1.0f);
}

bool UProjectEditorWidget::IsProtectedProjectItem(const FString& RelPath, const bool bIsFolder) const
{
    FString Norm = RelPath;
    Norm.ReplaceInline(TEXT("\\"), TEXT("/"));
    Norm.RemoveFromStart(TEXT("/"));
    Norm.RemoveFromEnd(TEXT("/"));
    const FString Lower = Norm.ToLower();
    if (bIsFolder)
    {
        return Lower.IsEmpty()
            || Lower == TEXT("configs")
            || Lower == TEXT("resources")
            || Lower == TEXT("scripts");
    }
    return Lower == TEXT("project.json")
        || Lower == TEXT("configs/physmats.json")
        || Lower == TEXT("configs/sounds.json")
        || Lower == TEXT("configs/environments.json");
}

void UProjectEditorWidget::OpenNewFolderModal()
{
    if (bBusy || Project.IsEmpty()) return;
    FString Parent = SelectedFolderKey;
    if (Parent.IsEmpty() && Current.IsValid())
    {
        FString Rel = Current->Label;
        Rel.ReplaceInline(TEXT("\\"), TEXT("/"));
        int32 SlashIdx = INDEX_NONE;
        if (Rel.FindLastChar(TEXT('/'), SlashIdx))
        {
            Parent = Rel.Left(SlashIdx).ToLower();
        }
    }
    Parent.ReplaceInline(TEXT("\\"), TEXT("/"));
    Parent.RemoveFromStart(TEXT("/"));
    Parent.RemoveFromEnd(TEXT("/"));

    if (Parent.IsEmpty())
    {
        Message = TEXT("Select a base folder (configs/, resources/, scripts/) first. Folders cannot be created directly in the project root.");
        return;
    }

    NewFolderParentRelPath = Parent;
    bShowNewFolderModal = true;
    if (NewFolderNameInput.IsValid())
    {
        NewFolderNameInput->SetText(FText::GetEmpty());
        if (FSlateApplication::IsInitialized())
        {
            FSlateApplication::Get().SetKeyboardFocus(NewFolderNameInput);
        }
    }
}

void UProjectEditorWidget::ConfirmCreateNewFolder()
{
    if (!bShowNewFolderModal || Project.IsEmpty()) return;
    const FString RawName = NewFolderNameInput.IsValid() ? NewFolderNameInput->GetText().ToString().TrimStartAndEnd() : FString();
    if (RawName.IsEmpty() || RawName == TEXT(".") || RawName == TEXT("..")
        || RawName.Contains(TEXT("/")) || RawName.Contains(TEXT("\\"))
        || RawName.Contains(TEXT(":")) || RawName.Contains(TEXT("*"))
        || RawName.Contains(TEXT("?")) || RawName.Contains(TEXT("\""))
        || RawName.Contains(TEXT("<")) || RawName.Contains(TEXT(">")) || RawName.Contains(TEXT("|")))
    {
        Message = TEXT("Invalid folder name. Avoid slashes or special characters.");
        return;
    }
    if (NewFolderParentRelPath.IsEmpty())
    {
        Message = TEXT("Folders cannot be created directly under the project root.");
        bShowNewFolderModal = false;
        return;
    }

    const FString Root = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project));
    const FString RelNewDir = NewFolderParentRelPath + TEXT("/") + RawName;
    const FString FullNewDir = FSafeFileIO::NormalizeFilePath(FPaths::Combine(Root, RelNewDir));
    if (!FullNewDir.StartsWith(Root + TEXT("/"), ESearchCase::IgnoreCase))
    {
        Message = TEXT("Target folder must remain inside the project directory.");
        return;
    }

    if (!IFileManager::Get().MakeDirectory(*FullNewDir, true))
    {
        Message = TEXT("Could not create folder: ") + RelNewDir;
        return;
    }

    bShowNewFolderModal = false;
    const FString ParentKeyLower = NewFolderParentRelPath.ToLower();
    const FString NewKeyLower = RelNewDir.ToLower();
    ExpandedFolders.Add(ParentKeyLower);
    FolderExpandAlpha.Add(ParentKeyLower, 1.0f);
    SelectedFolderKey = NewKeyLower;
    RefreshFiles();
    Message = TEXT("Created folder: ") + RelNewDir + TEXT("/");
}

void UProjectEditorWidget::RequestDeleteSelected()
{
    if (bBusy || Project.IsEmpty()) return;
    const FString Root = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project));

    if (List.IsValid())
    {
        const TArray<TSharedPtr<FV3DExplorerRow>> Selected = List->GetSelectedItems();
        if (Selected.Num() > 0 && Selected[0].IsValid())
        {
            const TSharedPtr<FV3DExplorerRow>& Row = Selected[0];
            if (Row->bIsFolder)
            {
                const FString FullDir = FSafeFileIO::NormalizeFilePath(FPaths::Combine(Root, Row->RelPath.IsEmpty() ? Row->FolderKey : Row->RelPath));
                RequestDeleteTarget(Row->RelPath.IsEmpty() ? Row->FolderKey : Row->RelPath, FullDir, true);
                return;
            }
            if (Row->Document.IsValid())
            {
                RequestDeleteTarget(Row->Document->Label, Row->Document->Path, false);
                return;
            }
        }
    }

    if (Current.IsValid())
    {
        RequestDeleteTarget(Current->Label, Current->Path, false);
        return;
    }
    if (!SelectedFolderKey.IsEmpty())
    {
        const FString FullDir = FSafeFileIO::NormalizeFilePath(FPaths::Combine(Root, SelectedFolderKey));
        RequestDeleteTarget(SelectedFolderKey, FullDir, true);
        return;
    }
    Message = TEXT("Select a file or subfolder to delete.");
}

void UProjectEditorWidget::ResolvePairedModelForDelete(const FString& TargetFullPath, FString& OutModelFullPath, FString& OutModelRelPath) const
{
    OutModelFullPath.Reset();
    OutModelRelPath.Reset();
    const FString NormTarget = FSafeFileIO::NormalizeFilePath(TargetFullPath);
    if (NormTarget.IsEmpty() || !NormTarget.EndsWith(TEXT(".json"), ESearchCase::IgnoreCase)) return;

    FString CandidateModel;
    for (const TSharedPtr<FV3DEditorDocument>& Doc : Documents)
    {
        if (Doc.IsValid() && Doc->Path.Equals(NormTarget, ESearchCase::IgnoreCase)
            && !Doc->SourcePath.IsEmpty()
            && (V3DSourceModelImport::IsModelSource(Doc->SourcePath) || V3DSimulatorAssetTypes::IsImageExtension(Doc->SourcePath)))
        {
            CandidateModel = FSafeFileIO::NormalizeFilePath(Doc->SourcePath);
            break;
        }
    }
    if (CandidateModel.IsEmpty())
    {
        IFileManager& Files = IFileManager::Get();
        for (const TCHAR* Ext : { TEXT("glb"), TEXT("gltf"), TEXT("png"), TEXT("jpg"), TEXT("jpeg"), TEXT("bmp"), TEXT("tga"), TEXT("webp") })
        {
            const FString Sibling = FSafeFileIO::NormalizeFilePath(FPaths::ChangeExtension(NormTarget, Ext));
            if (Files.FileExists(*Sibling))
            {
                CandidateModel = Sibling;
                break;
            }
        }
    }
    if (CandidateModel.IsEmpty()) return;

    const FString Root = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project));
    if (!CandidateModel.StartsWith(Root + TEXT("/"), ESearchCase::IgnoreCase)) return;

    OutModelFullPath = CandidateModel;
    OutModelRelPath = CandidateModel;
    FPaths::MakePathRelativeTo(OutModelRelPath, *(Root / TEXT("")));
}

void UProjectEditorWidget::RequestDeleteTarget(const FString& RelPath, const FString& FullPath, const bool bIsFolder)
{
    if (bBusy || Project.IsEmpty()) return;
    if (IsProtectedProjectItem(RelPath, bIsFolder))
    {
        Message = bIsFolder
            ? TEXT("Core project base folders (configs/, resources/, scripts/) cannot be deleted.")
            : TEXT("Core project configuration files cannot be deleted.");
        return;
    }

    PendingDeleteRelPath = RelPath;
    PendingDeleteFullPath = FSafeFileIO::NormalizeFilePath(FullPath);
    bPendingDeleteIsFolder = bIsFolder;
    PendingDeletePairedModelPath.Reset();
    PendingDeletePairedModelRelPath.Reset();
    if (!bIsFolder)
    {
        ResolvePairedModelForDelete(PendingDeleteFullPath, PendingDeletePairedModelPath, PendingDeletePairedModelRelPath);
    }
    bConfirmDelete = true;
}

void UProjectEditorWidget::ConfirmDeleteTarget()
{
    if (!bConfirmDelete || Project.IsEmpty()) return;
    bConfirmDelete = false;
    const FString PairedModelPath = PendingDeletePairedModelPath;
    const FString PairedModelRelPath = PendingDeletePairedModelRelPath;
    PendingDeletePairedModelPath.Reset();
    PendingDeletePairedModelRelPath.Reset();

    const FString Root = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project));
    if (!PendingDeleteFullPath.StartsWith(Root + TEXT("/"), ESearchCase::IgnoreCase)
        || IsProtectedProjectItem(PendingDeleteRelPath, bPendingDeleteIsFolder))
    {
        Message = TEXT("Refused to delete protected or out-of-project path.");
        return;
    }

    IFileManager& Files = IFileManager::Get();
    if (bPendingDeleteIsFolder)
    {
        if (Files.DirectoryExists(*PendingDeleteFullPath) && !Files.DeleteDirectory(*PendingDeleteFullPath, false, true))
        {
            Message = TEXT("Could not delete folder: ") + PendingDeleteRelPath;
            return;
        }
        const FString FolderPrefix = PendingDeleteFullPath + TEXT("/");
        const FString KeyLower = PendingDeleteRelPath.ToLower();
        for (int32 i = Documents.Num() - 1; i >= 0; --i)
        {
            if (Documents[i].IsValid() && Documents[i]->Path.StartsWith(FolderPrefix, ESearchCase::IgnoreCase))
            {
                if (Current == Documents[i]) Current.Reset();
                Documents.RemoveAt(i);
            }
        }
        ExpandedFolders.Remove(KeyLower);
        FolderExpandAlpha.Remove(KeyLower);
        if (SelectedFolderKey.Equals(KeyLower, ESearchCase::IgnoreCase)
            || SelectedFolderKey.StartsWith(KeyLower + TEXT("/"), ESearchCase::IgnoreCase))
        {
            SelectedFolderKey.Reset();
        }
        Message = TEXT("Deleted folder: ") + PendingDeleteRelPath + TEXT("/");
    }
    else
    {
        if (Files.FileExists(*PendingDeleteFullPath) && !Files.Delete(*PendingDeleteFullPath, false, true, true))
        {
            Message = TEXT("Could not delete file: ") + PendingDeleteRelPath;
            return;
        }
        bool bDeletedPairedModel = false;
        if (!PairedModelPath.IsEmpty() && PairedModelPath.StartsWith(Root + TEXT("/"), ESearchCase::IgnoreCase))
        {
            if (Files.FileExists(*PairedModelPath))
            {
                if (!Files.Delete(*PairedModelPath, false, true, true))
                {
                    Message = TEXT("Deleted JSON, but could not delete 3D model file: ") + PairedModelRelPath;
                    return;
                }
                bDeletedPairedModel = true;
            }
        }
        for (int32 i = Documents.Num() - 1; i >= 0; --i)
        {
            if (Documents[i].IsValid() && Documents[i]->Path.Equals(PendingDeleteFullPath, ESearchCase::IgnoreCase))
            {
                if (Current == Documents[i]) Current.Reset();
                Documents.RemoveAt(i);
            }
        }
        Message = bDeletedPairedModel
            ? FString::Printf(TEXT("Deleted JSON and 3D model: %s, %s"), *PendingDeleteRelPath, *PairedModelRelPath)
            : (TEXT("Deleted file: ") + PendingDeleteRelPath);
    }

    ResetDiscoveryCaches();
    InvalidatePreview();
    bRawDirty = false;
    LuaCompileSummary.Reset();
    if (!Current.IsValid() && Documents.Num() > 0)
    {
        Current = Documents[0];
    }
    RefreshLuaProjectGlbIndex();
    RefreshFiles();
    RefreshForm();
    SelectCurrentDocumentInExplorer();
}

void UProjectEditorWidget::RefreshFiles()
{
    VisibleExplorerRows.Reset();

    auto GetOrCreateRow = [this](const FString& CacheKey) -> TSharedPtr<FV3DExplorerRow>
    {
        if (TSharedPtr<FV3DExplorerRow>* Existing = ExplorerRowCache.Find(CacheKey); Existing && Existing->IsValid())
        {
            return *Existing;
        }
        TSharedPtr<FV3DExplorerRow> Created = MakeShared<FV3DExplorerRow>();
        ExplorerRowCache.Add(CacheKey, Created);
        return Created;
    };

    if (!Filter.IsEmpty())
    {
        for (const auto& Doc : Documents)
        {
            if (!Doc.IsValid()) continue;
            if (!Doc->Label.Contains(Filter)) continue;
            TSharedPtr<FV3DExplorerRow> Row = GetOrCreateRow(TEXT("file:") + Doc->Path.ToLower());
            Row->bIsFolder = false;
            Row->FolderKey.Reset();
            Row->RelPath = Doc->Label;
            Row->ParentFolderKey.Reset();
            Row->DisplayName = Doc->Label;
            Row->Depth = 0;
            Row->FileCount = 0;
            Row->Document = Doc;
            VisibleExplorerRows.Add(Row);
        }
        if (List) List->RequestListRefresh();
        return;
    }

    struct FFolderNode
    {
        FString Key;
        FString RelPath;
        FString Name;
        TMap<FString, TUniquePtr<FFolderNode>> SubFolders;
        TArray<TSharedPtr<FV3DEditorDocument>> Files;
        int32 TotalFileCount = 0;
    };

    FFolderNode RootNode;
    auto EnsureFolderChain = [&RootNode](const FString& FolderRelPath, const bool bIncrementCount) -> FFolderNode*
    {
        FString Clean = FolderRelPath;
        Clean.ReplaceInline(TEXT("\\"), TEXT("/"));
        Clean.RemoveFromStart(TEXT("/"));
        Clean.RemoveFromEnd(TEXT("/"));
        TArray<FString> Parts;
        Clean.ParseIntoArray(Parts, TEXT("/"), true);
        FFolderNode* Cur = &RootNode;
        FString AccumRel;
        for (const FString& Part : Parts)
        {
            if (!AccumRel.IsEmpty()) AccumRel += TEXT("/");
            AccumRel += Part;
            const FString KeyLower = AccumRel.ToLower();
            TUniquePtr<FFolderNode>& Child = Cur->SubFolders.FindOrAdd(KeyLower);
            if (!Child.IsValid())
            {
                Child = MakeUnique<FFolderNode>();
                Child->Key = KeyLower;
                Child->RelPath = AccumRel;
                Child->Name = Part;
            }
            if (bIncrementCount) Child->TotalFileCount++;
            Cur = Child.Get();
        }
        return Cur;
    };

    for (const TCHAR* CoreDir : { TEXT("configs"), TEXT("resources"), TEXT("scripts") })
    {
        EnsureFolderChain(CoreDir, false);
    }

    if (!Project.IsEmpty())
    {
        const FString ProjectRootPath = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project));
        const FString RootPrefix = ProjectRootPath + TEXT("/");
        for (const TCHAR* CoreDir : { TEXT("configs"), TEXT("resources"), TEXT("scripts") })
        {
            const FString BaseFull = FSafeFileIO::NormalizeFilePath(FPaths::Combine(ProjectRootPath, CoreDir));
            if (!IFileManager::Get().DirectoryExists(*BaseFull)) continue;
            IFileManager::Get().IterateDirectoryRecursively(*BaseFull, [&](const TCHAR* FilenameOrDir, bool bIsDirectory) -> bool
            {
                if (bIsDirectory)
                {
                    const FString NormDir = FSafeFileIO::NormalizeFilePath(FilenameOrDir);
                    if (NormDir.StartsWith(RootPrefix, ESearchCase::IgnoreCase))
                    {
                        EnsureFolderChain(NormDir.Mid(RootPrefix.Len()), false);
                    }
                }
                return true;
            });
        }
    }

    for (const auto& Doc : Documents)
    {
        if (!Doc.IsValid()) continue;
        FString Rel = Doc->Label;
        Rel.ReplaceInline(TEXT("\\"), TEXT("/"));
        int32 LastSlash = INDEX_NONE;
        if (Rel.FindLastChar(TEXT('/'), LastSlash))
        {
            FFolderNode* ParentNode = EnsureFolderChain(Rel.Left(LastSlash), true);
            ParentNode->Files.Add(Doc);
        }
        else
        {
            RootNode.Files.Add(Doc);
        }
    }

    TFunction<void(const FFolderNode&, int32)> EmitNode = [&](const FFolderNode& Node, int32 Depth)
    {
        TArray<TSharedPtr<FV3DEditorDocument>> SortedFiles = Node.Files;
        SortedFiles.Sort([](const TSharedPtr<FV3DEditorDocument>& A, const TSharedPtr<FV3DEditorDocument>& B)
        {
            return A->Label < B->Label;
        });
        for (const auto& Doc : SortedFiles)
        {
            TSharedPtr<FV3DExplorerRow> Row = GetOrCreateRow(TEXT("file:") + Doc->Path.ToLower());
            Row->bIsFolder = false;
            Row->FolderKey.Reset();
            Row->RelPath = Doc->Label;
            Row->ParentFolderKey = Node.Key;
            Row->DisplayName = FPaths::GetCleanFilename(Doc->Label);
            Row->Depth = Depth;
            Row->FileCount = 0;
            Row->Document = Doc;
            VisibleExplorerRows.Add(Row);
        }

        TArray<FString> FolderKeys;
        Node.SubFolders.GetKeys(FolderKeys);
        FolderKeys.Sort();
        for (const FString& Key : FolderKeys)
        {
            const TUniquePtr<FFolderNode>& Child = Node.SubFolders[Key];
            if (!Child.IsValid()) continue;
            TSharedPtr<FV3DExplorerRow> FolderRow = GetOrCreateRow(TEXT("dir:") + Child->Key);
            FolderRow->bIsFolder = true;
            FolderRow->FolderKey = Child->Key;
            FolderRow->RelPath = Child->RelPath;
            FolderRow->ParentFolderKey = Node.Key;
            FolderRow->DisplayName = Child->Name;
            FolderRow->Depth = Depth;
            FolderRow->FileCount = Child->TotalFileCount;
            FolderRow->Document.Reset();
            VisibleExplorerRows.Add(FolderRow);

            const float* AnimAlpha = FolderExpandAlpha.Find(Child->Key);
            const bool bShowChildren = ExpandedFolders.Contains(Child->Key) || (AnimAlpha && *AnimAlpha > 0.005f);
            if (bShowChildren)
            {
                EmitNode(*Child, Depth + 1);
            }
        }
    };

    EmitNode(RootNode, 0);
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
                Self->SelectCurrentDocumentInExplorer();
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
            const bool bSupportedImport = V3DSourceModelImport::IsModelSource(SourceFile)
                || V3DSimulatorAssetTypes::IsImageExtension(SourceFile)
                || FPaths::GetExtension(SourceFile).Equals(TEXT("wav"), ESearchCase::IgnoreCase);
            if (!Files.FileExists(*SourceFile) || !bSupportedImport)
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
                Self->Message = TEXT("No supported 3D assets were imported (.glb, .gltf).");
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
    if (!Current || (!Current->bIsLuaScript && !Current->Json)) return;
    FString Snapshot = Current->bIsLuaScript ? Current->TextContent : V3DProjectEditor::Serialize(Current->Json);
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
    if (Preview && Current && !Current->bIsLuaScript)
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

void UProjectEditorWidget::ClearImagePreview()
{
    bShowingImagePreview = false;
    PreviewImageSourcePath.Reset();
    PreviewImageInfoText.Reset();
    PreviewImageBrush.SetResourceObject(nullptr);
    PreviewImageBrush.ImageSize = FVector2D::ZeroVector;
    PreviewImageTexture = nullptr;
}

void UProjectEditorWidget::InvalidatePreview()
{
    ++NodePreviewGeneration;
    bPreviewAfterNodeScan = false;
    bNodePreviewLoading = false;
    FocusedPreviewNode.Reset();
    FocusedPreviewMaterial.Reset();
    PreviewDocument.Reset();
    ClearImagePreview();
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
    if (Current->bIsLuaScript)
    {
        bRawDirty = false;
        return true;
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
            ;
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

    static void ExtractFromGltfJsonText(
        const FString& JsonText,
        TSet<FString>& OutNames,
        const FString& FallbackBaseName = FString())
    {
        TSharedPtr<FJsonObject> Root;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
        if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
        {
            return;
        }

        VisitMeshNames(Root, FallbackBaseName, [&OutNames](int32 /*MeshIdx*/, const FString& Name)
        {
            TryCollectMeshName(Name.TrimStartAndEnd(), OutNames);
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
    }

    static void ExtractModelNodeNames(
        const FString& SourcePath,
        TArray<FString>& OutSortedNames)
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
        // Single-mesh / unnamed-node fallback:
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

        OutError = FString::Printf(TEXT("Per-node streaming preview supports .glb and .gltf (got .%s)."), *Ext);
        return false;
    }

}

namespace V3DMaterialPreview
{
    struct FEditorOverrides
    {
        FString MaterialMode = TEXT("Auto");
        FString TwoSided = TEXT("Auto");
        FString PhysicalMaterial;
    };

    struct FDecodedImage
    {
        int32 Width = 0;
        int32 Height = 0;
        TArray<uint8> BGRA;
        bool IsValid() const { return Width > 0 && Height > 0 && BGRA.Num() == Width * Height * 4; }
    };

    static bool DecodeImageBytesToBGRA(const TArray<uint8>& Compressed, FDecodedImage& OutImg)
    {
        OutImg = FDecodedImage();
        if (Compressed.IsEmpty() || Compressed.Num() > 32 * 1024 * 1024) return false;
        IImageWrapperModule* ImgMod = FModuleManager::GetModulePtr<IImageWrapperModule>(TEXT("ImageWrapper"));
        if (!ImgMod) return false;
        const EImageFormat Fmt = ImgMod->DetectImageFormat(Compressed.GetData(), Compressed.Num());
        if (Fmt == EImageFormat::Invalid) return false;
        const TSharedPtr<IImageWrapper> Wrapper = ImgMod->CreateImageWrapper(Fmt);
        if (!Wrapper.IsValid() || !Wrapper->SetCompressed(Compressed.GetData(), Compressed.Num())) return false;
        const int32 W = Wrapper->GetWidth();
        const int32 H = Wrapper->GetHeight();
        if (W <= 0 || H <= 0 || W > 8192 || H > 8192) return false;
        TArray<uint8> Raw;
        if (!Wrapper->GetRaw(ERGBFormat::BGRA, 8, Raw) || Raw.Num() != W * H * 4) return false;
        OutImg.Width = W;
        OutImg.Height = H;
        OutImg.BGRA = MoveTemp(Raw);
        return true;
    }

    static bool ReadImageFromGltf(
        const TSharedPtr<FJsonObject>& Root,
        const int32 TextureIndex,
        const FString& BaseDir,
        FArchive* GlbReader,
        const int64 GlbBinOffset,
        const int64 GlbBinLength,
        FDecodedImage& OutImg)
    {
        const TArray<TSharedPtr<FJsonValue>>* TexturesArr = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* ImagesArr = nullptr;
        if (!Root->TryGetArrayField(TEXT("textures"), TexturesArr) || !TexturesArr || !TexturesArr->IsValidIndex(TextureIndex))
            return false;
        if (!Root->TryGetArrayField(TEXT("images"), ImagesArr) || !ImagesArr) return false;

        const TSharedPtr<FJsonValue>& TexVal = (*TexturesArr)[TextureIndex];
        if (!TexVal.IsValid() || TexVal->Type != EJson::Object) return false;
        int32 SourceIdx = INDEX_NONE;
        if (!TexVal->AsObject()->TryGetNumberField(TEXT("source"), SourceIdx) || !ImagesArr->IsValidIndex(SourceIdx))
            return false;

        const TSharedPtr<FJsonValue>& ImgVal = (*ImagesArr)[SourceIdx];
        if (!ImgVal.IsValid() || ImgVal->Type != EJson::Object) return false;
        const TSharedPtr<FJsonObject> ImgObj = ImgVal->AsObject();

        TArray<uint8> Compressed;
        int32 BufferViewIdx = INDEX_NONE;
        if (ImgObj->TryGetNumberField(TEXT("bufferView"), BufferViewIdx))
        {
            const TArray<TSharedPtr<FJsonValue>>* BufferViews = nullptr;
            if (!Root->TryGetArrayField(TEXT("bufferViews"), BufferViews) || !BufferViews || !BufferViews->IsValidIndex(BufferViewIdx))
                return false;
            const TSharedPtr<FJsonValue>& BvVal = (*BufferViews)[BufferViewIdx];
            if (!BvVal.IsValid() || BvVal->Type != EJson::Object) return false;
            const TSharedPtr<FJsonObject> BvObj = BvVal->AsObject();
            int32 BufIdx = 0;
            double ByteOffsetD = 0.0, ByteLenD = 0.0;
            BvObj->TryGetNumberField(TEXT("buffer"), BufIdx);
            BvObj->TryGetNumberField(TEXT("byteOffset"), ByteOffsetD);
            if (!BvObj->TryGetNumberField(TEXT("byteLength"), ByteLenD) || ByteLenD <= 0.0 || ByteLenD > 32.0 * 1024.0 * 1024.0)
                return false;
            const int64 ByteOffset = static_cast<int64>(ByteOffsetD);
            const int64 ByteLen = static_cast<int64>(ByteLenD);
            if (ByteOffset < 0) return false;

            if (GlbReader && BufIdx == 0)
            {
                if (ByteOffset + ByteLen > GlbBinLength) return false;
                Compressed.SetNumUninitialized(static_cast<int32>(ByteLen));
                GlbReader->Seek(GlbBinOffset + ByteOffset);
                GlbReader->Serialize(Compressed.GetData(), ByteLen);
                if (GlbReader->IsError()) return false;
            }
            else
            {
                const TArray<TSharedPtr<FJsonValue>>* Buffers = nullptr;
                if (!Root->TryGetArrayField(TEXT("buffers"), Buffers) || !Buffers || !Buffers->IsValidIndex(BufIdx))
                    return false;
                const TSharedPtr<FJsonValue>& BufVal = (*Buffers)[BufIdx];
                if (!BufVal.IsValid() || BufVal->Type != EJson::Object) return false;
                FString Uri;
                if (!BufVal->AsObject()->TryGetStringField(TEXT("uri"), Uri) || Uri.IsEmpty()) return false;
                if (Uri.StartsWith(TEXT("data:"), ESearchCase::IgnoreCase))
                {
                    int32 CommaIdx = INDEX_NONE;
                    if (!Uri.FindChar(TEXT(','), CommaIdx)) return false;
                    TArray<uint8> FullBuf;
                    if (!FBase64::Decode(Uri.Mid(CommaIdx + 1), FullBuf)) return false;
                    if (ByteOffset + ByteLen > FullBuf.Num()) return false;
                    Compressed.Append(FullBuf.GetData() + ByteOffset, static_cast<int32>(ByteLen));
                }
                else
                {
                    const FString FullPath = FPaths::ConvertRelativePathToFull(BaseDir, Uri);
                    TUniquePtr<FArchive> BufReader(IFileManager::Get().CreateFileReader(*FullPath));
                    if (!BufReader || ByteOffset + ByteLen > BufReader->TotalSize()) return false;
                    Compressed.SetNumUninitialized(static_cast<int32>(ByteLen));
                    BufReader->Seek(ByteOffset);
                    BufReader->Serialize(Compressed.GetData(), ByteLen);
                    if (BufReader->IsError()) return false;
                }
            }
        }
        else
        {
            FString Uri;
            if (!ImgObj->TryGetStringField(TEXT("uri"), Uri) || Uri.IsEmpty()) return false;
            if (Uri.StartsWith(TEXT("data:"), ESearchCase::IgnoreCase))
            {
                int32 CommaIdx = INDEX_NONE;
                if (!Uri.FindChar(TEXT(','), CommaIdx)) return false;
                if (!FBase64::Decode(Uri.Mid(CommaIdx + 1), Compressed)) return false;
            }
            else
            {
                const FString FullPath = FPaths::ConvertRelativePathToFull(BaseDir, Uri);
                const int64 FileSize = IFileManager::Get().FileSize(*FullPath);
                if (FileSize <= 0 || FileSize > 32ll * 1024 * 1024) return false;
                if (!FFileHelper::LoadFileToArray(Compressed, *FullPath)) return false;
            }
        }

        return DecodeImageBytesToBGRA(Compressed, OutImg);
    }

    FORCEINLINE FLinearColor SampleBilinearBGRA(const FDecodedImage& Img, float U, float V, const bool bSRGB)
    {
        U = U - FMath::FloorToFloat(U);
        V = V - FMath::FloorToFloat(V);
        const float Fx = U * static_cast<float>(Img.Width - 1);
        const float Fy = V * static_cast<float>(Img.Height - 1);
        const int32 X0 = FMath::Clamp(static_cast<int32>(Fx), 0, Img.Width - 1);
        const int32 Y0 = FMath::Clamp(static_cast<int32>(Fy), 0, Img.Height - 1);
        const int32 X1 = FMath::Min(X0 + 1, Img.Width - 1);
        const int32 Y1 = FMath::Min(Y0 + 1, Img.Height - 1);
        const float Tx = Fx - static_cast<float>(X0);
        const float Ty = Fy - static_cast<float>(Y0);

        auto Fetch = [&](const int32 X, const int32 Y) -> FLinearColor
        {
            const uint8* P = Img.BGRA.GetData() + (Y * Img.Width + X) * 4;
            constexpr float Inv = 1.0f / 255.0f;
            float R = P[2] * Inv, G = P[1] * Inv, B = P[0] * Inv, A = P[3] * Inv;
            if (bSRGB)
            {
                R = FMath::Pow(R, 2.2f);
                G = FMath::Pow(G, 2.2f);
                B = FMath::Pow(B, 2.2f);
            }
            return FLinearColor(R, G, B, A);
        };

        const FLinearColor C00 = Fetch(X0, Y0);
        const FLinearColor C10 = Fetch(X1, Y0);
        const FLinearColor C01 = Fetch(X0, Y1);
        const FLinearColor C11 = Fetch(X1, Y1);
        const FLinearColor C0 = FLinearColor(
            FMath::Lerp(C00.R, C10.R, Tx), FMath::Lerp(C00.G, C10.G, Tx),
            FMath::Lerp(C00.B, C10.B, Tx), FMath::Lerp(C00.A, C10.A, Tx));
        const FLinearColor C1 = FLinearColor(
            FMath::Lerp(C01.R, C11.R, Tx), FMath::Lerp(C01.G, C11.G, Tx),
            FMath::Lerp(C01.B, C11.B, Tx), FMath::Lerp(C01.A, C11.A, Tx));
        return FLinearColor(
            FMath::Lerp(C0.R, C1.R, Ty), FMath::Lerp(C0.G, C1.G, Ty),
            FMath::Lerp(C0.B, C1.B, Ty), FMath::Lerp(C0.A, C1.A, Ty));
    }

    static void DownscaleToSwatch(const FDecodedImage& Src, const int32 MaxDim, int32& OutW, int32& OutH, TArray<uint8>& OutBGRA)
    {
        if (!Src.IsValid()) return;
        const float Scale = FMath::Min(1.0f, static_cast<float>(MaxDim) / static_cast<float>(FMath::Max(Src.Width, Src.Height)));
        OutW = FMath::Max(1, FMath::RoundToInt(Src.Width * Scale));
        OutH = FMath::Max(1, FMath::RoundToInt(Src.Height * Scale));
        OutBGRA.SetNumUninitialized(OutW * OutH * 4);
        for (int32 Y = 0; Y < OutH; ++Y)
        {
            const float V = (static_cast<float>(Y) + 0.5f) / static_cast<float>(OutH);
            for (int32 X = 0; X < OutW; ++X)
            {
                const float U = (static_cast<float>(X) + 0.5f) / static_cast<float>(OutW);
                const FLinearColor C = SampleBilinearBGRA(Src, U, V, false);
                uint8* Dst = OutBGRA.GetData() + (Y * OutW + X) * 4;
                Dst[0] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(C.B * 255.0f), 0, 255));
                Dst[1] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(C.G * 255.0f), 0, 255));
                Dst[2] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(C.R * 255.0f), 0, 255));
                Dst[3] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(C.A * 255.0f), 0, 255));
            }
        }
    }

    static void RenderPbrSphere(
        SV3DModelPreview::FMaterialPreviewData& OutData,
        const FDecodedImage& BaseColorImg,
        const FDecodedImage& OrmImg)
    {
        constexpr int32 Size = 256;
        OutData.SphereWidth = Size;
        OutData.SphereHeight = Size;
        OutData.SphereBGRA.SetNumUninitialized(Size * Size * 4);

        const FVector3f LightDir1 = FVector3f(0.55f, -0.58f, 0.60f).GetSafeNormal();
        const FVector3f LightCol1(2.6f, 2.5f, 2.35f);
        const FVector3f LightDir2 = FVector3f(-0.72f, 0.30f, 0.62f).GetSafeNormal();
        const FVector3f LightCol2(0.75f, 0.90f, 1.15f);
        const FVector3f ViewDir(0.0f, 0.0f, 1.0f);

        const bool bMasked = OutData.AlphaMode.Equals(TEXT("Masked"), ESearchCase::IgnoreCase)
            || OutData.AlphaMode.Equals(TEXT("MASK"), ESearchCase::IgnoreCase);
        const bool bTranslucent = OutData.AlphaMode.Equals(TEXT("Translucent"), ESearchCase::IgnoreCase)
            || OutData.AlphaMode.Equals(TEXT("BLEND"), ESearchCase::IgnoreCase);

        auto EvalStudioEnv = [](const FVector3f& Dir, const float Rough) -> FVector3f
        {
            // Smooth studio horizon + overhead softbox blurred by roughness
            const float Up = FMath::Clamp(-Dir.Y * 0.5f + 0.5f, 0.0f, 1.0f);
            const FVector3f Ground(0.09f, 0.10f, 0.12f);
            const FVector3f Sky(0.36f, 0.44f, 0.56f);
            FVector3f Env = FMath::Lerp(Ground, Sky, Up);
            const float Softbox = FMath::Pow(FMath::Clamp(-Dir.Y * 0.85f + Dir.Z * 0.35f, 0.0f, 1.0f), FMath::Lerp(14.0f, 2.0f, Rough));
            Env += FVector3f(0.95f, 0.96f, 1.0f) * (Softbox * FMath::Lerp(1.1f, 0.25f, Rough));
            return Env;
        };

        auto ShadeLight = [](const FVector3f& N, const FVector3f& V, const FVector3f& L, const FVector3f& LCol,
            const FVector3f& Albedo, const float Metallic, const float Rough) -> FVector3f
        {
            const float NdotL = FMath::Max(0.0f, FVector3f::DotProduct(N, L));
            if (NdotL <= 0.0f) return FVector3f::ZeroVector;
            const FVector3f H = (L + V).GetSafeNormal();
            const float NdotV = FMath::Max(0.001f, FVector3f::DotProduct(N, V));
            const float NdotH = FMath::Max(0.0f, FVector3f::DotProduct(N, H));
            const float VdotH = FMath::Max(0.0f, FVector3f::DotProduct(V, H));

            const float A = FMath::Max(0.04f, Rough * Rough);
            const float A2 = A * A;
            const float Denom = (NdotH * NdotH * (A2 - 1.0f) + 1.0f);
            const float D = A2 / FMath::Max(1.0e-5f, PI * Denom * Denom);

            const float K = ((Rough + 1.0f) * (Rough + 1.0f)) * 0.125f;
            const float Gv = NdotV / (NdotV * (1.0f - K) + K);
            const float Gl = NdotL / (NdotL * (1.0f - K) + K);
            const float G = Gv * Gl;

            const FVector3f F0 = FMath::Lerp(FVector3f(0.04f, 0.04f, 0.04f), Albedo, Metallic);
            const float Pow5 = FMath::Pow(1.0f - VdotH, 5.0f);
            const FVector3f F = F0 + (FVector3f(1.0f, 1.0f, 1.0f) - F0) * Pow5;

            const FVector3f Spec = (F * (D * G)) / FMath::Max(0.001f, 4.0f * NdotV * NdotL);
            const FVector3f Kd = (FVector3f(1.0f, 1.0f, 1.0f) - F) * (1.0f - Metallic);
            const FVector3f Diff = Kd * (Albedo * (1.0f / PI));
            return (Diff + Spec) * LCol * NdotL;
        };

        constexpr float SphereR = 0.84f;
        const float PixelWidth = 2.0f / static_cast<float>(Size);

        for (int32 Py = 0; Py < Size; ++Py)
        {
            const float Ny = ((static_cast<float>(Py) + 0.5f) / static_cast<float>(Size)) * 2.0f - 1.0f;
            for (int32 Px = 0; Px < Size; ++Px)
            {
                const float Nx = ((static_cast<float>(Px) + 0.5f) / static_cast<float>(Size)) * 2.0f - 1.0f;
                const bool bChecker = (((Px >> 4) + (Py >> 4)) & 1) == 0;
                const float BgL = bChecker ? 0.13f : 0.17f;
                const FVector3f BgColor(BgL, BgL * 1.03f, BgL * 1.08f);

                const float DistSq = Nx * Nx + Ny * Ny;
                const float Dist = FMath::Sqrt(DistSq);
                const float EdgeCov = FMath::Clamp((SphereR - Dist) / PixelWidth + 0.5f, 0.0f, 1.0f);

                FVector3f FinalLin = BgColor;
                if (EdgeCov > 0.0f)
                {
                    const float Sx = FMath::Clamp(Nx / SphereR, -1.0f, 1.0f);
                    const float Sy = FMath::Clamp(Ny / SphereR, -1.0f, 1.0f);
                    const float Sz = FMath::Sqrt(FMath::Max(0.0f, 1.0f - Sx * Sx - Sy * Sy));
                    const FVector3f N = FVector3f(Sx, Sy, Sz).GetSafeNormal();

                    // Spherical UV mapping
                    const float U = 0.5f + FMath::Atan2(N.X, N.Z) / (2.0f * PI);
                    const float V = 0.5f + FMath::Asin(FMath::Clamp(N.Y, -1.0f, 1.0f)) / PI;

                    FLinearColor BaseSample = OutData.BaseColorFactor;
                    if (BaseColorImg.IsValid())
                    {
                        const FLinearColor TexC = SampleBilinearBGRA(BaseColorImg, U, V, true);
                        BaseSample.R *= TexC.R;
                        BaseSample.G *= TexC.G;
                        BaseSample.B *= TexC.B;
                        BaseSample.A *= TexC.A;
                    }

                    float Metallic = FMath::Clamp(OutData.MetallicFactor, 0.0f, 1.0f);
                    float Roughness = FMath::Clamp(OutData.RoughnessFactor, 0.04f, 1.0f);
                    if (OrmImg.IsValid())
                    {
                        const FLinearColor OrmC = SampleBilinearBGRA(OrmImg, U, V, false);
                        Roughness = FMath::Clamp(Roughness * OrmC.G, 0.04f, 1.0f);
                        Metallic = FMath::Clamp(Metallic * OrmC.B, 0.0f, 1.0f);
                    }

                    float Alpha = FMath::Clamp(BaseSample.A, 0.0f, 1.0f);
                    if (bMasked)
                    {
                        Alpha = (Alpha >= OutData.AlphaCutoff) ? 1.0f : 0.0f;
                    }
                    else if (!bTranslucent)
                    {
                        Alpha = 1.0f;
                    }

                    const float Coverage = EdgeCov * Alpha;
                    if (Coverage > 0.0f)
                    {
                        const FVector3f Albedo(BaseSample.R, BaseSample.G, BaseSample.B);
                        const FVector3f R = (-ViewDir) - 2.0f * FVector3f::DotProduct(-ViewDir, N) * N;
                        const float NdotV = FMath::Max(0.001f, FVector3f::DotProduct(N, ViewDir));
                        const FVector3f F0 = FMath::Lerp(FVector3f(0.04f, 0.04f, 0.04f), Albedo, Metallic);
                        const FVector3f FEnv = F0 + (FVector3f(FMath::Max(1.0f - Roughness, F0.X), FMath::Max(1.0f - Roughness, F0.Y), FMath::Max(1.0f - Roughness, F0.Z)) - F0)
                            * FMath::Pow(1.0f - NdotV, 5.0f);

                        const FVector3f EnvDiff = EvalStudioEnv(N, 1.0f) * Albedo * (1.0f - Metallic) * 0.48f;
                        const FVector3f EnvSpec = EvalStudioEnv(R, Roughness) * FEnv * 0.85f;
                        const FVector3f Direct = ShadeLight(N, ViewDir, LightDir1, LightCol1, Albedo, Metallic, Roughness)
                            + ShadeLight(N, ViewDir, LightDir2, LightCol2, Albedo, Metallic, Roughness);
                        const FVector3f Emissive(OutData.EmissiveFactor.R, OutData.EmissiveFactor.G, OutData.EmissiveFactor.B);

                        FVector3f Shaded = Direct + EnvDiff + EnvSpec + Emissive;
                        // Simple Reinhard tone mapping
                        Shaded.X = Shaded.X / (1.0f + Shaded.X);
                        Shaded.Y = Shaded.Y / (1.0f + Shaded.Y);
                        Shaded.Z = Shaded.Z / (1.0f + Shaded.Z);
                        FinalLin = FMath::Lerp(BgColor, Shaded, Coverage);
                    }
                }

                // Linear -> sRGB encode
                const auto ToByte = [](const float C) -> uint8
                {
                    const float Clamped = FMath::Clamp(C, 0.0f, 1.0f);
                    const float Srgb = FMath::Pow(Clamped, 1.0f / 2.2f);
                    return static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Srgb * 255.0f), 0, 255));
                };
                uint8* Dst = OutData.SphereBGRA.GetData() + (Py * Size + Px) * 4;
                Dst[0] = ToByte(FinalLin.Z);
                Dst[1] = ToByte(FinalLin.Y);
                Dst[2] = ToByte(FinalLin.X);
                Dst[3] = 255;
            }
        }
    }

    static bool ExtractMaterialPreview(
        const FString& SourcePath,
        const FString& TargetMaterialName,
        const FEditorOverrides& Overrides,
        SV3DModelPreview::FMaterialPreviewData& OutData,
        FString& OutError)
    {
        OutData = SV3DModelPreview::FMaterialPreviewData();
        if (SourcePath.IsEmpty() || !FPaths::FileExists(SourcePath))
        {
            OutError = TEXT("Source model file does not exist.");
            return false;
        }
        if (TargetMaterialName.IsEmpty())
        {
            OutError = TEXT("Material name is empty.");
            return false;
        }

        const FString Ext = FPaths::GetExtension(SourcePath).ToLower();
        TUniquePtr<FArchive> GlbReader;
        int64 GlbBinOffset = 0;
        int64 GlbBinLength = 0;
        TSharedPtr<FJsonObject> Root;

        if (Ext == TEXT("glb"))
        {
            GlbReader.Reset(IFileManager::Get().CreateFileReader(*SourcePath));
            if (!GlbReader || GlbReader->TotalSize() < 20)
            {
                OutError = TEXT("Could not open GLB file for material preview.");
                return false;
            }
            uint32 Magic = 0, Version = 0, TotalLength = 0;
            uint32 JsonChunkLen = 0, JsonChunkType = 0;
            *GlbReader << Magic << Version << TotalLength << JsonChunkLen << JsonChunkType;
            constexpr uint32 GlbMagic = 0x46546C67u;
            constexpr uint32 JsonType = 0x4E4F534Au;
            constexpr uint32 BinType = 0x004E4942u;
            constexpr uint32 MaxJsonChunkBytes = 64u * 1024u * 1024u;
            if (GlbReader->IsError() || Version != 2 || TotalLength != GlbReader->TotalSize() || Magic != GlbMagic
                || JsonChunkType != JsonType || JsonChunkLen == 0 || JsonChunkLen > MaxJsonChunkBytes
                || static_cast<int64>(20) + static_cast<int64>(JsonChunkLen) > GlbReader->TotalSize())
            {
                OutError = TEXT("Invalid or unsupported GLB header/JSON chunk.");
                return false;
            }
            TArray<uint8> JsonBytes;
            JsonBytes.SetNumUninitialized(static_cast<int32>(JsonChunkLen));
            GlbReader->Serialize(JsonBytes.GetData(), JsonChunkLen);
            if (GlbReader->IsError())
            {
                OutError = TEXT("Failed to read GLB JSON chunk.");
                return false;
            }
            const int64 NextChunkPos = (static_cast<int64>(20) + static_cast<int64>(JsonChunkLen) + 3ll) & ~3ll;
            if (NextChunkPos + 8 <= GlbReader->TotalSize())
            {
                GlbReader->Seek(NextChunkPos);
                uint32 ChunkLen = 0, ChunkType = 0;
                *GlbReader << ChunkLen << ChunkType;
                if (ChunkType == BinType && NextChunkPos + 8 + static_cast<int64>(ChunkLen) <= GlbReader->TotalSize())
                {
                    GlbBinOffset = NextChunkPos + 8;
                    GlbBinLength = static_cast<int64>(ChunkLen);
                }
            }
            FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(JsonBytes.GetData()), JsonBytes.Num());
            const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(FString(Conv.Length(), Conv.Get()));
            if (!FJsonSerializer::Deserialize(JsonReader, Root) || !Root.IsValid())
            {
                OutError = TEXT("Failed to parse GLB JSON chunk.");
                return false;
            }
        }
        else if (Ext == TEXT("gltf"))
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
            const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(JsonText);
            if (!FJsonSerializer::Deserialize(JsonReader, Root) || !Root.IsValid())
            {
                OutError = TEXT("Failed to parse glTF JSON.");
                return false;
            }
        }
        else
        {
            OutError = FString::Printf(TEXT("Material preview supports .glb and .gltf (got .%s)."), *Ext);
            return false;
        }

        const TArray<TSharedPtr<FJsonValue>>* MaterialsArr = nullptr;
        if (!Root->TryGetArrayField(TEXT("materials"), MaterialsArr) || !MaterialsArr || MaterialsArr->IsEmpty())
        {
            OutError = TEXT("Source model contains no embedded materials.");
            return false;
        }
        const TArray<TSharedPtr<FJsonValue>>* TexturesArr = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* ImagesArr = nullptr;
        Root->TryGetArrayField(TEXT("textures"), TexturesArr);
        Root->TryGetArrayField(TEXT("images"), ImagesArr);

        const FString CleanTarget = TargetMaterialName.TrimStartAndEnd();
        const FString NormTarget = FV3DMaterialAssetReferences::NormalizeMaterialName(CleanTarget);

        auto ResolveMatBaseTexName = [&](const TSharedPtr<FJsonObject>& MatObj) -> FString
        {
            if (!MatObj.IsValid() || !TexturesArr || !ImagesArr) return FString();
            const TSharedPtr<FJsonObject>* PbrObj = nullptr;
            if (!MatObj->TryGetObjectField(TEXT("pbrMetallicRoughness"), PbrObj) || !PbrObj || !PbrObj->IsValid()) return FString();
            const TSharedPtr<FJsonObject>* BaseTexObj = nullptr;
            if (!(*PbrObj)->TryGetObjectField(TEXT("baseColorTexture"), BaseTexObj) || !BaseTexObj || !BaseTexObj->IsValid()) return FString();
            int32 TexIdx = INDEX_NONE;
            if (!(*BaseTexObj)->TryGetNumberField(TEXT("index"), TexIdx) || !TexturesArr->IsValidIndex(TexIdx)) return FString();
            const TSharedPtr<FJsonValue>& TexVal = (*TexturesArr)[TexIdx];
            if (!TexVal.IsValid() || TexVal->Type != EJson::Object) return FString();
            int32 SrcIdx = INDEX_NONE;
            if (!TexVal->AsObject()->TryGetNumberField(TEXT("source"), SrcIdx) || !ImagesArr->IsValidIndex(SrcIdx)) return FString();
            const TSharedPtr<FJsonValue>& ImgVal = (*ImagesArr)[SrcIdx];
            if (!ImgVal.IsValid() || ImgVal->Type != EJson::Object) return FString();
            FString ImgName;
            if (ImgVal->AsObject()->TryGetStringField(TEXT("name"), ImgName) && !ImgName.TrimStartAndEnd().IsEmpty())
                return ImgName.TrimStartAndEnd();
            FString ImgUri;
            if (ImgVal->AsObject()->TryGetStringField(TEXT("uri"), ImgUri) && !ImgUri.StartsWith(TEXT("data:"), ESearchCase::IgnoreCase))
                return FPaths::GetBaseFilename(ImgUri);
            return FString();
        };

        TSharedPtr<FJsonObject> MatchedMat;
        for (const TSharedPtr<FJsonValue>& MatVal : *MaterialsArr)
        {
            if (!MatVal.IsValid() || MatVal->Type != EJson::Object) continue;
            const TSharedPtr<FJsonObject> MatObj = MatVal->AsObject();
            FString MatName;
            MatObj->TryGetStringField(TEXT("name"), MatName);
            MatName.TrimStartAndEndInline();
            const FString NormMat = FV3DMaterialAssetReferences::NormalizeMaterialName(MatName);
            const FString BaseTexName = ResolveMatBaseTexName(MatObj);

            const bool bDirectMatch = MatName.Equals(CleanTarget, ESearchCase::IgnoreCase)
                || (!NormTarget.IsEmpty() && NormMat.Equals(NormTarget, ESearchCase::IgnoreCase));
            const bool bTexMatch = !BaseTexName.IsEmpty() && BaseTexName.Equals(CleanTarget, ESearchCase::IgnoreCase);
            const bool bFoliageMatch = NormTarget == TEXT("foliage")
                && (NormMat == TEXT("foliage") || NormMat.EndsWith(TEXT(".foliage")));
            if (bDirectMatch || bTexMatch || bFoliageMatch)
            {
                MatchedMat = MatObj;
                break;
            }
        }

        if (!MatchedMat.IsValid())
        {
            OutError = FString::Printf(TEXT("Material '%s' was not found in the source model."), *CleanTarget);
            return false;
        }

        OutData.MaterialName = CleanTarget;
        OutData.PhysicalMaterial = Overrides.PhysicalMaterial;

        // Parse glTF 2.0 PBR properties
        FString GltfAlphaMode = TEXT("OPAQUE");
        MatchedMat->TryGetStringField(TEXT("alphaMode"), GltfAlphaMode);
        double AlphaCutD = 0.5;
        if (MatchedMat->TryGetNumberField(TEXT("alphaCutoff"), AlphaCutD) && FMath::IsFinite(AlphaCutD))
            OutData.AlphaCutoff = FMath::Clamp(static_cast<float>(AlphaCutD), 0.0f, 1.0f);
        MatchedMat->TryGetBoolField(TEXT("doubleSided"), OutData.bDoubleSided);

        const TArray<TSharedPtr<FJsonValue>>* EmisArr = nullptr;
        if (MatchedMat->TryGetArrayField(TEXT("emissiveFactor"), EmisArr) && EmisArr && EmisArr->Num() >= 3)
        {
            OutData.EmissiveFactor = FLinearColor(
                static_cast<float>((*EmisArr)[0]->AsNumber()),
                static_cast<float>((*EmisArr)[1]->AsNumber()),
                static_cast<float>((*EmisArr)[2]->AsNumber()), 1.0f);
        }

        const TSharedPtr<FJsonObject>* NormTexObj = nullptr;
        OutData.bHasNormalTexture = MatchedMat->TryGetObjectField(TEXT("normalTexture"), NormTexObj) && NormTexObj && NormTexObj->IsValid();
        const TSharedPtr<FJsonObject>* EmisTexObj = nullptr;
        OutData.bHasEmissiveTexture = MatchedMat->TryGetObjectField(TEXT("emissiveTexture"), EmisTexObj) && EmisTexObj && EmisTexObj->IsValid();

        int32 BaseColorTexIdx = INDEX_NONE;
        int32 OrmTexIdx = INDEX_NONE;
        const TSharedPtr<FJsonObject>* PbrObj = nullptr;
        if (MatchedMat->TryGetObjectField(TEXT("pbrMetallicRoughness"), PbrObj) && PbrObj && PbrObj->IsValid())
        {
            OutData.MetallicFactor = 1.0f;
            OutData.RoughnessFactor = 1.0f;
            double Num = 0.0;
            if ((*PbrObj)->TryGetNumberField(TEXT("metallicFactor"), Num) && FMath::IsFinite(Num))
                OutData.MetallicFactor = FMath::Clamp(static_cast<float>(Num), 0.0f, 1.0f);
            if ((*PbrObj)->TryGetNumberField(TEXT("roughnessFactor"), Num) && FMath::IsFinite(Num))
                OutData.RoughnessFactor = FMath::Clamp(static_cast<float>(Num), 0.0f, 1.0f);
            const TArray<TSharedPtr<FJsonValue>>* BaseArr = nullptr;
            if ((*PbrObj)->TryGetArrayField(TEXT("baseColorFactor"), BaseArr) && BaseArr && BaseArr->Num() >= 4)
            {
                OutData.BaseColorFactor = FLinearColor(
                    static_cast<float>((*BaseArr)[0]->AsNumber()),
                    static_cast<float>((*BaseArr)[1]->AsNumber()),
                    static_cast<float>((*BaseArr)[2]->AsNumber()),
                    static_cast<float>((*BaseArr)[3]->AsNumber()));
            }
            const TSharedPtr<FJsonObject>* BaseTexObj = nullptr;
            if ((*PbrObj)->TryGetObjectField(TEXT("baseColorTexture"), BaseTexObj) && BaseTexObj && BaseTexObj->IsValid())
            {
                (*BaseTexObj)->TryGetNumberField(TEXT("index"), BaseColorTexIdx);
            }
            const TSharedPtr<FJsonObject>* OrmTexObj = nullptr;
            if ((*PbrObj)->TryGetObjectField(TEXT("metallicRoughnessTexture"), OrmTexObj) && OrmTexObj && OrmTexObj->IsValid())
            {
                (*OrmTexObj)->TryGetNumberField(TEXT("index"), OrmTexIdx);
            }
        }

        // Apply live editor overrides (Auto inherits glTF value)
        if (!Overrides.MaterialMode.IsEmpty() && !Overrides.MaterialMode.Equals(TEXT("Auto"), ESearchCase::IgnoreCase))
        {
            OutData.AlphaMode = Overrides.MaterialMode;
        }
        else if (GltfAlphaMode.Equals(TEXT("MASK"), ESearchCase::IgnoreCase))
        {
            OutData.AlphaMode = TEXT("Masked");
        }
        else if (GltfAlphaMode.Equals(TEXT("BLEND"), ESearchCase::IgnoreCase))
        {
            OutData.AlphaMode = TEXT("Translucent");
        }
        else
        {
            OutData.AlphaMode = TEXT("Opaque");
        }

        if (Overrides.TwoSided.Equals(TEXT("On"), ESearchCase::IgnoreCase))
            OutData.bDoubleSided = true;
        else if (Overrides.TwoSided.Equals(TEXT("Off"), ESearchCase::IgnoreCase))
            OutData.bDoubleSided = false;

        const FString BaseDir = FPaths::GetPath(SourcePath);
        FDecodedImage BaseColorImg;
        if (BaseColorTexIdx != INDEX_NONE
            && ReadImageFromGltf(Root, BaseColorTexIdx, BaseDir, GlbReader.Get(), GlbBinOffset, GlbBinLength, BaseColorImg))
        {
            OutData.bHasBaseColorTexture = true;
            DownscaleToSwatch(BaseColorImg, 160, OutData.AlbedoWidth, OutData.AlbedoHeight, OutData.AlbedoBGRA);
        }

        FDecodedImage OrmImg;
        if (OrmTexIdx != INDEX_NONE
            && ReadImageFromGltf(Root, OrmTexIdx, BaseDir, GlbReader.Get(), GlbBinOffset, GlbBinLength, OrmImg))
        {
            OutData.bHasMetallicRoughnessTexture = true;
        }

        RenderPbrSphere(OutData, BaseColorImg, OrmImg);
        return true;
    }
}

FString V3DNodeDiscovery::SyncModelNodes(const TArray<TSharedPtr<FV3DEditorDocument>>& Documents)
{
    TSharedPtr<FV3DEditorDocument> ConfigDoc;
    for (const auto& Doc : Documents)
    {
        if (Doc.IsValid() && Doc->Json.IsValid()
            && FPaths::GetCleanFilename(Doc->Path).Equals(TEXT("project.json"), ESearchCase::IgnoreCase))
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

            // 1. ;WATER nodes -> auto-populate project.json Waters region (NOT model MeshData)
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

    if (AddedWaters == 0 && AddedWheels == 0)
        return TEXT("All ;WATER and ;WHEEL nodes are already synced.");
    return FString::Printf(TEXT("Auto-synced from 3D files: %d water bound(s), %d wheel(s)."),
        AddedWaters, AddedWheels);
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
    if (BlendShapeScanCancellation) BlendShapeScanCancellation->Store(true);
    BlendShapeScanCancellation.Reset();
    CachedMaterialsScopeKey.Reset();
    CachedMaterials.Empty();
    NodeSearchResultsBox.Reset();
    if (LuaAutocompleteBox.IsValid()) LuaAutocompleteBox->ClearChildren();
    LuaProjectGlbPaths.Empty();
    LuaGlbMeshCache.Empty();
    LuaGlbMeshLoading.Empty();
    ++LuaAutocompleteGen;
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
            if (Self->ActiveFieldKey == TEXT("__Section_Tags") || Self->ActiveFieldKey == TEXT("MeshData") || Self->ActiveFieldKey == TEXT("__Section_NodeSettings"))
            {
                Self->QueueFormRefresh();
            }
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
            ? FString::Printf(TEXT("Nodes found: %d / %d (INST / WATER excluded)"), MatchCount, TotalCount)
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
            auto WheelAction = [WeakSelf, NodeName, bIsWheel, TuningKey]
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
                };
            RowHBox->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
            [
                bIsWheel
                    ? MakeDangerButton(TEXT("- Wheel"), MoveTemp(WheelAction))
                    : MakeEditorButton(TEXT("+ Wheel"), MoveTemp(WheelAction))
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
            bConfigured
                ? MakeEditorButton(TEXT("Go to Field"), [WeakSelf, NodeName]
                {
                    if (UProjectEditorWidget* Self = WeakSelf.Get())
                    {
                        Self->ScrollToFormSection(TEXT("MeshData"), TEXT("MeshData/") + NodeName);
                    }
                })
                : MakeEditorButton(TEXT("+ Add Settings"), [WeakSelf, NodeName]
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
                    MapObj->SetObjectField(NodeName, V3DProjectEditor::EntryTemplate(TEXT("MeshData")));
                    const FString SectionBase = Self->Current->Path + TEXT("/MeshData");
                    Self->ExpandedSectionStates.Add(SectionBase, true);
                    Self->ExpandedSectionStates.Add(SectionBase + TEXT("/") + NodeName, true);
                    Self->Message = TEXT("Added node settings (Collision/Lights): ") + NodeName;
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
    const bool bIsModelFile = Ext == TEXT("glb") || Ext == TEXT("gltf");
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
        .HintText(Text(TEXT("Search node name for MeshData (INST / WATER excluded)...")))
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
                        Self->Message = TEXT("Enter a non-empty mesh name (INST/WATER are managed automatically in Region settings).");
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
                .ScrollBarThickness(FVector2f(10.0f, 10.0f))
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
    }

    static void ExtractBlendShapesFromGltfJsonText(
        const FString& JsonText,
        TArray<FString>& OutSortedNames)
    {
        TSharedPtr<FJsonObject> Root;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
        if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid()) return;

        TSet<FString> UniqueNames;
        auto AddTargetNamesArray = [&UniqueNames](const TArray<TSharedPtr<FJsonValue>>* NamesArr) -> int32
        {
            if (!NamesArr) return 0;
            int32 Added = 0;
            for (const TSharedPtr<FJsonValue>& NameVal : *NamesArr)
            {
                FString Name;
                if (NameVal.IsValid() && NameVal->TryGetString(Name))
                {
                    Name.TrimStartAndEndInline();
                    if (!Name.IsEmpty())
                    {
                        UniqueNames.Add(Name);
                        ++Added;
                    }
                }
            }
            return Added;
        };

        const TArray<TSharedPtr<FJsonValue>>* MeshesArr = nullptr;
        if (Root->TryGetArrayField(TEXT("meshes"), MeshesArr) && MeshesArr)
        {
            for (const TSharedPtr<FJsonValue>& MeshVal : *MeshesArr)
            {
                if (!MeshVal.IsValid() || MeshVal->Type != EJson::Object) continue;
                const TSharedPtr<FJsonObject> MeshObj = MeshVal->AsObject();
                if (!MeshObj.IsValid()) continue;

                int32 MeshNamedCount = 0;
                const TSharedPtr<FJsonObject>* MeshExtras = nullptr;
                if (MeshObj->TryGetObjectField(TEXT("extras"), MeshExtras) && MeshExtras && MeshExtras->IsValid())
                {
                    const TArray<TSharedPtr<FJsonValue>>* TargetNames = nullptr;
                    if ((*MeshExtras)->TryGetArrayField(TEXT("targetNames"), TargetNames))
                    {
                        MeshNamedCount = AddTargetNamesArray(TargetNames);
                    }
                }

                const TArray<TSharedPtr<FJsonValue>>* PrimsArr = nullptr;
                if (MeshObj->TryGetArrayField(TEXT("primitives"), PrimsArr) && PrimsArr)
                {
                    for (const TSharedPtr<FJsonValue>& PrimVal : *PrimsArr)
                    {
                        if (!PrimVal.IsValid() || PrimVal->Type != EJson::Object) continue;
                        const TSharedPtr<FJsonObject> PrimObj = PrimVal->AsObject();
                        if (!PrimObj.IsValid()) continue;

                        int32 PrimNamedCount = 0;
                        const TSharedPtr<FJsonObject>* PrimExtras = nullptr;
                        if (PrimObj->TryGetObjectField(TEXT("extras"), PrimExtras) && PrimExtras && PrimExtras->IsValid())
                        {
                            const TArray<TSharedPtr<FJsonValue>>* PrimTargetNames = nullptr;
                            if ((*PrimExtras)->TryGetArrayField(TEXT("targetNames"), PrimTargetNames))
                            {
                                PrimNamedCount = AddTargetNamesArray(PrimTargetNames);
                            }
                        }

                        const TArray<TSharedPtr<FJsonValue>>* TargetsArr = nullptr;
                        if (PrimObj->TryGetArrayField(TEXT("targets"), TargetsArr) && TargetsArr)
                        {
                            const int32 NamedCount = FMath::Max(MeshNamedCount, PrimNamedCount);
                            for (int32 TIdx = NamedCount; TIdx < TargetsArr->Num(); ++TIdx)
                            {
                                UniqueNames.Add(FString::Printf(TEXT("MorphTarget_%d"), TIdx));
                            }
                        }
                    }
                }
            }
        }

        // Also inspect VRM 0.x / 1.0 expression metadata if present in glTF extensions
        const TSharedPtr<FJsonObject>* ExtObj = nullptr;
        if (Root->TryGetObjectField(TEXT("extensions"), ExtObj) && ExtObj && ExtObj->IsValid())
        {
            const TSharedPtr<FJsonObject>* Vrm0Obj = nullptr;
            if ((*ExtObj)->TryGetObjectField(TEXT("VRM"), Vrm0Obj) && Vrm0Obj && Vrm0Obj->IsValid())
            {
                const TSharedPtr<FJsonObject>* BsmObj = nullptr;
                if ((*Vrm0Obj)->TryGetObjectField(TEXT("blendShapeMaster"), BsmObj) && BsmObj && BsmObj->IsValid())
                {
                    const TArray<TSharedPtr<FJsonValue>>* GroupsArr = nullptr;
                    if ((*BsmObj)->TryGetArrayField(TEXT("blendShapeGroups"), GroupsArr) && GroupsArr)
                    {
                        for (const TSharedPtr<FJsonValue>& GVal : *GroupsArr)
                        {
                            if (!GVal.IsValid() || GVal->Type != EJson::Object) continue;
                            FString GName;
                            if (GVal->AsObject()->TryGetStringField(TEXT("name"), GName))
                            {
                                GName.TrimStartAndEndInline();
                                if (!GName.IsEmpty()) UniqueNames.Add(GName);
                            }
                        }
                    }
                }
            }
        }

        OutSortedNames = UniqueNames.Array();
        OutSortedNames.Sort();
    }

    static void CollectBlendShapesFromSourceFile(
        const FString& SourcePath,
        TArray<FString>& OutSortedNames)
    {
        OutSortedNames.Reset();
        if (SourcePath.IsEmpty() || !FPaths::FileExists(SourcePath)) return;
        const FString Ext = FPaths::GetExtension(SourcePath).ToLower();
        if (Ext == TEXT("glb") || Ext == TEXT("gltf"))
        {
            FString Json;
            if (V3DNodeDiscovery::ReadModelJson(SourcePath, Ext, 32u * 1024 * 1024, Json))
            {
                ExtractBlendShapesFromGltfJsonText(Json, OutSortedNames);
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

}

TSharedPtr<FV3DEditorDocument> UProjectEditorWidget::FindSoundsDocument() const
{
    for (const TSharedPtr<FV3DEditorDocument>& Doc : Documents)
    {
        if (Doc.IsValid() && Doc->Path.EndsWith(TEXT("configs/sounds.json"), ESearchCase::IgnoreCase))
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
        if (Doc.IsValid() && Doc->Path.EndsWith(TEXT("configs/physmats.json"), ESearchCase::IgnoreCase))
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

void UProjectEditorWidget::CollectSoundListNames(TArray<FString>& OutSortedNames) const
{
    OutSortedNames.Reset();
    TSet<FString> Unique;
    if (const TSharedPtr<FV3DEditorDocument> Doc = FindSoundsDocument(); Doc.IsValid() && Doc->Json.IsValid())
    {
        const TSharedPtr<FJsonObject>* MapPtr = nullptr;
        if (Doc->Json->TryGetObjectField(TEXT("SoundLists"), MapPtr) && MapPtr && MapPtr->IsValid())
        {
            for (const auto& Pair : (*MapPtr)->Values)
            {
                const FString Name(*Pair.Key);
                if (!Name.TrimStartAndEnd().IsEmpty()) Unique.Add(Name);
            }
        }
    }
    OutSortedNames = Unique.Array();
    OutSortedNames.Sort();
}

void UProjectEditorWidget::CollectPlayableCharacters(TArray<TPair<FString, FString>>& OutEntries) const
{
    OutEntries.Reset();
    TSet<FString> SeenSelectors;

    for (const TSharedPtr<FV3DEditorDocument>& Doc : Documents)
    {
        if (!Doc.IsValid() || !Doc->Json.IsValid() || Doc->bIsLuaScript)
        {
            continue;
        }
        FString ModelType;
        FString DynamicType;
        if (!Doc->Json->TryGetStringField(TEXT("ModelType"), ModelType)
            || !ModelType.Equals(TEXT("Dynamic"), ESearchCase::IgnoreCase)
            || !Doc->Json->TryGetStringField(TEXT("DynamicType"), DynamicType)
            || !DynamicType.Equals(TEXT("Humanoid"), ESearchCase::IgnoreCase))
        {
            continue;
        }
        bool bIsPlayer = true;
        Doc->Json->TryGetBoolField(TEXT("IsPlayer"), bIsPlayer);
        if (!bIsPlayer)
        {
            continue;
        }

        FString DisplayName;
        if (!Doc->Json->TryGetStringField(TEXT("DisplayName"), DisplayName) || DisplayName.TrimStartAndEnd().IsEmpty())
        {
            if (!Doc->Json->TryGetStringField(TEXT("Name"), DisplayName) || DisplayName.TrimStartAndEnd().IsEmpty())
            {
                DisplayName = !Doc->SourcePath.IsEmpty()
                    ? FPaths::GetBaseFilename(Doc->SourcePath)
                    : FPaths::GetBaseFilename(Doc->Path);
            }
        }
        DisplayName.TrimStartAndEndInline();

        FString Uuid;
        Doc->Json->TryGetStringField(TEXT("UUID"), Uuid);
        Uuid.TrimStartAndEndInline();
        FGuid ParsedGuid;
        if (!Uuid.IsEmpty() && FGuid::Parse(Uuid, ParsedGuid))
        {
            Uuid = ParsedGuid.ToString(EGuidFormats::DigitsWithHyphensLower);
        }

        const FString Selector = !Uuid.IsEmpty() ? Uuid : DisplayName;
        if (Selector.IsEmpty())
        {
            continue;
        }
        const FString SelectorKey = Selector.ToLower();
        if (SeenSelectors.Contains(SelectorKey))
        {
            continue;
        }
        SeenSelectors.Add(SelectorKey);

        FString Label = !DisplayName.IsEmpty() ? DisplayName : Selector;
        if (!Uuid.IsEmpty() && !Uuid.Equals(Label, ESearchCase::IgnoreCase))
        {
            const FString ShortUuid = Uuid.Len() > 8 ? Uuid.Left(8) : Uuid;
            Label = FString::Printf(TEXT("%s (%s)"), *Label, *ShortUuid);
        }
        OutEntries.Emplace(MoveTemp(Label), Selector);
    }

    OutEntries.Sort([](const TPair<FString, FString>& A, const TPair<FString, FString>& B)
    {
        return A.Key.Compare(B.Key, ESearchCase::IgnoreCase) < 0;
    });
}

void UProjectEditorWidget::UpdateImagePreviewForCurrentDocument()
{
    if (!Current.IsValid() || Current->bIsLuaScript || Current->SourcePath.IsEmpty()
        || !V3DSimulatorAssetTypes::IsImageExtension(Current->SourcePath))
    {
        if (bShowingImagePreview)
        {
            ClearImagePreview();
        }
        return;
    }

    if (bShowingImagePreview && PreviewImageSourcePath.Equals(Current->SourcePath, ESearchCase::IgnoreCase)
        && IsValid(PreviewImageTexture))
    {
        return;
    }

    TArray<uint8> FileBytes;
    if (!FFileHelper::LoadFileToArray(FileBytes, *Current->SourcePath) || FileBytes.IsEmpty())
    {
        ClearImagePreview();
        return;
    }

    V3DMaterialPreview::FDecodedImage Decoded;
    if (!V3DMaterialPreview::DecodeImageBytesToBGRA(FileBytes, Decoded) || !Decoded.IsValid())
    {
        ClearImagePreview();
        return;
    }

    UTexture2D* Tex = UTexture2D::CreateTransient(Decoded.Width, Decoded.Height, PF_B8G8R8A8);
    if (!IsValid(Tex) || !Tex->GetPlatformData() || Tex->GetPlatformData()->Mips.IsEmpty())
    {
        ClearImagePreview();
        return;
    }

    Tex->SRGB = true;
    Tex->Filter = TF_Bilinear;
    void* MipData = Tex->GetPlatformData()->Mips[0].BulkData.Lock(LOCK_READ_WRITE);
    if (MipData)
    {
        FMemory::Memcpy(MipData, Decoded.BGRA.GetData(),
            static_cast<SIZE_T>(Decoded.Width) * static_cast<SIZE_T>(Decoded.Height) * 4u);
        Tex->GetPlatformData()->Mips[0].BulkData.Unlock();
        Tex->UpdateResource();
    }
    else
    {
        ClearImagePreview();
        return;
    }

    PreviewImageTexture = Tex;
    PreviewImageSourcePath = Current->SourcePath;
    PreviewImageBrush = FSlateBrush();
    PreviewImageBrush.DrawAs = ESlateBrushDrawType::Image;
    PreviewImageBrush.SetResourceObject(PreviewImageTexture);

    constexpr double MaxW = 300.0;
    constexpr double MaxH = 268.0;
    const double Scale = FMath::Min(MaxW / FMath::Max(1, Decoded.Width), MaxH / FMath::Max(1, Decoded.Height));
    PreviewImageBrush.ImageSize = FVector2D(
        FMath::Max(16.0, Decoded.Width * Scale),
        FMath::Max(16.0, Decoded.Height * Scale));

    const FString ExtUpper = FPaths::GetExtension(Current->SourcePath).ToUpper();
    PreviewImageInfoText = FString::Printf(TEXT("%s  (%d x %d, %s)"),
        *FPaths::GetCleanFilename(Current->SourcePath),
        Decoded.Width, Decoded.Height, *ExtUpper);
    bShowingImagePreview = true;
}

void UProjectEditorWidget::CollectProjectImages(TArray<TPair<FString, FString>>& OutEntries) const
{
    OutEntries.Reset();
    TSet<FString> SeenUuids;

    for (const TSharedPtr<FV3DEditorDocument>& Doc : Documents)
    {
        if (!Doc.IsValid() || !Doc->Json.IsValid() || Doc->bIsLuaScript)
        {
            continue;
        }
        FString AssetType;
        Doc->Json->TryGetStringField(TEXT("AssetType"), AssetType);
        const bool bIsImageDoc = AssetType.Equals(TEXT("Image"), ESearchCase::IgnoreCase)
            || (!Doc->SourcePath.IsEmpty() && V3DSimulatorAssetTypes::IsImageExtension(Doc->SourcePath));
        if (!bIsImageDoc)
        {
            continue;
        }

        FString Uuid;
        Doc->Json->TryGetStringField(TEXT("UUID"), Uuid);
        Uuid.TrimStartAndEndInline();
        FGuid ParsedGuid;
        if (Uuid.IsEmpty() || !FGuid::Parse(Uuid, ParsedGuid) || !ParsedGuid.IsValid())
        {
            continue;
        }
        Uuid = ParsedGuid.ToString(EGuidFormats::DigitsWithHyphensLower);
        if (SeenUuids.Contains(Uuid))
        {
            continue;
        }
        SeenUuids.Add(Uuid);

        FString DisplayName;
        if (!Doc->Json->TryGetStringField(TEXT("DisplayName"), DisplayName) || DisplayName.TrimStartAndEnd().IsEmpty())
        {
            if (!Doc->Json->TryGetStringField(TEXT("Name"), DisplayName) || DisplayName.TrimStartAndEnd().IsEmpty())
            {
                DisplayName = !Doc->SourcePath.IsEmpty()
                    ? FPaths::GetBaseFilename(Doc->SourcePath)
                    : FPaths::GetBaseFilename(Doc->Path);
            }
        }
        DisplayName.TrimStartAndEndInline();

        const FString ShortUuid = Uuid.Len() > 8 ? Uuid.Left(8) : Uuid;
        const FString Label = FString::Printf(TEXT("%s (%s)"), *DisplayName, *ShortUuid);
        OutEntries.Emplace(Label, Uuid);
    }

    OutEntries.Sort([](const TPair<FString, FString>& A, const TPair<FString, FString>& B)
    {
        return A.Key.Compare(B.Key, ESearchCase::IgnoreCase) < 0;
    });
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
    if (!Current->Path.EndsWith(TEXT("configs/physmats.json"), ESearchCase::IgnoreCase)) return;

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
                    .Text(Text(TEXT("Physical Materials (configs/physmats.json)")))
                ]
                + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
                [
                    SNew(STextBlock)
                    .TextStyle(&EditorTextStyle)
                    .ColorAndOpacity(FSlateColor(Palette.Muted))
                    .AutoWrapText(true)
                    .Text(Text(TEXT("Define physical surface materials here. Map 3D model materials to these in each model JSON, and assign footstep sounds to them in configs/sounds.json.")))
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
                            const FString SectionBase = Self->Current->Path + TEXT("/PhysicalMaterials");
                            Self->ExpandedSectionStates.Add(SectionBase, true);
                            Self->ExpandedSectionStates.Add(SectionBase + TEXT("/") + Key, true);
                            Self->Message = FString::Printf(TEXT("Added Physical Material '%s' to configs/physmats.json"), *Key);
                            Self->Changed();
                        })
                    ]
                ]
            ]
        ]
    ];
}

void UProjectEditorWidget::EnsureMaterialsLoaded(const FString& SourcePath)
{
    const FString ScopeKey = TEXT("MODEL:") + SourcePath;
    if (CachedMaterialsScopeKey == ScopeKey)
    {
        return;
    }
    CachedMaterialsScopeKey = ScopeKey;
    CachedMaterials.Reset();

    if (MaterialScanCancellation) MaterialScanCancellation->Store(true);
    const auto Cancelled = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    MaterialScanCancellation = Cancelled;

    // Workers own only paths and native discovery results; Slate and project documents
    // remain on the game thread. The token distinguishes rescans of the same scope.
    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    if (!FSafeFileIO::RunTrackedWorker([Weak, Cancelled, SourcePath]
    {
        TMap<FString, TSharedPtr<FV3DMaterialEntry>> Collected;
        if (!Cancelled->Load())
        {
            V3DMaterialDiscovery::CollectMaterialsFromSourceFile(SourcePath, Collected);
        }
        TArray<TSharedPtr<FV3DMaterialEntry>> Materials;
        Collected.GenerateValueArray(Materials);
        Materials.Sort([](const TSharedPtr<FV3DMaterialEntry>& A, const TSharedPtr<FV3DMaterialEntry>& B)
        {
            if (A->bIsTerrainLayer != B->bIsTerrainLayer) return A->bIsTerrainLayer;
            if (A->bIsFoliageDefault != B->bIsFoliageDefault) return A->bIsFoliageDefault;
            return A->KeyName.Compare(B->KeyName, ESearchCase::IgnoreCase) < 0;
        });
        FSafeFileIO::DispatchTrackedGameThread([Weak, Cancelled, Materials = MoveTemp(Materials)]() mutable
        {
            UProjectEditorWidget* Self = Weak.Get();
            if (!Self || Cancelled->Load()) return;
            Self->MaterialScanCancellation.Reset();
            Self->CachedMaterials = MoveTemp(Materials);
            if (Self->ActiveFieldKey == TEXT("Materials"))
            {
                Self->QueueFormRefresh();
            }
        });
    }))
    {
        MaterialScanCancellation.Reset();
        CachedMaterialsScopeKey.Reset();
    }
}

void UProjectEditorWidget::EnsureBlendShapesLoaded(const FString& SourcePath)
{
    const FString ScopeKey = TEXT("MODEL_BS:") + SourcePath;
    if (CachedBlendShapesScopeKey == ScopeKey)
    {
        return;
    }
    CachedBlendShapesScopeKey = ScopeKey;
    CachedBlendShapes.Reset();

    if (BlendShapeScanCancellation) BlendShapeScanCancellation->Store(true);
    const auto Cancelled = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    BlendShapeScanCancellation = Cancelled;

    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    if (!FSafeFileIO::RunTrackedWorker([Weak, Cancelled, SourcePath]
    {
        TArray<FString> Discovered;
        if (!Cancelled->Load())
        {
            V3DMaterialDiscovery::CollectBlendShapesFromSourceFile(SourcePath, Discovered);
        }
        FSafeFileIO::DispatchTrackedGameThread([Weak, Cancelled, Discovered = MoveTemp(Discovered)]() mutable
        {
            UProjectEditorWidget* Self = Weak.Get();
            if (!Self || Cancelled->Load()) return;
            Self->BlendShapeScanCancellation.Reset();
            Self->CachedBlendShapes = MoveTemp(Discovered);
            if (Self->ActiveFieldKey == TEXT("BlendShapes") || Self->ActiveFieldKey == TEXT("BlendShapeEvents"))
            {
                Self->QueueFormRefresh();
            }
        });
    }))
    {
        BlendShapeScanCancellation.Reset();
        CachedBlendShapesScopeKey.Reset();
    }
}

void UProjectEditorWidget::AddTagsSection(const TSharedRef<SVerticalBox>& Box, int32 ScopeFilter)
{
    using namespace V3DEditorUI;
    if (!Current.IsValid() || !Current->Json.IsValid()) return;

    const bool bShowModelTags = (ScopeFilter == 0 || ScopeFilter == 1);

    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();
    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);

    auto MakeSectionCard = [&](const FString& Heading, const FString& Subtitle, const TSharedRef<SVerticalBox>& Body)
    {
        auto CardContent = SNew(SVerticalBox)
            + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
            [
                SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(Heading))
            ]
            + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
            [
                SNew(STextBlock).TextStyle(&EditorBadgeTextStyle).ColorAndOpacity(FSlateColor(Palette.Muted)).AutoWrapText(true).Text(Text(Subtitle))
            ]
            + SVerticalBox::Slot().AutoHeight()
            [
                Body
            ];

        Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 10.f)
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
                    CardContent
                ]
            ]
        ];
    };

    auto BuildTagPills = [&](const TArray<FString>& TagList, TFunction<void(const FString&)> OnRemove) -> TSharedRef<SWidget>
    {
        if (TagList.IsEmpty())
        {
            return SNew(STextBlock)
                .TextStyle(&EditorBadgeTextStyle)
                .ColorAndOpacity(FSlateColor(Palette.Muted))
                .Text(Text(TEXT("(No tags assigned)")));
        }

        auto Wrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(6.f, 6.f));
        for (const FString& Tag : TagList)
        {
            auto RemoveAction = OnRemove;
            Wrap->AddSlot()
            [
                SNew(SBorder)
                .BorderImage(&EditorCardOuterBrush)
                .BorderBackgroundColor(CardBorderColor(bDarkMode, false))
                .Padding(1.f)
                [
                    SNew(SBorder)
                    .BorderImage(&EditorCardInnerBrush)
                    .BorderBackgroundColor(CachedPalette.Panel)
                    .Padding(FMargin(8.f, 3.f, 4.f, 3.f))
                    [
                        SNew(SHorizontalBox)
                        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 6.f, 0.f)
                        [
                            SNew(STextBlock)
                            .TextStyle(&EditorBadgeTextStyle)
                            .ColorAndOpacity(FSlateColor(Palette.Text))
                            .Text(Text(Tag))
                        ]
                        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                        [
                            MakeDangerButton(TEXT("x"), [Tag, RemoveAction]()
                            {
                                if (RemoveAction) RemoveAction(Tag);
                            }, FMargin(5.f, 1.f))
                        ]
                    ]
                ]
            ];
        }
        return Wrap;
    };

    auto ReadStringArray = [](const TArray<TSharedPtr<FJsonValue>>* Arr) -> TArray<FString>
    {
        TArray<FString> Out;
        if (!Arr) return Out;
        Out.Reserve(Arr->Num());
        for (const TSharedPtr<FJsonValue>& Val : *Arr)
        {
            FString S;
            if (Val.IsValid() && Val->TryGetString(S))
            {
                S.TrimStartAndEndInline();
                if (!S.IsEmpty()) Out.AddUnique(S);
            }
        }
        return Out;
    };

    // ---- 1. Model Global Tags ("Tags") ----
    if (bShowModelTags)
    {
        const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
        Current->Json->TryGetArrayField(TEXT("Tags"), ExistingArr);
        const TArray<FString> CurrentTags = ReadStringArray(ExistingArr);

        auto AddGlobalTag = [WeakSelf](const FString& RawTag)
        {
            UProjectEditorWidget* Self = WeakSelf.Get();
            if (!Self || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
            if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
            const FString Tag = RawTag.TrimStartAndEnd();
            if (Tag.IsEmpty()) return;
            if (!UV3DTagSubsystem::IsValidTag(Tag))
            {
                Self->Message = FString::Printf(TEXT("Invalid tag '%s'. Use a valid #reserved or alphanumeric/underscore custom tag."), *Tag);
                return;
            }
            TArray<TSharedPtr<FJsonValue>> Updated;
            const TArray<TSharedPtr<FJsonValue>>* CurArr = nullptr;
            if (Self->Current->Json->TryGetArrayField(TEXT("Tags"), CurArr) && CurArr)
            {
                for (const TSharedPtr<FJsonValue>& V : *CurArr)
                {
                    FString S;
                    if (V.IsValid() && V->TryGetString(S) && S.TrimStartAndEnd().Equals(Tag, ESearchCase::IgnoreCase))
                    {
                        Self->Message = FString::Printf(TEXT("Tag '%s' is already assigned."), *Tag);
                        return;
                    }
                    Updated.Add(V);
                }
            }
            Self->Remember();
            Updated.Add(MakeShared<FJsonValueString>(Tag));
            Self->Current->Json->SetArrayField(TEXT("Tags"), MoveTemp(Updated));
            Self->Message = FString::Printf(TEXT("Added model tag: %s"), *Tag);
            Self->Changed();
        };

        auto RemoveGlobalTag = [WeakSelf](const FString& TagToRemove)
        {
            UProjectEditorWidget* Self = WeakSelf.Get();
            if (!Self || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
            if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
            const TArray<TSharedPtr<FJsonValue>>* CurArr = nullptr;
            if (!Self->Current->Json->TryGetArrayField(TEXT("Tags"), CurArr) || !CurArr) return;
            TArray<TSharedPtr<FJsonValue>> Updated;
            for (const TSharedPtr<FJsonValue>& V : *CurArr)
            {
                FString S;
                if (V.IsValid() && V->TryGetString(S) && S.TrimStartAndEnd().Equals(TagToRemove, ESearchCase::IgnoreCase)) continue;
                Updated.Add(V);
            }
            Self->Remember();
            Self->Current->Json->SetArrayField(TEXT("Tags"), MoveTemp(Updated));
            Self->Message = FString::Printf(TEXT("Removed model tag: %s"), *TagToRemove);
            Self->Changed();
        };

        TSharedPtr<SEditableTextBox> GlobalTagInput;
        SAssignNew(GlobalTagInput, SEditableTextBox)
            .Style(&EditorInputStyle)
            .HintText(Text(TEXT("Enter tag (e.g. road, custom_tag)")));
        TWeakPtr<SEditableTextBox> WeakGlobalInput(GlobalTagInput);

        auto Body = SNew(SVerticalBox)
            + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
            [
                BuildTagPills(CurrentTags, RemoveGlobalTag)
            ]
            + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.f).Padding(0.f, 0.f, 6.f, 0.f)
                [
                    GlobalTagInput.ToSharedRef()
                ]
                + SHorizontalBox::Slot().AutoWidth()
                [
                    MakeEditorButton(TEXT("+ Add Tag"), [WeakGlobalInput, AddGlobalTag]()
                    {
                        if (TSharedPtr<SEditableTextBox> BoxPtr = WeakGlobalInput.Pin())
                        {
                            AddGlobalTag(BoxPtr->GetText().ToString());
                        }
                    }, FMargin(12.f, 6.f))
                ]
            ];

        MakeSectionCard(
            TEXT("Model Global Tags (Tags)"),
            TEXT("Applies to the entire model. Define any custom tags for Lua scripts."),
            Body);
    }

}

void UProjectEditorWidget::OpenFieldEditor(const FString& FieldKey)
{
    if (FieldKey.IsEmpty()) return;
    ActiveFieldKey = FieldKey;
    ActiveSubItemKey.Reset();
    if (FormScrollBox.IsValid()) FormScrollBox->SetScrollOffset(0.0f);
    RefreshForm();
}

void UProjectEditorWidget::OpenSubItemEditor(const FString& SubItemKey)
{
    if (SubItemKey.IsEmpty()) return;
    ActiveSubItemKey = SubItemKey;
    if (FormScrollBox.IsValid()) FormScrollBox->SetScrollOffset(0.0f);
    RefreshForm();
}

void UProjectEditorWidget::NavigateBackFromFieldEditor()
{
    if (!ActiveSubItemKey.IsEmpty())
    {
        ActiveSubItemKey.Reset();
        if (FormScrollBox.IsValid()) FormScrollBox->SetScrollOffset(0.0f);
        RefreshForm();
        return;
    }
    if (ActiveFieldKey.IsEmpty()) return;
    ActiveFieldKey.Reset();
    if (FormScrollBox.IsValid()) FormScrollBox->SetScrollOffset(0.0f);
    RefreshForm();
}

void UProjectEditorWidget::AddCollectionDrillDownSection(const TSharedRef<SVerticalBox>& Box, const FString& MapKey, const bool bIsModelDoc)
{
    using namespace V3DEditorUI;
    if (!Current.IsValid() || !Current->Json.IsValid()) return;

    const bool bIsMaterials = (MapKey == TEXT("Materials"));
    const bool bIsMeshData = (MapKey == TEXT("MeshData"));
    const bool bIsPhysicalMaterials = (MapKey == TEXT("PhysicalMaterials"));
    if (bIsModelDoc && !Current->SourcePath.IsEmpty())
    {
        if (bIsMeshData) EnsureModelNodeNamesLoaded(Current->SourcePath);
        if (bIsMaterials) EnsureMaterialsLoaded(Current->SourcePath);
    }

    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    const TSharedPtr<FJsonObject>* MapPtr = nullptr;
    TSharedPtr<FJsonObject> MapObj;
    if (Current->Json->TryGetObjectField(MapKey, MapPtr) && MapPtr && MapPtr->IsValid())
    {
        MapObj = *MapPtr;
    }

    auto EnsureMapAndEntry = [&](const FString& ItemKey) -> TSharedPtr<FJsonObject>
    {
        if (!MapObj.IsValid())
        {
            MapObj = MakeShared<FJsonObject>();
            Current->Json->SetObjectField(MapKey, MapObj);
        }
        const TSharedPtr<FJsonObject>* Existing = nullptr;
        if (MapObj->TryGetObjectField(ItemKey, Existing) && Existing && Existing->IsValid())
        {
            return *Existing;
        }
        TSharedPtr<FJsonObject> NewEntry = V3DProjectEditor::EntryTemplate(MapKey);
        if (!NewEntry.IsValid()) NewEntry = MakeShared<FJsonObject>();
        MapObj->SetObjectField(ItemKey, NewEntry);
        return NewEntry;
    };

    const TCHAR* ItemKindLabel = bIsMaterials ? TEXT("Material") : (bIsPhysicalMaterials ? TEXT("Physical Material") : TEXT("Mesh"));

    // Level 2: Editing a single mesh, material, or physical material entry
    if (!ActiveSubItemKey.IsEmpty())
    {
        const FString TargetKey = ActiveSubItemKey;
        TSharedPtr<FJsonObject> EntryObj = EnsureMapAndEntry(TargetKey);
        const TSharedPtr<FJsonObject> HintTemplate = V3DProjectEditor::EntryTemplate(MapKey);

        auto ActionBar = SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
            [
                SNew(STextBlock).TextStyle(&EditorTextStyle)
                .Text(Text(FString::Printf(TEXT("%s: %s"), ItemKindLabel, *TargetKey)))
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
            [
                MakeDangerButton(bIsPhysicalMaterials ? TEXT("Delete Physical Material") : TEXT("Remove Override"), [WeakSelf, MapKey, TargetKey]()
                {
                    auto* Self = WeakSelf.Get();
                    if (!Self || Self->bRawDirty || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
                    const TSharedPtr<FJsonObject>* Ptr = nullptr;
                    if (Self->Current->Json->TryGetObjectField(MapKey, Ptr) && Ptr && Ptr->IsValid())
                    {
                        Self->Remember();
                        (*Ptr)->RemoveField(TargetKey);
                        Self->ActiveSubItemKey.Reset();
                        Self->Changed();
                    }
                }, FMargin(10.f, 5.f))
            ];
        Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[ActionBar];

        // Dedicated Tags pill editor directly inside Material, MeshData, and PhysicalMaterials settings
        if ((bIsMaterials || bIsMeshData || bIsPhysicalMaterials) && EntryObj.IsValid())
        {
            auto TagBody = SNew(SVerticalBox);
            TArray<FString> CurrentTags;
            const TArray<TSharedPtr<FJsonValue>>* TagArrPtr = nullptr;
            if (EntryObj->TryGetArrayField(TEXT("Tags"), TagArrPtr) && TagArrPtr)
            {
                for (const TSharedPtr<FJsonValue>& V : *TagArrPtr)
                {
                    FString S;
                    if (V.IsValid() && V->TryGetString(S))
                    {
                        S.TrimStartAndEndInline();
                        if (!S.IsEmpty()) CurrentTags.AddUnique(S);
                    }
                }
            }

            if (CurrentTags.Num() > 0)
            {
                auto PillRow = SNew(SWrapBox).UseAllottedSize(true);
                for (const FString& TagVal : CurrentTags)
                {
                    PillRow->AddSlot().Padding(0.f, 0.f, 6.f, 6.f)
                    [
                        MakeDangerButton(*(TagVal + TEXT("  x")), [WeakSelf, MapKey, TargetKey, TagVal]()
                        {
                            auto* Self = WeakSelf.Get();
                            if (!Self || Self->bRawDirty || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
                            const TSharedPtr<FJsonObject>* MPtr = nullptr;
                            if (!Self->Current->Json->TryGetObjectField(MapKey, MPtr) || !MPtr || !MPtr->IsValid()) return;
                            const TSharedPtr<FJsonObject>* EPtr = nullptr;
                            if (!(*MPtr)->TryGetObjectField(TargetKey, EPtr) || !EPtr || !EPtr->IsValid()) return;
                            const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
                            if (!(*EPtr)->TryGetArrayField(TEXT("Tags"), Arr) || !Arr) return;
                            Self->Remember();
                            TArray<TSharedPtr<FJsonValue>> Updated;
                            for (const TSharedPtr<FJsonValue>& V : *Arr)
                            {
                                FString S;
                                if (V.IsValid() && V->TryGetString(S) && !S.TrimStartAndEnd().Equals(TagVal, ESearchCase::IgnoreCase))
                                {
                                    Updated.Add(MakeShared<FJsonValueString>(S.TrimStartAndEnd()));
                                }
                            }
                            (*EPtr)->SetArrayField(TEXT("Tags"), Updated);
                            Self->Changed();
                        }, FMargin(8.f, 4.f))
                    ];
                }
                TagBody->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)[PillRow];
            }

            TSharedPtr<SEditableTextBox> TagInput;
            auto AddTagFn = [WeakSelf, MapKey, TargetKey](const FString& RawTag)
            {
                auto* Self = WeakSelf.Get();
                const FString Clean = RawTag.TrimStartAndEnd();
                if (!Self || Self->bRawDirty || Clean.IsEmpty() || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
                const TSharedPtr<FJsonObject>* MPtr = nullptr;
                TSharedPtr<FJsonObject> MObj;
                if (Self->Current->Json->TryGetObjectField(MapKey, MPtr) && MPtr && MPtr->IsValid()) MObj = *MPtr;
                else { MObj = MakeShared<FJsonObject>(); Self->Current->Json->SetObjectField(MapKey, MObj); }
                const TSharedPtr<FJsonObject>* EPtr = nullptr;
                TSharedPtr<FJsonObject> EObj;
                if (MObj->TryGetObjectField(TargetKey, EPtr) && EPtr && EPtr->IsValid()) EObj = *EPtr;
                else { EObj = MakeShared<FJsonObject>(); MObj->SetObjectField(TargetKey, EObj); }

                Self->Remember();
                TArray<TSharedPtr<FJsonValue>> Arr;
                const TArray<TSharedPtr<FJsonValue>>* Existing = nullptr;
                if (EObj->TryGetArrayField(TEXT("Tags"), Existing) && Existing)
                {
                    for (const TSharedPtr<FJsonValue>& V : *Existing)
                    {
                        FString S;
                        if (V.IsValid() && V->TryGetString(S) && S.TrimStartAndEnd().Equals(Clean, ESearchCase::IgnoreCase)) return;
                        Arr.Add(V);
                    }
                }
                Arr.Add(MakeShared<FJsonValueString>(Clean));
                EObj->SetArrayField(TEXT("Tags"), Arr);
                Self->Changed();
            };

            auto InputRow = SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.f).Padding(0.f, 0.f, 6.f, 0.f)
                [
                    SAssignNew(TagInput, SEditableTextBox)
                    .Style(&EditorInputStyle)
                    .HintText(Text(bIsMaterials
                        ? TEXT("Add material tag (e.g. road, metal, custom)")
                        : (bIsPhysicalMaterials
                            ? TEXT("Add physical material tag (e.g. road, metal, custom)")
                            : TEXT("Add mesh tag (e.g. road, foliage, custom)"))))
                ]
                + SHorizontalBox::Slot().AutoWidth()
                [
                    MakeEditorButton(TEXT("+ Add Tag"), [TagInput, AddTagFn]()
                    {
                        if (TagInput.IsValid()) AddTagFn(TagInput->GetText().ToString());
                    }, FMargin(10.f, 5.f))
                ];
            TagBody->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)[InputRow];



            Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 10.f)
            [
                SNew(SBorder)
                .BorderImage(&EditorCardOuterBrush)
                .BorderBackgroundColor(CardBorderColor(bDarkMode, false))
                .Padding(1.f)
                [
                    SNew(SBorder)
                    .BorderImage(&EditorCardInnerBrush)
                    .BorderBackgroundColor(GetThemePalette().Panel)
                    .Padding(FMargin(10.f, 8.f))
                    [
                        SNew(SVerticalBox)
                        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)
                        [
                            SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(bIsMaterials
                                ? TEXT("Material Tags")
                                : (bIsPhysicalMaterials ? TEXT("Physical Material Tags") : TEXT("Mesh Tags"))))
                        ]
                        + SVerticalBox::Slot().AutoHeight()[TagBody]
                    ]
                ]
            ];
        }

        AddObject(EntryObj, HintTemplate, Box, 0, MapKey, Current->Path + TEXT(".") + MapKey + TEXT(".") + TargetKey, FString(), false);
        return;
    }

    // Level 1: Searchable, clickable list of meshes, materials, or physical materials
    TArray<FString> ItemKeys;
    if (MapObj.IsValid())
    {
        for (const auto& EntryPair : MapObj->Values)
        {
            const FString KeyStr(EntryPair.Key);
            if (!KeyStr.IsEmpty()) ItemKeys.AddUnique(KeyStr);
        }
    }
    if (bIsMeshData)
    {
        for (const FString& NodeName : CachedModelNodeNames)
        {
            if (!NodeName.IsEmpty()) ItemKeys.AddUnique(NodeName);
        }
    }
    else if (bIsMaterials)
    {
        for (const TSharedPtr<FV3DMaterialEntry>& MatEntry : CachedMaterials)
        {
            if (MatEntry.IsValid() && !MatEntry->KeyName.IsEmpty()) ItemKeys.AddUnique(MatEntry->KeyName);
        }
    }
    ItemKeys.Sort();

    TSharedPtr<SEditableTextBox> NewKeyInput;
    auto AddBar = SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1.f).Padding(0.f, 0.f, 6.f, 0.f)
        [
            SAssignNew(NewKeyInput, SEditableTextBox)
            .Style(&EditorInputStyle)
            .HintText(Text(bIsMaterials ? TEXT("New material name...") : (bIsPhysicalMaterials ? TEXT("New physical material name (e.g. Grass, Metal)...") : TEXT("New mesh / node name..."))))
        ]
        + SHorizontalBox::Slot().AutoWidth()
        [
            MakeEditorButton(bIsMaterials ? TEXT("+ Add Material") : (bIsPhysicalMaterials ? TEXT("+ Add Physical Material") : TEXT("+ Add Mesh")), [WeakSelf, MapKey, NewKeyInput]()
            {
                auto* Self = WeakSelf.Get();
                if (!Self || Self->bRawDirty || !NewKeyInput.IsValid() || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
                const FString KeyName = NewKeyInput->GetText().ToString().TrimStartAndEnd();
                if (KeyName.IsEmpty()) return;
                Self->Remember();
                const TSharedPtr<FJsonObject>* MPtr = nullptr;
                TSharedPtr<FJsonObject> MObj;
                if (Self->Current->Json->TryGetObjectField(MapKey, MPtr) && MPtr && MPtr->IsValid()) MObj = *MPtr;
                else { MObj = MakeShared<FJsonObject>(); Self->Current->Json->SetObjectField(MapKey, MObj); }
                if (!MObj->HasField(KeyName))
                {
                    TSharedPtr<FJsonObject> Tpl = V3DProjectEditor::EntryTemplate(MapKey);
                    MObj->SetObjectField(KeyName, Tpl.IsValid() ? Tpl : MakeShared<FJsonObject>());
                }
                Self->ActiveSubItemKey = KeyName;
                Self->Changed();
            }, FMargin(10.f, 5.f))
        ];
    Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[AddBar];

    // Live search bar (rebuilds only ListContainer so keyboard focus stays in SearchBox while typing)
    TSharedPtr<SVerticalBox> ListContainer = SNew(SVerticalBox);
    TSharedPtr<SEditableTextBox> SearchBox;
    const FString InitialQuery = CollectionSearchFilters.FindRef(MapKey);

    auto PopulateList = [WeakSelf, ListContainer, MapKey, MapObj, ItemKeys, bIsMaterials, bIsMeshData, bIsPhysicalMaterials](const FString& RawQuery)
    {
        UProjectEditorWidget* Self = WeakSelf.Get();
        if (!Self || !ListContainer.IsValid()) return;
        ListContainer->ClearChildren();

        const FString Query = RawQuery.TrimStartAndEnd();
        int32 ShownCount = 0;
        for (const FString& ItemName : ItemKeys)
        {
            const TSharedPtr<FJsonObject>* EntryPtr = nullptr;
            const bool bHasEntry = MapObj.IsValid() && MapObj->TryGetObjectField(ItemName, EntryPtr) && EntryPtr && EntryPtr->IsValid();

            if (!Query.IsEmpty())
            {
                bool bMatched = ItemName.Contains(Query, ESearchCase::IgnoreCase);
                if (!bMatched && bHasEntry)
                {
                    FString PhysMat;
                    if ((*EntryPtr)->TryGetStringField(TEXT("PhysicalMaterial"), PhysMat) && PhysMat.Contains(Query, ESearchCase::IgnoreCase))
                    {
                        bMatched = true;
                    }
                    if (!bMatched)
                    {
                        const TArray<TSharedPtr<FJsonValue>>* TagArr = nullptr;
                        if ((*EntryPtr)->TryGetArrayField(TEXT("Tags"), TagArr) && TagArr)
                        {
                            for (const TSharedPtr<FJsonValue>& TV : *TagArr)
                            {
                                FString TS;
                                if (TV.IsValid() && TV->TryGetString(TS) && TS.Contains(Query, ESearchCase::IgnoreCase))
                                {
                                    bMatched = true;
                                    break;
                                }
                            }
                        }
                    }
                }
                if (!bMatched) continue;
            }

            FString Badge = TEXT("Default");
            if (bHasEntry)
            {
                const int32 FieldCnt = (*EntryPtr)->Values.Num();
                const TArray<TSharedPtr<FJsonValue>>* TagArr = nullptr;
                const int32 TagCnt = ((bIsMaterials || bIsMeshData || bIsPhysicalMaterials) && (*EntryPtr)->TryGetArrayField(TEXT("Tags"), TagArr) && TagArr) ? TagArr->Num() : 0;
                if ((bIsMaterials || bIsMeshData || bIsPhysicalMaterials) && TagCnt > 0)
                {
                    Badge = FString::Printf(TEXT("%d fields | %d tags"), FieldCnt, TagCnt);
                }
                else
                {
                    Badge = FString::Printf(TEXT("%d %s"), FieldCnt, FieldCnt == 1 ? TEXT("field") : TEXT("fields"));
                }
            }
            Self->AddFieldNavigationRow(ListContainer.ToSharedRef(), ItemName, Badge, [WeakSelf, ItemName]()
            {
                if (auto* S = WeakSelf.Get()) S->OpenSubItemEditor(ItemName);
            });
            ++ShownCount;
        }

        if (ShownCount == 0)
        {
            const TCHAR* EmptyText = !Query.IsEmpty()
                ? TEXT("No matching entries found.")
                : (bIsMaterials ? TEXT("No materials found. Add one above.") : (bIsPhysicalMaterials ? TEXT("No physical materials found. Add one above.") : TEXT("No meshes found. Add one above.")));
            ListContainer->AddSlot().AutoHeight().Padding(4.f)
            [
                SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(V3DEditorUI::Text(EmptyText))
            ];
        }
    };

    auto SearchBar = SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1.f).Padding(0.f, 0.f, 6.f, 0.f)
        [
            SAssignNew(SearchBox, SEditableTextBox)
            .Style(&EditorInputStyle)
            .Text(Text(InitialQuery))
            .HintText(Text(bIsMaterials ? TEXT("Search materials or tags...") : (bIsPhysicalMaterials ? TEXT("Search physical materials or tags...") : TEXT("Search meshes or tags..."))))
            .OnTextChanged_Lambda([WeakSelf, MapKey, PopulateList](const FText& NewText)
            {
                if (auto* Self = WeakSelf.Get())
                {
                    const FString Q = NewText.ToString();
                    Self->CollectionSearchFilters.Add(MapKey, Q);
                    PopulateList(Q);
                }
            })
        ]
        + SHorizontalBox::Slot().AutoWidth()
        [
            MakeEditorButton(TEXT("Clear"), [WeakSelf, MapKey, SearchBox, PopulateList]()
            {
                if (auto* Self = WeakSelf.Get())
                {
                    Self->CollectionSearchFilters.Remove(MapKey);
                    if (SearchBox.IsValid()) SearchBox->SetText(FText::GetEmpty());
                    PopulateList(FString());
                }
            }, FMargin(8.f, 5.f))
        ];
    Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 10.f)[SearchBar];
    Box->AddSlot().AutoHeight()[ListContainer.ToSharedRef()];
    PopulateList(InitialQuery);
}

void UProjectEditorWidget::SyncBlendShapesToPreview() const
{
    if (!Preview.IsValid() || !Current.IsValid() || !Current->Json.IsValid()) return;
    TMap<FString, float> Weights;
    const TSharedPtr<FJsonObject>* BPObj = nullptr;
    if (Current->Json->TryGetObjectField(TEXT("BlendShapes"), BPObj) && BPObj && BPObj->IsValid())
    {
        for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : (*BPObj)->Values)
        {
            double W = 0.0;
            if (Pair.Value.IsValid() && Pair.Value->TryGetNumber(W) && FMath::IsFinite(W))
            {
                Weights.Add(Pair.Key, FMath::Clamp(static_cast<float>(W), 0.0f, 1.0f));
            }
        }
    }
    Preview->SetMorphTargetWeights(Weights);
}

void UProjectEditorWidget::AddBlendShapesSection(const TSharedRef<SVerticalBox>& Box)
{
    using namespace V3DEditorUI;
    if (!Current.IsValid() || !Current->Json.IsValid()) return;

    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();

    const TSharedPtr<FJsonObject>* BPPtr = nullptr;
    TSharedPtr<FJsonObject> BPObj;
    if (Current->Json->TryGetObjectField(TEXT("BlendShapes"), BPPtr) && BPPtr && BPPtr->IsValid())
    {
        BPObj = *BPPtr;
    }

    if (!Current->SourcePath.IsEmpty())
    {
        EnsureBlendShapesLoaded(Current->SourcePath);
    }
    TArray<FString> MorphNames;
    for (const FString& M : CachedBlendShapes)
    {
        if (!M.IsEmpty()) MorphNames.AddUnique(M);
    }
    if (Preview.IsValid())
    {
        for (const FString& M : Preview->GetMorphTargetNames())
        {
            if (!M.IsEmpty()) MorphNames.AddUnique(M);
        }
    }
    if (BPObj.IsValid())
    {
        for (const auto& Pair : BPObj->Values)
        {
            if (!Pair.Key.IsEmpty()) MorphNames.AddUnique(FString(*Pair.Key));
        }
    }
    MorphNames.Sort();

    auto HeaderRow = SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
        [
            SNew(STextBlock).TextStyle(&EditorTextStyle)
            .Text(Text(FString::Printf(TEXT("Mesh Blend Shapes / Morph Targets (%d)"), MorphNames.Num())))
        ]
        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
        [
            MakeDangerButton(TEXT("Reset All"), [WeakSelf]()
            {
                auto* Self = WeakSelf.Get();
                if (!Self || Self->bRawDirty || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
                Self->Remember();
                Self->Current->Json->SetObjectField(TEXT("BlendShapes"), MakeShared<FJsonObject>());
                if (Self->Preview.IsValid()) Self->Preview->ClearMorphTargetWeights();
                Self->Changed();
            }, FMargin(10.f, 4.f))
        ];
    Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[HeaderRow];

    TSharedPtr<SVerticalBox> SliderList = SNew(SVerticalBox);
    TSharedPtr<SEditableTextBox> SearchBox;
    const FString InitialQuery = CollectionSearchFilters.FindRef(TEXT("BlendShapes"));

    auto PopulateSliders = [WeakSelf, SliderList, MorphNames, Palette](const FString& RawQuery)
    {
        UProjectEditorWidget* Self = WeakSelf.Get();
        if (!Self || !SliderList.IsValid() || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
        SliderList->ClearChildren();

        const FString Query = RawQuery.TrimStartAndEnd();
        const TSharedPtr<FJsonObject>* CurBPPtr = nullptr;
        TSharedPtr<FJsonObject> CurBP;
        if (Self->Current->Json->TryGetObjectField(TEXT("BlendShapes"), CurBPPtr) && CurBPPtr && CurBPPtr->IsValid())
        {
            CurBP = *CurBPPtr;
        }

        int32 Shown = 0;
        for (const FString& MorphName : MorphNames)
        {
            if (!Query.IsEmpty() && !MorphName.Contains(Query, ESearchCase::IgnoreCase)) continue;
            float CurWeight = 0.0f;
            if (CurBP.IsValid())
            {
                double W = 0.0;
                if (CurBP->TryGetNumberField(MorphName, W) && FMath::IsFinite(W)) CurWeight = FMath::Clamp(static_cast<float>(W), 0.0f, 1.0f);
            }
            TSharedPtr<STextBlock> ValText;
            auto Row = SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(0.38f).VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
                [
                    SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(Text(MorphName))
                ]
                + SHorizontalBox::Slot().FillWidth(0.46f).VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
                [
                    SNew(SSlider)
                    .MinValue(0.0f)
                    .MaxValue(1.0f)
                    .Value(CurWeight)
                    .OnValueChanged_Lambda([WeakSelf, MorphName, ValText](float NewVal)
                    {
                        auto* S = WeakSelf.Get();
                        if (!S || S->bRawDirty || !S->Current.IsValid() || !S->Current->Json.IsValid()) return;
                        const float Clamped = FMath::Clamp(NewVal, 0.0f, 1.0f);
                        const TSharedPtr<FJsonObject>* Ptr = nullptr;
                        TSharedPtr<FJsonObject> Obj;
                        if (S->Current->Json->TryGetObjectField(TEXT("BlendShapes"), Ptr) && Ptr && Ptr->IsValid()) Obj = *Ptr;
                        else { Obj = MakeShared<FJsonObject>(); S->Current->Json->SetObjectField(TEXT("BlendShapes"), Obj); }
                        if (Clamped <= 0.0005f) Obj->RemoveField(MorphName);
                        else Obj->SetNumberField(MorphName, Clamped);
                        if (S->Preview.IsValid()) S->Preview->SetMorphTargetWeight(MorphName, Clamped);
                        if (ValText.IsValid()) ValText->SetText(Text(FString::Printf(TEXT("%.2f"), Clamped)));
                        S->Current->bDirty = true;
                    })
                    .OnMouseCaptureEnd_Lambda([WeakSelf]()
                    {
                        if (auto* S = WeakSelf.Get()) S->Changed();
                    })
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 6.f, 0.f)
                [
                    SAssignNew(ValText, STextBlock)
                    .TextStyle(&Self->EditorBadgeTextStyle)
                    .ColorAndOpacity(FSlateColor(Palette.Muted))
                    .Text(Text(FString::Printf(TEXT("%.2f"), CurWeight)))
                ];
            SliderList->AddSlot().AutoHeight().Padding(0.f, 3.f)[Row];
            ++Shown;
        }

        if (Shown == 0)
        {
            SliderList->AddSlot().AutoHeight().Padding(6.f)
            [
                SNew(STextBlock).TextStyle(&Self->EditorBadgeTextStyle)
                .ColorAndOpacity(FSlateColor(Palette.Muted))
                .AutoWrapText(true)
                .Text(Text(MorphNames.IsEmpty()
                    ? TEXT("No morph targets detected on the current preview mesh. Load a GLB/glTF mesh containing morph targets (blend shapes) to edit and preview weights.")
                    : TEXT("No matching blend shapes.")))
            ];
        }
    };

    auto SearchBar = SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1.f).Padding(0.f, 0.f, 6.f, 0.f)
        [
            SAssignNew(SearchBox, SEditableTextBox)
            .Style(&EditorInputStyle)
            .Text(Text(InitialQuery))
            .HintText(Text(TEXT("Search blend shapes / morph targets...")))
            .OnTextChanged_Lambda([WeakSelf, PopulateSliders](const FText& NewText)
            {
                if (auto* Self = WeakSelf.Get())
                {
                    const FString Q = NewText.ToString();
                    Self->CollectionSearchFilters.Add(TEXT("BlendShapes"), Q);
                    PopulateSliders(Q);
                }
            })
        ]
        + SHorizontalBox::Slot().AutoWidth()
        [
            MakeEditorButton(TEXT("Clear"), [WeakSelf, SearchBox, PopulateSliders]()
            {
                if (auto* Self = WeakSelf.Get())
                {
                    Self->CollectionSearchFilters.Remove(TEXT("BlendShapes"));
                    if (SearchBox.IsValid()) SearchBox->SetText(FText::GetEmpty());
                    PopulateSliders(FString());
                }
            }, FMargin(8.f, 5.f))
        ];
    Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[SearchBar];
    Box->AddSlot().AutoHeight()[SliderList.ToSharedRef()];
    PopulateSliders(InitialQuery);
}

void UProjectEditorWidget::AddBlendShapeEventsSection(const TSharedRef<SVerticalBox>& Box)
{
    using namespace V3DEditorUI;
    if (!Current.IsValid() || !Current->Json.IsValid()) return;

    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();

    const TSharedPtr<FJsonObject>* EventsPtr = nullptr;
    TSharedPtr<FJsonObject> EventsObj;
    if (Current->Json->TryGetObjectField(TEXT("BlendShapeEvents"), EventsPtr) && EventsPtr && EventsPtr->IsValid())
    {
        EventsObj = *EventsPtr;
    }

    // Level 2: Editing morph weights for a specific event preset
    if (!ActiveSubItemKey.IsEmpty())
    {
        const FString EventName = ActiveSubItemKey;
        if (!EventsObj.IsValid())
        {
            EventsObj = MakeShared<FJsonObject>();
            Current->Json->SetObjectField(TEXT("BlendShapeEvents"), EventsObj);
        }
        const TSharedPtr<FJsonObject>* PresetPtr = nullptr;
        TSharedPtr<FJsonObject> PresetObj;
        if (EventsObj->TryGetObjectField(EventName, PresetPtr) && PresetPtr && PresetPtr->IsValid())
        {
            PresetObj = *PresetPtr;
        }
        else
        {
            PresetObj = MakeShared<FJsonObject>();
            EventsObj->SetObjectField(EventName, PresetObj);
        }

        auto ApplyEventToPreview = [WeakSelf, EventName]()
        {
            auto* Self = WeakSelf.Get();
            if (!Self || !Self->Preview.IsValid() || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
            const TSharedPtr<FJsonObject>* EvPtr = nullptr;
            if (!Self->Current->Json->TryGetObjectField(TEXT("BlendShapeEvents"), EvPtr) || !EvPtr || !EvPtr->IsValid()) return;
            const TSharedPtr<FJsonObject>* PPtr = nullptr;
            if (!(*EvPtr)->TryGetObjectField(EventName, PPtr) || !PPtr || !PPtr->IsValid()) return;
            TMap<FString, float> Weights;
            for (const auto& P : (*PPtr)->Values)
            {
                double W = 0.0;
                if (P.Value.IsValid() && P.Value->TryGetNumber(W) && FMath::IsFinite(W))
                {
                    Weights.Add(FString(*P.Key), FMath::Clamp(static_cast<float>(W), 0.0f, 1.0f));
                }
            }
            Self->Preview->SetMorphTargetWeights(Weights);
        };

        auto ActionBar = SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
            [
                SNew(STextBlock).TextStyle(&EditorTextStyle)
                .Text(Text(FString::Printf(TEXT("Event Preset: %s"), *EventName)))
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 6.f, 0.f)
            [
                MakeEditorButton(TEXT("Preview Event"), [ApplyEventToPreview]() { ApplyEventToPreview(); }, FMargin(8.f, 4.f))
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 6.f, 0.f)
            [
                MakeEditorButton(TEXT("Reset Preview"), [WeakSelf]()
                {
                    if (auto* S = WeakSelf.Get()) S->SyncBlendShapesToPreview();
                }, FMargin(8.f, 4.f))
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
            [
                MakeDangerButton(TEXT("Delete Event"), [WeakSelf, EventName]()
                {
                    auto* Self = WeakSelf.Get();
                    if (!Self || Self->bRawDirty || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
                    const TSharedPtr<FJsonObject>* EvPtr = nullptr;
                    if (Self->Current->Json->TryGetObjectField(TEXT("BlendShapeEvents"), EvPtr) && EvPtr && EvPtr->IsValid())
                    {
                        Self->Remember();
                        (*EvPtr)->RemoveField(EventName);
                        Self->ActiveSubItemKey.Reset();
                        Self->SyncBlendShapesToPreview();
                        Self->Changed();
                    }
                }, FMargin(8.f, 4.f))
            ];
        Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[ActionBar];

        if (!Current->SourcePath.IsEmpty())
        {
            EnsureBlendShapesLoaded(Current->SourcePath);
        }
        TArray<FString> MorphNames;
        for (const FString& M : CachedBlendShapes)
        {
            if (!M.IsEmpty()) MorphNames.AddUnique(M);
        }
        if (Preview.IsValid())
        {
            for (const FString& M : Preview->GetMorphTargetNames())
            {
                if (!M.IsEmpty()) MorphNames.AddUnique(M);
            }
        }
        for (const auto& P : PresetObj->Values)
        {
            if (!P.Key.IsEmpty()) MorphNames.AddUnique(FString(*P.Key));
        }
        MorphNames.Sort();

        if (MorphNames.IsEmpty())
        {
            Box->AddSlot().AutoHeight().Padding(6.f)
            [
                SNew(STextBlock).TextStyle(&EditorBadgeTextStyle).ColorAndOpacity(FSlateColor(Palette.Muted))
                .AutoWrapText(true)
                .Text(Text(TEXT("No morph targets detected on the current preview mesh.")))
            ];
            return;
        }

        for (const FString& MorphName : MorphNames)
        {
            float CurWeight = 0.0f;
            double W = 0.0;
            if (PresetObj->TryGetNumberField(MorphName, W) && FMath::IsFinite(W))
            {
                CurWeight = FMath::Clamp(static_cast<float>(W), 0.0f, 1.0f);
            }
            TSharedPtr<STextBlock> ValText;
            auto Row = SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(0.38f).VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
                [
                    SNew(STextBlock).TextStyle(&EditorTextStyle).Text(Text(MorphName))
                ]
                + SHorizontalBox::Slot().FillWidth(0.46f).VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
                [
                    SNew(SSlider)
                    .MinValue(0.0f)
                    .MaxValue(1.0f)
                    .Value(CurWeight)
                    .OnValueChanged_Lambda([WeakSelf, EventName, MorphName, ValText, ApplyEventToPreview](float NewVal)
                    {
                        auto* S = WeakSelf.Get();
                        if (!S || S->bRawDirty || !S->Current.IsValid() || !S->Current->Json.IsValid()) return;
                        const float Clamped = FMath::Clamp(NewVal, 0.0f, 1.0f);
                        const TSharedPtr<FJsonObject>* EvPtr = nullptr;
                        TSharedPtr<FJsonObject> EvObj;
                        if (S->Current->Json->TryGetObjectField(TEXT("BlendShapeEvents"), EvPtr) && EvPtr && EvPtr->IsValid()) EvObj = *EvPtr;
                        else { EvObj = MakeShared<FJsonObject>(); S->Current->Json->SetObjectField(TEXT("BlendShapeEvents"), EvObj); }
                        const TSharedPtr<FJsonObject>* PPtr = nullptr;
                        TSharedPtr<FJsonObject> PObj;
                        if (EvObj->TryGetObjectField(EventName, PPtr) && PPtr && PPtr->IsValid()) PObj = *PPtr;
                        else { PObj = MakeShared<FJsonObject>(); EvObj->SetObjectField(EventName, PObj); }
                        if (Clamped <= 0.0005f) PObj->RemoveField(MorphName);
                        else PObj->SetNumberField(MorphName, Clamped);
                        if (ValText.IsValid()) ValText->SetText(Text(FString::Printf(TEXT("%.2f"), Clamped)));
                        S->Current->bDirty = true;
                        ApplyEventToPreview();
                    })
                    .OnMouseCaptureEnd_Lambda([WeakSelf]()
                    {
                        if (auto* S = WeakSelf.Get()) S->Changed();
                    })
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                [
                    SAssignNew(ValText, STextBlock)
                    .TextStyle(&EditorBadgeTextStyle)
                    .ColorAndOpacity(FSlateColor(Palette.Muted))
                    .Text(Text(FString::Printf(TEXT("%.2f"), CurWeight)))
                ];
            Box->AddSlot().AutoHeight().Padding(0.f, 3.f)[Row];
        }
        return;
    }

    // Level 1: Event preset list + quick-add standard events
    TSharedPtr<SEditableTextBox> NewEventInput;
    auto AddEventFn = [WeakSelf](const FString& RawName)
    {
        auto* Self = WeakSelf.Get();
        const FString Clean = RawName.TrimStartAndEnd();
        if (!Self || Self->bRawDirty || Clean.IsEmpty() || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
        Self->Remember();
        const TSharedPtr<FJsonObject>* EvPtr = nullptr;
        TSharedPtr<FJsonObject> EvObj;
        if (Self->Current->Json->TryGetObjectField(TEXT("BlendShapeEvents"), EvPtr) && EvPtr && EvPtr->IsValid()) EvObj = *EvPtr;
        else { EvObj = MakeShared<FJsonObject>(); Self->Current->Json->SetObjectField(TEXT("BlendShapeEvents"), EvObj); }
        if (!EvObj->HasField(Clean))
        {
            EvObj->SetObjectField(Clean, MakeShared<FJsonObject>());
        }
        Self->ActiveSubItemKey = Clean;
        Self->Changed();
    };

    auto AddBar = SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1.f).Padding(0.f, 0.f, 6.f, 0.f)
        [
            SAssignNew(NewEventInput, SEditableTextBox)
            .Style(&EditorInputStyle)
            .HintText(Text(TEXT("New event name (e.g. happy, angry, jump, hurt, enter_water)...")))
        ]
        + SHorizontalBox::Slot().AutoWidth()
        [
            MakeEditorButton(TEXT("+ Add Event"), [NewEventInput, AddEventFn]()
            {
                if (NewEventInput.IsValid()) AddEventFn(NewEventInput->GetText().ToString());
            }, FMargin(10.f, 5.f))
        ];
    Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[AddBar];

    static const TCHAR* BuiltinEvents[] = {
        TEXT("idle"), TEXT("blink"), TEXT("walk"), TEXT("run"), TEXT("jump"), TEXT("land"),
        TEXT("swim"), TEXT("enter_water"), TEXT("exit_water"), TEXT("ragdoll"), TEXT("hurt"), TEXT("interact")
    };
    auto QuickRow = SNew(SWrapBox).UseAllottedSize(true);
    for (const TCHAR* Ev : BuiltinEvents)
    {
        const FString EvStr(Ev);
        QuickRow->AddSlot().Padding(0.f, 0.f, 4.f, 4.f)
        [
            MakeEditorButton(*(TEXT("+ ") + EvStr), [AddEventFn, EvStr]() { AddEventFn(EvStr); }, FMargin(7.f, 3.f))
        ];
    }
    Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 10.f)[QuickRow];

    TArray<FString> EventKeys;
    if (EventsObj.IsValid())
    {
        for (const auto& P : EventsObj->Values)
        {
            if (!P.Key.IsEmpty()) EventKeys.AddUnique(FString(*P.Key));
        }
    }
    EventKeys.Sort();

    if (EventKeys.IsEmpty())
    {
        Box->AddSlot().AutoHeight().Padding(4.f)
        [
            SNew(STextBlock).TextStyle(&EditorBadgeTextStyle).ColorAndOpacity(FSlateColor(Palette.Muted))
            .Text(Text(TEXT("No blend shape events yet. Add an event above to map morph weights to runtime or Lua events.")))
        ];
        return;
    }

    for (const FString& EvKey : EventKeys)
    {
        int32 WeightCount = 0;
        const TSharedPtr<FJsonObject>* PPtr = nullptr;
        if (EventsObj.IsValid() && EventsObj->TryGetObjectField(EvKey, PPtr) && PPtr && PPtr->IsValid())
        {
            WeightCount = (*PPtr)->Values.Num();
        }
        const FString Badge = FString::Printf(TEXT("%d %s"), WeightCount, WeightCount == 1 ? TEXT("pose") : TEXT("poses"));
        AddFieldNavigationRow(Box, EvKey, Badge, [WeakSelf, EvKey]()
        {
            if (auto* Self = WeakSelf.Get()) Self->OpenSubItemEditor(EvKey);
        });
    }
}

FString UProjectEditorWidget::SummarizeJsonFieldValue(const TSharedPtr<FJsonValue>& Value)
{
    if (!Value.IsValid()) return TEXT("null");
    switch (Value->Type)
    {
    case EJson::Boolean:
        return Value->AsBool() ? TEXT("true") : TEXT("false");
    case EJson::Number:
        return FString::SanitizeFloat(Value->AsNumber());
    case EJson::String:
    {
        FString Str = Value->AsString();
        if (Str.IsEmpty()) return TEXT("(empty)");
        if (Str.Len() > 42) Str = Str.Left(39) + TEXT("...");
        return Str;
    }
    case EJson::Array:
    {
        const int32 Count = Value->AsArray().Num();
        return FString::Printf(TEXT("[ %d %s ]"), Count, Count == 1 ? TEXT("item") : TEXT("items"));
    }
    case EJson::Object:
    {
        const TSharedPtr<FJsonObject> Obj = Value->AsObject();
        const int32 Count = Obj.IsValid() ? Obj->Values.Num() : 0;
        return FString::Printf(TEXT("{ %d %s }"), Count, Count == 1 ? TEXT("field") : TEXT("fields"));
    }
    default:
        return TEXT("null");
    }
}

void UProjectEditorWidget::AddFieldNavigationRow(const TSharedRef<SVerticalBox>& Box, const FString& Title,
    const FString& Summary, TFunction<void()> OnClicked)
{
    using namespace V3DEditorUI;
    const V3DHUDStyle::FAuthoringPalette Palette = GetThemePalette();
    Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)
    [
        SNew(SBorder)
        .BorderImage(&EditorCardOuterBrush)
        .BorderBackgroundColor(CardBorderColor(bDarkMode, false))
        .Padding(1.f)
        [
            SNew(SButton)
            .ButtonStyle(&EditorSectionHeaderButtonStyle)
            .ContentPadding(FMargin(12.f, 9.f))
            .OnClicked_Lambda([Action = MoveTemp(OnClicked)]()
            {
                if (Action) Action();
                return FReply::Handled();
            })
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(0.f, 0.f, 10.f, 0.f)
                [
                    SNew(STextBlock)
                    .TextStyle(&EditorTextStyle)
                    .Text(Text(Title))
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 10.f, 0.f)
                [
                    SNew(STextBlock)
                    .TextStyle(&EditorBadgeTextStyle)
                    .ColorAndOpacity(FSlateColor(Palette.Muted))
                    .Text(Text(Summary))
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                [
                    SNew(STextBlock)
                    .TextStyle(&EditorTextStyle)
                    .ColorAndOpacity(FSlateColor(Palette.Selection))
                    .Text(Text(TEXT(">")))
                ]
            ]
        ]
    ];
}

void UProjectEditorWidget::RefreshForm()
{
    using namespace V3DEditorUI;
    bFormRefreshPending = false;
    if (!Form || !Raw || !Current) return;
    if (ActiveFieldDocumentPath != Current->Path)
    {
        ActiveFieldDocumentPath = Current->Path;
        ActiveFieldKey.Reset();
        ActiveSubItemKey.Reset();
    }
    if (FormScrollRestoreHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(FormScrollRestoreHandle);
        FormScrollRestoreHandle.Reset();
    }
    const float SavedScrollOffset = FormScrollBox.IsValid() ? FormScrollBox->GetScrollOffset() : 0.0f;
    TGuardValue<bool> RebuildGuard(bRebuildingForm, true);
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().DismissAllMenus();
    }
    Form->ClearChildren();
    ActiveFormSectionPaths.Reset();
    FormSectionWidgets.Reset();
    NodeSearchResultsBox.Reset();
    LuaEditorBox.Reset();
    if (LuaAutocompleteBox.IsValid()) LuaAutocompleteBox->ClearChildren();
    FormRowsRemaining = 1500;
    UpdateImagePreviewForCurrentDocument();
    if (!Current->bIsLuaScript)
    {
        TGuardValue<bool> RawGuard(bSettingRaw, true);
        if (!bRawDirty)
        {
            RawDraft = Current->Json ? V3DProjectEditor::Serialize(Current->Json) : Current->DiskText;
        }
        if (Raw.IsValid()) Raw->SetText(Text(RawDraft));
    }

    // If the currently open JSON field was deleted or is no longer present, return to the root field list.
    if (!Current->bIsLuaScript && Current->Json.IsValid() && !ActiveFieldKey.IsEmpty()
        && !Current->Json->HasField(ActiveFieldKey))
    {
        ActiveFieldKey.Reset();
        ActiveSubItemKey.Reset();
    }

    const bool bInFieldDetail = !Current->bIsLuaScript && Current->Json.IsValid() && !ActiveFieldKey.IsEmpty();
    auto FriendlyActiveFieldLabel = [&]() -> FString
    {
        if (ActiveFieldKey == TEXT("Tags")) return TEXT("Model Global Tags");
        if (!ActiveSubItemKey.IsEmpty())
        {
            return ActiveFieldKey + TEXT("  /  ") + ActiveSubItemKey;
        }
        return ActiveFieldKey;
    };

    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    auto DocHeaderRow = SNew(SHorizontalBox);
    if (bInFieldDetail)
    {
        DocHeaderRow->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 10.f, 0.f)
        [
            MakeEditorButton(TEXT("< Back"), [WeakSelf]()
            {
                if (auto* Self = WeakSelf.Get()) Self->NavigateBackFromFieldEditor();
            }, FMargin(12.f, 6.f))
        ];
        DocHeaderRow->AddSlot().FillWidth(1.f).VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
        [
            SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true)
            .Text(Text(Current->Label + TEXT("  /  ") + FriendlyActiveFieldLabel()))
        ];
        DocHeaderRow->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 6.f, 0.f)
        [
            MakeEditorButton(TEXT("Expand All"), [WeakSelf]()
            {
                if (auto* Self = WeakSelf.Get()) Self->SetAllFormSectionsExpanded(true);
            }, FMargin(11.f, 6.f))
        ];
        DocHeaderRow->AddSlot().AutoWidth().VAlign(VAlign_Center)
        [
            MakeEditorButton(TEXT("Collapse All"), [WeakSelf]()
            {
                if (auto* Self = WeakSelf.Get()) Self->SetAllFormSectionsExpanded(false);
            }, FMargin(11.f, 6.f))
        ];
    }
    else
    {
        DocHeaderRow->AddSlot().FillWidth(1.f).VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
        [
            SNew(STextBlock).TextStyle(&EditorTextStyle).AutoWrapText(true).Text(Text(Current->Label +
                (Current->SourcePath.IsEmpty() ? TEXT("") : TEXT("\nSource: ") + FPaths::GetCleanFilename(Current->SourcePath))))
        ];
        if (!Current->bIsLuaScript && Current->Json.IsValid())
        {
            DocHeaderRow->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 6.f, 0.f)
            [
                MakeEditorButton(TEXT("Clean Invalid"), [WeakSelf]()
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Self->bBusy || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    Self->Remember();
                    const int32 Removed = V3DProjectEditor::RemoveIncompatibleFields(*Self->Current);
                    if (Removed > 0)
                    {
                        Self->Message = FString::Printf(TEXT("Removed %d incompatible field(s) for this type."), Removed);
                        Self->Changed();
                    }
                    else
                    {
                        if (!Self->Current->Undo.IsEmpty()) Self->Current->Undo.Pop();
                        Self->Message = TEXT("No incompatible fields found for this type.");
                    }
                }, FMargin(10.f, 6.f))
            ];
            DocHeaderRow->AddSlot().AutoWidth().VAlign(VAlign_Center)
            [
                MakeDangerButton(TEXT("Reset (Keep Core)"), [WeakSelf]()
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Self->bBusy || !Self->Current.IsValid() || !Self->Current->Json.IsValid()) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    Self->Remember();
                    const int32 ResetCount = V3DProjectEditor::ResetOptionalFields(*Self->Current);
                    if (ResetCount > 0)
                    {
                        Self->Message = FString::Printf(TEXT("Reset %d optional field(s); kept required identity fields."), ResetCount);
                        Self->Changed();
                    }
                    else
                    {
                        if (!Self->Current->Undo.IsEmpty()) Self->Current->Undo.Pop();
                        Self->Message = TEXT("Only required identity fields are present.");
                    }
                }, FMargin(10.f, 6.f))
            ];
        }
    }
    Form->AddSlot().AutoHeight().Padding(0.f, 2.f, 0.f, 10.f)
    [
        SNew(SBorder)
        .BorderImage(&EditorCardOuterBrush)
        .BorderBackgroundColor(CardBorderColor(bDarkMode, false))
        .Padding(1.f)
        [
            SNew(SBorder)
            .BorderImage(&EditorCardInnerBrush)
            .BorderBackgroundColor(CachedPalette.Panel)
            .Padding(FMargin(10.f, 8.f))
            [
                DocHeaderRow
            ]
        ]
    ];
    if (Current->bIsLuaScript)
    {
        BuildLuaScriptEditor(Form.ToSharedRef());
        return;
    }
    if (!Current->Json) { Message = TEXT("Invalid source JSON: repair it in the advanced editor, then Apply JSON."); return; }
    if (Preview) Preview->SetOverlaysFromJson(Current->Json);

    bool bIsModelDoc = false;
    if (!Current->SourcePath.IsEmpty())
    {
        FString AssetType;
        Current->Json->TryGetStringField(TEXT("AssetType"), AssetType);
        const FString Ext = FPaths::GetExtension(Current->SourcePath).ToLower();
        const bool bModelExt = (Ext == TEXT("glb") || Ext == TEXT("gltf"));
        bIsModelDoc = bModelExt && (AssetType.IsEmpty() || AssetType == TEXT("Model"));
    }

    if (bInFieldDetail)
    {
        if (ActiveFieldKey == TEXT("MeshData"))
        {
            AddCollectionDrillDownSection(Form.ToSharedRef(), TEXT("MeshData"), bIsModelDoc);
        }
        else if (ActiveFieldKey == TEXT("Materials"))
        {
            AddCollectionDrillDownSection(Form.ToSharedRef(), TEXT("Materials"), bIsModelDoc);
        }
        else if (ActiveFieldKey == TEXT("PhysicalMaterials"))
        {
            if (ActiveSubItemKey.IsEmpty())
            {
                AddPhysicalMaterialsSection(Form.ToSharedRef());
            }
            AddCollectionDrillDownSection(Form.ToSharedRef(), TEXT("PhysicalMaterials"), false);
        }
        else if (bIsModelDoc && ActiveFieldKey == TEXT("BlendShapes"))
        {
            AddBlendShapesSection(Form.ToSharedRef());
        }
        else if (bIsModelDoc && ActiveFieldKey == TEXT("BlendShapeEvents"))
        {
            AddBlendShapeEventsSection(Form.ToSharedRef());
        }
        else if (bIsModelDoc && ActiveFieldKey == TEXT("Tags"))
        {
            AddTagsSection(Form.ToSharedRef(), 1);
        }
        else
        {
            AddObject(Current->Json, V3DProjectEditor::Suggestions(*Current), Form.ToSharedRef(), 0, FString(), Current->Path, ActiveFieldKey, false);
        }
    }
    else
    {
        // Common identity fields (Name, Version, AssetType) render inline first; all supported fields appear below and auto-add on click.
        AddObject(Current->Json, V3DProjectEditor::Suggestions(*Current), Form.ToSharedRef(), 0, FString(), Current->Path, FString(), true);

    }
    if (FormScrollBox.IsValid() && SavedScrollOffset > 0.0f)
    {
        FormScrollBox->SetScrollOffset(SavedScrollOffset);
        FormScrollRestoreHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakSelf, SavedScrollOffset](float)
        {
            if (UProjectEditorWidget* Self = WeakSelf.Get())
            {
                Self->FormScrollRestoreHandle.Reset();
                if (Self->FormScrollBox.IsValid())
                {
                    Self->FormScrollBox->SetScrollOffset(SavedScrollOffset);
                }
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
            else if (ArrayKey == TEXT("Waters"))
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
    const TSharedRef<SVerticalBox>& Box, int32 Depth, const FString& Context, const FString& PathPrefix,
    const FString& OnlyKey, bool bFieldListMode)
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
        for (const auto& Pair : Object->Values) Keys.Add(FString(*Pair.Key));
        if (Suggested) for (const auto& Pair : Suggested->Values) Keys.AddUnique(FString(*Pair.Key));
        // Deterministic hierarchical field ordering: Inline common fields (Name/Version/AssetType) -> Type hierarchy -> Sub-structures -> Alphabetical
        auto FieldOrderRank = [](const FString& K) -> int32
        {
            static const TMap<FString, int32> Ranks = {
                // Common inline fields first
                {TEXT("Name"), 1}, {TEXT("Version"), 2}, {TEXT("AssetType"), 3},
                {TEXT("ProjectType"), 4}, {TEXT("UUID"), 5},
                {TEXT("DisplayName"), 6}, {TEXT("WorldName"), 7}, {TEXT("GameMode"), 8},
                {TEXT("DefaultGameMode"), 9}, {TEXT("ModelType"), 10}, {TEXT("DynamicType"), 11},
                {TEXT("IsPlayer"), 12}, {TEXT("VehicleType"), 12}, {TEXT("ItemType"), 13}, {TEXT("ShowInItemList"), 14},
                {TEXT("IconPath"), 15}, {TEXT("Shader"), 16}, {TEXT("MaterialMode"), 17}, {TEXT("TwoSided"), 18}, {TEXT("Tags"), 19}, {TEXT("BlendShapes"), 20}, {TEXT("BlendShapeEvents"), 21},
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
                {TEXT("Notes"), 65}, {TEXT("bAllowProjectAssets"), 66}, {TEXT("RequiredModules"), 66}, {TEXT("AllowedModules"), 66}, {TEXT("bAllowPlayerSwitching"), 67},
                {TEXT("WorldIcon"), 66}, {TEXT("DefaultPlayerCharacter"), 67}, {TEXT("bAutoDetectLinkedInstances"), 68},
                {TEXT("bBuildLumenCards"), 68}, {TEXT("bBuildNavMesh"), 69},
                {TEXT("WorldPermissionMode"), 68}, {TEXT("WorldAuthMethod"), 69}, {TEXT("WorldPassword"), 70},
                {TEXT("WorldAuthServerUrl"), 70}, {TEXT("WorldAuthKeyId"), 70},
                {TEXT("Latitude"), 71}, {TEXT("Longitude"), 72}, {TEXT("AxialTilt"), 73},
                {TEXT("OneYearDays"), 74}, {TEXT("OneDayTime"), 75}, {TEXT("TimeSpeed"), 76},
                {TEXT("SunAngularRadius"), 77}, {TEXT("MoonAngularRadius"), 78},
                {TEXT("bOcean"), 79}, {TEXT("OceanHeightCm"), 80}, {TEXT("Fog"), 81}, {TEXT("Cloud"), 82},
                {TEXT("Weather"), 83}, {TEXT("Gameplay"), 84}, {TEXT("Audio"), 85}, {TEXT("Waters"), 86},
                {TEXT("bLimitPrecipitationHeight"), 90}, {TEXT("MaxPrecipitationHeightCm"), 91},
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

    const TWeakObjectPtr<UProjectEditorWidget> WeakObjSelf(this);
    // Collect inactive/supported schema fields so users look them up and add them from the top bar
    // without cluttering the active field list with separate inactive cards.
    if (!OnlyKey.IsEmpty())
    {
        Keys.Reset();
        Keys.Add(OnlyKey);
    }

    const TSet<FString> RootRequiredKeys = (Depth == 0 && Current.IsValid())
        ? V3DProjectEditor::RequiredIdentityKeys(*Current)
        : TSet<FString>();

    auto IsInlineRootField = [](const FString& FieldKey) -> bool
    {
        return FieldKey == TEXT("Name") || FieldKey == TEXT("Version") || FieldKey == TEXT("AssetType");
    };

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

        // In project.json, hide missing AllowedModules when external modules (bAllowProjectAssets) are disabled.
        if (Depth == 0 && Key == TEXT("AllowedModules") && !Existing)
        {
            bool bAllowExternal = false;
            if (!Object->TryGetBoolField(TEXT("bAllowProjectAssets"), bAllowExternal) || !bAllowExternal)
            {
                continue;
            }
        }

        auto IsVector3JsonValue = [](const TSharedPtr<FJsonValue>& Val) -> bool
        {
            if (!Val.IsValid()) return false;
            if (Val->Type == EJson::Object)
            {
                const TSharedPtr<FJsonObject> Obj = Val->AsObject();
                return Obj.IsValid() && Obj->Values.Num() == 3
                    && Obj->HasTypedField<EJson::Number>(TEXT("X"))
                    && Obj->HasTypedField<EJson::Number>(TEXT("Y"))
                    && Obj->HasTypedField<EJson::Number>(TEXT("Z"));
            }
            if (Val->Type == EJson::Array)
            {
                const TArray<TSharedPtr<FJsonValue>>& Arr = Val->AsArray();
                return Arr.Num() == 3
                    && Arr[0].IsValid() && Arr[0]->Type == EJson::Number
                    && Arr[1].IsValid() && Arr[1]->Type == EJson::Number
                    && Arr[2].IsValid() && Arr[2]->Type == EJson::Number;
            }
            return false;
        };
        auto IsInlineScalarOrVector = [&IsVector3JsonValue](const TSharedPtr<FJsonValue>& Val) -> bool
        {
            if (!Val.IsValid()) return false;
            return Val->Type == EJson::Boolean || Val->Type == EJson::Number || Val->Type == EJson::String
                || IsVector3JsonValue(Val);
        };

        if (!Existing)
        {
            if (!Hint || !(*Hint).IsValid()) continue;
            const bool bOpenEditorAfterAdd = (bFieldListMode && Depth == 0 && !IsInlineRootField(Key) && !IsInlineScalarOrVector(*Hint));
            AddFieldNavigationRow(Box, Key, TEXT("Not set (click to add)"), [WeakObjSelf, Object, FieldDefaults, Key, bOpenEditorAfterAdd]()
            {
                UProjectEditorWidget* Self = WeakObjSelf.Get();
                if (!Self || Self->bBusy || !Object.IsValid() || !FieldDefaults.IsValid()) return;
                if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                if (!Object->HasField(Key))
                {
                    const auto* FoundDefault = FieldDefaults->Values.Find(*Key);
                    if (!FoundDefault || !(*FoundDefault).IsValid()) return;
                    Self->Remember();
                    Object->SetField(Key, FJsonValue::Duplicate(*FoundDefault));
                    Self->Changed();
                }
                if (bOpenEditorAfterAdd)
                {
                    Self->OpenFieldEditor(Key);
                }
            });
            continue;
        }

        const auto Value = *Existing;
        if (!Value.IsValid()) continue;

        if (bFieldListMode && Depth == 0 && !IsInlineRootField(Key) && !IsInlineScalarOrVector(Value))
        {
            FString Summary = SummarizeJsonFieldValue(Value);
            const bool bIncompatibleAllowedModules = (Key == TEXT("AllowedModules")
                && (!Object->HasTypedField<EJson::Boolean>(TEXT("bAllowProjectAssets"))
                    || !Object->GetBoolField(TEXT("bAllowProjectAssets"))));
            const bool bIncompatibleField = bIncompatibleAllowedModules
                || (FieldDefaults.IsValid() && !FieldDefaults->Values.IsEmpty()
                    && !FieldDefaults->HasField(Key) && !RootRequiredKeys.Contains(Key));
            if (bIncompatibleField)
            {
                Summary = TEXT("[Incompatible] ") + Summary;
            }
            AddFieldNavigationRow(Box, Key, Summary, [WeakObjSelf, Key]()
            {
                if (auto* Self = WeakObjSelf.Get())
                {
                    Self->OpenFieldEditor(Key);
                }
            });
            continue;
        }

        // Static world assets do not need inventory item icons.
        if (Depth == 0 && (Key == TEXT("IconPath") || Key == TEXT("ShowInItemList")))
        {
            FString ActiveModelType;
            if (Object->TryGetStringField(TEXT("ModelType"), ActiveModelType)
                && ActiveModelType.Equals(TEXT("Static"), ESearchCase::IgnoreCase))
            {
                continue;
            }
        }

        // For Waters, hide irrelevant geometry fields based on the selected Shape.
        if (Context == TEXT("Waters"))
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
            || Context == TEXT("WeatherProfiles")
            || Context == TEXT("clear") || Context == TEXT("rain") || Context == TEXT("snow")
            || PathPrefix.Contains(TEXT("WeatherProfiles/")));
        auto ResolveDisplayName = [&]() -> FString
        {
            if (Key == TEXT("bAllowProjectAssets")) return TEXT("Allow External V3D Modules (.v3dx)");
            if (Key == TEXT("RequiredModules")) return TEXT("Required V3D Modules (Dependency UUIDs)");
            if (Key == TEXT("AllowedModules")) return TEXT("Allowed External V3D Modules (UUIDs)");
            if (Key == TEXT("bAllowPlayerSwitching")) return TEXT("Allow Player Character Switching");
            if (Key == TEXT("WorldIcon")) return TEXT("World Icon (Image UUID)");
            if (Key == TEXT("DefaultPlayerCharacter")) return TEXT("Default Player Character (UUID)");
            if (Key == TEXT("IsPlayer")) return TEXT("Playable Character (Player)");
            if (Key == TEXT("bRequiresAim")) return TEXT("Requires Aim (Upper-Body Aim Rotation)");
            if (Key == TEXT("bBuildLumenCards")) return TEXT("Build Lumen Cards");
            if (Key == TEXT("bBuildNavMesh")) return TEXT("Build NavMesh");
            if (Key == TEXT("bLimitPrecipitationHeight")) return TEXT("Limit Precipitation Height");
            if (Key == TEXT("MaxPrecipitationHeightCm")) return TEXT("Max Precipitation Height (cm)");
            if (Depth == 0 && Key == TEXT("MaterialMode")) return TEXT("Global Material Mode");
            if (Depth == 0 && Key == TEXT("TwoSided")) return TEXT("Global Two-Sided");
            if (Key == TEXT("TwoSided")) return TEXT("Two-Sided");
            if (Key == TEXT("Tags")) return TEXT("Global Tags (#reserved or custom)");
            if (Key == TEXT("BlendShapes")) return TEXT("Blend Shapes");
    if (Key == TEXT("BlendShapeEvents")) return TEXT("Blend Shape Events");
            if (Key == TEXT("Materials")) return TEXT("Materials");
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
        const bool bIsVector3Value = IsVector3JsonValue(Value);
        const bool bIsContainerValue = (Value->Type == EJson::Object || Value->Type == EJson::Array) && !bIsVector3Value;
        auto ActionButtonsBox = SNew(SHorizontalBox);
        bool bHasActionButtons = false;
        const auto IsRequiredField = [&]() -> bool
        {
            if (Depth == 0)
            {
                return RootRequiredKeys.Contains(Key);
            }

            if (Context == TEXT("Colliders")
                && (Key == TEXT("Type") || Key == TEXT("DX") || Key == TEXT("DY") || Key == TEXT("DZ")
                    || Key == TEXT("Radius") || Key == TEXT("Height"))) return true;
            if (Context == TEXT("Lights") && (Key == TEXT("Type") || Key == TEXT("Unit"))) return true;
            if (Context == TEXT("Waters") && (Key == TEXT("Name") || Key == TEXT("Shape"))) return true;
            if ((Context == TEXT("EquipmentInteraction") || Context == TEXT("CharacterInteraction"))
                && Key == TEXT("schemaVersion")) return true;
            if ((Context == TEXT("RightGrip") || Context == TEXT("LeftGrip"))
                && (Key == TEXT("bEnabled") || Key == TEXT("Hand") || Key == TEXT("Role"))) return true;
            if (Key == TEXT("X") || Key == TEXT("Y") || Key == TEXT("Z")
                || Key == TEXT("Pitch") || Key == TEXT("Yaw") || Key == TEXT("Roll")
                || Key == TEXT("ScaleX") || Key == TEXT("ScaleY") || Key == TEXT("ScaleZ")) return true;
            return false;
        };

        if (Context == TEXT("MeshData") && Value->Type == EJson::Object)
        {
            bHasActionButtons = true;
            ActionButtonsBox->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
            [
                MakeEditorButton(TEXT("Preview"), [WeakObjSelf, Key]
                {
                    if (UProjectEditorWidget* Self = WeakObjSelf.Get())
                    {
                        Self->StartNodePreview(Key);
                    }
                }, FMargin(10.f, 6.f))
            ];
        }
        else if (Context == TEXT("Materials") && Value->Type == EJson::Object)
        {
            bHasActionButtons = true;
            ActionButtonsBox->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
            [
                MakeEditorButton(TEXT("Preview"), [WeakObjSelf, Key]
                {
                    if (UProjectEditorWidget* Self = WeakObjSelf.Get())
                    {
                        Self->StartMaterialPreview(Key);
                    }
                }, FMargin(10.f, 6.f))
            ];
        }

        if (!IsRequiredField())
        {
            bHasActionButtons = true;
            ActionButtonsBox->AddSlot().AutoWidth().VAlign(VAlign_Center)
            [
                MakeDangerButton(TEXT("Remove"), [WeakObjSelf, Object, Key, Context]
                {
                    auto* Self = WeakObjSelf.Get();
                    if (!Self) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    Self->Remember();
                    Object->RemoveField(Key);
                    if (Context == TEXT("PhysicalMaterials") && Self->Current.IsValid() && Self->Current->Json.IsValid())
                    {
                        FString CurrentDefault;
                        if (Self->Current->Json->TryGetStringField(TEXT("DefaultPhysicalMaterial"), CurrentDefault)
                            && CurrentDefault.Equals(Key, ESearchCase::IgnoreCase)
                            && !Key.Equals(TEXT("Default"), ESearchCase::IgnoreCase))
                        {
                            Self->Current->Json->SetStringField(TEXT("DefaultPhysicalMaterial"), TEXT(""));
                        }
                    }
                    Self->Changed();
                }, FMargin(10.f, 6.f))
            ];
        }

        if (!bIsContainerValue)
        {
            auto HeaderRow = SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
                [
                    SNew(STextBlock)
                    .TextStyle(&EditorTextStyle)
                    .ColorAndOpacity(FSlateColor(Palette.Text))
                    .Text(Text(FieldDisplayName))
                ];
            if (bHasActionButtons)
            {
                HeaderRow->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(6.f, 0.f, 0.f, 0.f)[ActionButtonsBox];
            }
            PairCardBody->AddSlot().AutoHeight().Padding(0, 0, 0, 6)[HeaderRow];
        }

        const FString SectionPath = PathPrefix.IsEmpty() ? Key : (PathPrefix + TEXT("/") + Key);

        if (bIsVector3Value)
        {
            const bool bIsArrayVec = (Value->Type == EJson::Array);
            const TCHAR* AxisKeys[3] = { TEXT("X"), TEXT("Y"), TEXT("Z") };
            double AxisVals[3] = { 0.0, 0.0, 0.0 };
            if (bIsArrayVec)
            {
                const TArray<TSharedPtr<FJsonValue>>& Arr = Value->AsArray();
                for (int32 C = 0; C < 3; ++C) AxisVals[C] = Arr[C]->AsNumber();
            }
            else
            {
                const TSharedPtr<FJsonObject> VecObj = Value->AsObject();
                for (int32 C = 0; C < 3; ++C) VecObj->TryGetNumberField(AxisKeys[C], AxisVals[C]);
            }

            TSharedRef<SHorizontalBox> VecRow = SNew(SHorizontalBox);
            for (int32 C = 0; C < 3; ++C)
            {
                const FString AxisLabel(AxisKeys[C]);
                const FString ValText = FString::SanitizeFloat(AxisVals[C]);
                VecRow->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(C == 0 ? 0.f : 8.f, 0.f, 4.f, 0.f)
                [
                    SNew(STextBlock)
                    .TextStyle(&EditorTextStyle)
                    .ColorAndOpacity(FSlateColor(Palette.Muted))
                    .Text(Text(AxisLabel))
                ];
                VecRow->AddSlot().FillWidth(1.f)
                [
                    SNew(SEditableTextBox)
                    .Style(&EditorInputStyle)
                    .Text(Text(ValText))
                    .OnTextCommitted_Lambda([WeakObjSelf, Object, Key, bIsArrayVec, C, AxisLabel](const FText& NewText, ETextCommit::Type CommitType)
                    {
                        if (CommitType == ETextCommit::OnCleared) return;
                        UProjectEditorWidget* Self = WeakObjSelf.Get();
                        if (!IsValid(Self) || Self->bBusy || Self->bRawDirty
                            || Self->bRebuildingForm || Self->bFormRefreshPending) return;
                        const FString Trimmed = NewText.ToString().TrimStartAndEnd();
                        double Parsed = 0.0;
                        if (!LexTryParseString(Parsed, *Trimmed) || !FMath::IsFinite(Parsed)) return;

                        if (bIsArrayVec)
                        {
                            const TArray<TSharedPtr<FJsonValue>>* ArrPtr = nullptr;
                            if (!Object->TryGetArrayField(Key, ArrPtr) || !ArrPtr || ArrPtr->Num() != 3) return;
                            if (FMath::IsNearlyEqual((*ArrPtr)[C]->AsNumber(), Parsed, 1e-6)) return;
                            Self->Remember();
                            TArray<TSharedPtr<FJsonValue>> Updated = *ArrPtr;
                            Updated[C] = MakeShared<FJsonValueNumber>(Parsed);
                            Object->SetArrayField(Key, Updated);
                            Self->Changed();
                        }
                        else
                        {
                            const TSharedPtr<FJsonObject>* ObjPtr = nullptr;
                            if (!Object->TryGetObjectField(Key, ObjPtr) || !ObjPtr || !ObjPtr->IsValid()) return;
                            double ExistingVal = 0.0;
                            if ((*ObjPtr)->TryGetNumberField(AxisLabel, ExistingVal)
                                && FMath::IsNearlyEqual(ExistingVal, Parsed, 1e-6)) return;
                            Self->Remember();
                            (*ObjPtr)->SetNumberField(AxisLabel, Parsed);
                            Self->Changed();
                        }
                    })
                ];
            }
            PairCardBody->AddSlot().AutoHeight()[VecRow];
        }
        else if (Value->Type == EJson::Object)
        {
            auto Nested = SNew(SVerticalBox);
            TSharedPtr<FJsonObject> HintObject;
            if (Context == TEXT("WeatherProfiles"))
            {
                // Always supply the full fog profile template so empty {} weather profiles show all editable fields.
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
            const TSharedPtr<FJsonObject> ChildObj = Value->AsObject();
            AddObject(ChildObj, HintObject, Nested, Depth + 1, Key, SectionPath);
            const int32 ActiveSubCount = ChildObj.IsValid() ? ChildObj->Values.Num() : 0;
            const bool bDefaultExpandObj = (Key == TEXT("MeshData") && ActiveSubCount > 0) || Context == TEXT("MeshData");
            const FString ObjBadge = FString::Printf(TEXT("%d %s"), ActiveSubCount, ActiveSubCount == 1 ? TEXT("field") : TEXT("fields"));
            PairCardBody->AddSlot().AutoHeight()
            [
                MakeCollapsibleSection(SectionPath, FieldDisplayName, ObjBadge, bDefaultExpandObj, Depth, Nested,
                    bHasActionButtons ? TSharedPtr<SWidget>(ActionButtonsBox) : nullptr)
            ];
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
                const auto RemoveItemButton = MakeDangerButton(*FString::Printf(TEXT("Remove [%d]"), I), [WeakObjSelf, Object, Key, I, SectionPath]
                {
                    auto* Self = WeakObjSelf.Get();
                    if (!Self || Self->bRawDirty) return;
                    const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
                    if (!Object->TryGetArrayField(Key, ExistingArr) || !ExistingArr) return;
                    Self->Remember(); TArray<TSharedPtr<FJsonValue>> Values = *ExistingArr;
                    const int32 OldCount = Values.Num();
                    if (Values.IsValidIndex(I))
                    {
                        Values.RemoveAt(I);
                        // Keep per-item expand states aligned after removing an index.
                        for (int32 ShiftIdx = I; ShiftIdx + 1 < OldCount; ++ShiftIdx)
                        {
                            const FString CurPath = FString::Printf(TEXT("%s[%d]"), *SectionPath, ShiftIdx);
                            const FString NextPath = FString::Printf(TEXT("%s[%d]"), *SectionPath, ShiftIdx + 1);
                            if (const bool* NextState = Self->ExpandedSectionStates.Find(NextPath))
                            {
                                Self->ExpandedSectionStates.Add(CurPath, *NextState);
                            }
                            else
                            {
                                Self->ExpandedSectionStates.Remove(CurPath);
                            }
                        }
                        Self->ExpandedSectionStates.Remove(FString::Printf(TEXT("%s[%d]"), *SectionPath, OldCount - 1));
                    }
                    Object->SetArrayField(Key, Values); Self->Changed();
                }, FMargin(10.f, 6.f));

                TSharedPtr<SWidget> ItemContent;
                if (Entry->Type == EJson::Object)
                {
                    const TSharedPtr<FJsonObject> EntryObj = Entry->AsObject();
                    const int32 ActiveEntryFields = EntryObj.IsValid() ? EntryObj->Values.Num() : 0;
                    const int32 EffectiveFieldCount = FMath::Max(
                        ActiveEntryFields,
                        SharedEntryTemplate.IsValid() ? SharedEntryTemplate->Values.Num() : 0);

                    if (EffectiveFieldCount > 1)
                    {
                        auto EntryFieldsBox = SNew(SVerticalBox);
                        AddObject(EntryObj, SharedEntryTemplate, EntryFieldsBox, Depth + 1, Key, ItemPath);
                        const FString ItemLabel = BuildArrayItemSummaryLabel(I, Key, EntryObj, ActiveEntryFields);
                        ItemContent = MakeCollapsibleSection(ItemPath, ItemLabel, FString(), false, Depth + 1, EntryFieldsBox, RemoveItemButton);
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
                        .BorderBackgroundColor(CardFillColor(Palette, bDarkMode, I, false, Depth + 1))
                        .Padding(FMargin(8.f, 6.f))
                        [
                            ItemContent.ToSharedRef()
                        ]
                    ]
                ];
            }
            if (Key == TEXT("Waters"))
            {
                const TCHAR* SyncLabel = TEXT("Sync ;WATER Nodes from 3D Files");
                auto AddTypedRegion = [WeakObjSelf, Object, Key, SectionPath](const TCHAR* ShapeName)
                {
                    auto* Self = WeakObjSelf.Get();
                    if (!Self) return;
                    if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                    const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
                    TArray<TSharedPtr<FJsonValue>> Values;
                    if (Object->TryGetArrayField(Key, ExistingArr) && ExistingArr) Values = *ExistingArr;
                    Self->Remember();
                    const int32 NewIndex = Values.Num();
                    TSharedPtr<FJsonObject> EntryObj = V3DProjectEditor::EntryTemplate(Key);
                    if (!EntryObj.IsValid()) EntryObj = MakeShared<FJsonObject>();
                    EntryObj->SetStringField(TEXT("Name"), FString::Printf(TEXT("WaterRegion_%d"), NewIndex + 1));
                    EntryObj->SetStringField(TEXT("Shape"), ShapeName);
                    Values.Add(MakeShared<FJsonValueObject>(EntryObj));
                    Object->SetArrayField(Key, Values);
                    Self->SetFormSectionExpanded(SectionPath, true);
                    Self->SetFormSectionExpanded(FString::Printf(TEXT("%s[%d]"), *SectionPath, NewIndex), true);
                    Self->Changed();
                };

                Nested->AddSlot().AutoHeight().Padding(0, 2, 0, 4)
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
                    [
                        MakeEditorButton(TEXT("+ Box Water"),
                            [AddTypedRegion]() { AddTypedRegion(TEXT("Box")); })
                    ]
                    + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
                    [
                        MakeEditorButton(TEXT("+ Sphere Water"),
                            [AddTypedRegion]() { AddTypedRegion(TEXT("Sphere")); })
                    ]
                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        MakeEditorButton(SyncLabel, [WeakObjSelf]
                        {
                            auto* Self = WeakObjSelf.Get();
                            if (!Self) return;
                            if (Self->bRawDirty) { Self->Message = TEXT("Apply JSON first."); return; }
                            Self->Remember();
                            Self->Message = V3DNodeDiscovery::SyncModelNodes(Self->Documents);
                            Self->Changed();
                        })
                    ]
                ];
            }
            Nested->AddSlot().AutoHeight().Padding(0, 2, 0, 0)[MakeEditorButton(TEXT("+ Append item"), [WeakObjSelf, Object, Key, SectionPath]
            {
                auto* Self = WeakObjSelf.Get();
                if (!Self || Self->bRawDirty) return;
                const TArray<TSharedPtr<FJsonValue>>* ExistingArr = nullptr;
                if (!Object->TryGetArrayField(Key, ExistingArr) || !ExistingArr) return;
                Self->Remember(); TArray<TSharedPtr<FJsonValue>> Values = *ExistingArr;
                const int32 NewIndex = Values.Num();
                if (Key == TEXT("Sounds") || Key == TEXT("WheelMeshNames")) Values.Add(MakeShared<FJsonValueString>(TEXT("")));
                else if (Key == TEXT("WheelHeightOffsets")) Values.Add(MakeShared<FJsonValueNumber>(0));
                else
                {
                    Values.Add(MakeShared<FJsonValueObject>(V3DProjectEditor::EntryTemplate(Key)));
                    // Auto-expand newly appended multi-field item for immediate editing.
                    Self->SetFormSectionExpanded(FString::Printf(TEXT("%s[%d]"), *SectionPath, NewIndex), true);
                }
                Self->SetFormSectionExpanded(SectionPath, true);
                Object->SetArrayField(Key, Values); Self->Changed();
            }, FMargin(11.f, 6.f))];
            const bool bDefaultExpandArr = (Key == TEXT("Waters")) && !Array.IsEmpty();
            const FString ArrBadge = FString::Printf(TEXT("%d %s"), Array.Num(), Array.Num() == 1 ? TEXT("item") : TEXT("items"));
            PairCardBody->AddSlot().AutoHeight()
            [
                MakeCollapsibleSection(SectionPath, FieldDisplayName, ArrBadge, bDefaultExpandArr, Depth, Nested,
                    bHasActionButtons ? TSharedPtr<SWidget>(ActionButtonsBox) : nullptr)
            ];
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
        else if (Key == TEXT("Shader") || Key == TEXT("MaterialMode") || Key == TEXT("TwoSided") || Key == TEXT("AssetType") || Key == TEXT("GameMode") || Key == TEXT("DefaultGameMode") || Key == TEXT("Preset") || Key == TEXT("WeatherPreset") || Key == TEXT("Match") || Key == TEXT("Operator") || Key == TEXT("Target") || Key == TEXT("WaterEnter") || Key == TEXT("WaterExit") || Key == TEXT("DefaultFootstep") || Key == TEXT("SoundList") || Key == TEXT("SoundEvent") || Key == TEXT("ModelType")
            || Key == TEXT("DynamicType") || Key == TEXT("ItemType") || Key == TEXT("VehicleType") || Key == TEXT("ProjectType")
            || Key == TEXT("WorldPermissionMode") || Key == TEXT("WorldAuthMethod")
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
            else if (Key == TEXT("SoundList"))
            {
                Names.Add(TEXT(""));
                TArray<FString> SoundLists;
                CollectSoundListNames(SoundLists);
                for (const FString& ListName : SoundLists) Names.AddUnique(ListName);
                if (!DisplayValue.IsEmpty()) Names.AddUnique(DisplayValue);
            }
            else if (Key == TEXT("WaterEnter") || Key == TEXT("WaterExit")
                || Key == TEXT("DefaultFootstep") || Key == TEXT("SoundEvent"))
            {
                Names.Add(TEXT(""));
                TArray<FString> SoundEvents;
                CollectSoundEventNames(SoundEvents);
                for (const FString& Ev : SoundEvents) Names.AddUnique(Ev);
                if (!DisplayValue.IsEmpty()) Names.AddUnique(DisplayValue);
            }
            else if (Key == TEXT("AssetType")) Names = {TEXT("Model"), TEXT("Sound"), TEXT("Image")};
            else if (Key == TEXT("ModelType")) Names = {TEXT("Static"), TEXT("Dynamic")};
            else if (Key == TEXT("DynamicType")) Names = {TEXT("Humanoid"), TEXT("Vehicle"), TEXT("Train"), TEXT("Prop"), TEXT("Creature"), TEXT("Item")};
            else if (Key == TEXT("ItemType")) Names = {TEXT("Weapon"), TEXT("Tool"), TEXT("Misc")};
            else if (Key == TEXT("VehicleType")) Names = {TEXT("Car"), TEXT("Train")};
            else if (Key == TEXT("ProjectType")) Names = {TEXT("World"), TEXT("Module")};
            else if (Key == TEXT("WorldPermissionMode")) Names = {TEXT("Open"), TEXT("ReadOnly"), TEXT("Protected")};
            else if (Key == TEXT("WorldAuthMethod")) Names = {TEXT("None"), TEXT("Password"), TEXT("KeyFile"), TEXT("Online")};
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
                    if (Key == TEXT("AssetType") && (*Item == TEXT("Sound") || *Item == TEXT("Image"))) Object->RemoveField(TEXT("ModelType"));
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

                        if (*Item == TEXT("Train"))
                        {
                            Object->RemoveField(TEXT("VehicleType"));
                            Object->RemoveField(TEXT("VehicleTuning"));
                        }
                        else if (*Item != TEXT("Vehicle"))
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
            else if (IsString && (Key == TEXT("DefaultPlayerCharacter") || Key == TEXT("WorldIcon")))
            {
                const bool bIsWorldIcon = (Key == TEXT("WorldIcon"));
                InputWidget->SetHintText(Text(bIsWorldIcon
                    ? TEXT("Image UUID (or search via Select Icon)")
                    : TEXT("Player UUID (or search via Select Player)")));
                TSharedRef<TWeakPtr<SMenuAnchor>> AnchorRef = MakeShared<TWeakPtr<SMenuAnchor>>();
                TSharedPtr<SMenuAnchor> PickerAnchor;
                SAssignNew(PickerAnchor, SMenuAnchor)
                .Placement(MenuPlacement_BelowRightAnchor)
                .OnGetMenuContent_Lambda([WeakInputSelf, AnchorRef, Object, Key, bIsWorldIcon]() -> TSharedRef<SWidget>
                {
                    UProjectEditorWidget* Self = WeakInputSelf.Get();
                    if (!IsValid(Self))
                    {
                        return SNullWidget::NullWidget;
                    }
                    TSharedRef<TArray<TPair<FString, FString>>> AllEntries = MakeShared<TArray<TPair<FString, FString>>>();
                    if (bIsWorldIcon)
                    {
                        Self->CollectProjectImages(*AllEntries);
                    }
                    else
                    {
                        Self->CollectPlayableCharacters(*AllEntries);
                    }

                    TSharedRef<SVerticalBox> MenuList = SNew(SVerticalBox);
                    auto ApplyChoice = [WeakInputSelf, AnchorRef, Object, Key](const FString& ChosenValue)
                    {
                        if (TSharedPtr<SMenuAnchor> Anchor = AnchorRef->Pin())
                        {
                            Anchor->SetIsOpen(false);
                        }
                        UProjectEditorWidget* TargetSelf = WeakInputSelf.Get();
                        if (!IsValid(TargetSelf) || TargetSelf->bBusy || TargetSelf->bRawDirty
                            || TargetSelf->bRebuildingForm || TargetSelf->bFormRefreshPending)
                        {
                            if (IsValid(TargetSelf) && TargetSelf->bRawDirty)
                            {
                                TargetSelf->Message = TEXT("Apply pending JSON before editing fields.");
                            }
                            return;
                        }
                        FString ExistingStr;
                        if (Object->TryGetStringField(Key, ExistingStr) && ExistingStr == ChosenValue)
                        {
                            return;
                        }
                        TargetSelf->Remember();
                        Object->SetStringField(Key, ChosenValue);
                        TargetSelf->Changed();
                    };

                    auto RebuildFilteredList = [WeakInputSelf, AllEntries, MenuList, ApplyChoice, bIsWorldIcon](const FString& Query)
                    {
                        MenuList->ClearChildren();
                        UProjectEditorWidget* TargetSelf = WeakInputSelf.Get();
                        if (!IsValid(TargetSelf))
                        {
                            return;
                        }

                        const FString Trimmed = Query.TrimStartAndEnd();
                        MenuList->AddSlot().AutoHeight().Padding(0, 0, 0, 4)
                        [
                            TargetSelf->MakeEditorButton(
                                bIsWorldIcon ? TEXT("None (Clear World Icon)") : TEXT("Default Character (Empty)"),
                                [ApplyChoice]() { ApplyChoice(FString()); },
                                FMargin(10.f, 5.f))
                        ];

                        int32 Shown = 0;
                        for (const TPair<FString, FString>& Entry : *AllEntries)
                        {
                            if (!Trimmed.IsEmpty()
                                && !Entry.Key.Contains(Trimmed, ESearchCase::IgnoreCase)
                                && !Entry.Value.Contains(Trimmed, ESearchCase::IgnoreCase))
                            {
                                continue;
                            }
                            const FString ChoiceValue = Entry.Value;
                            MenuList->AddSlot().AutoHeight().Padding(0, 0, 0, 3)
                            [
                                TargetSelf->MakeEditorButton(*Entry.Key, [ApplyChoice, ChoiceValue]()
                                {
                                    ApplyChoice(ChoiceValue);
                                }, FMargin(10.f, 5.f))
                            ];
                            ++Shown;
                        }

                        if (Shown == 0)
                        {
                            const FString EmptyMsg = AllEntries->IsEmpty()
                                ? (bIsWorldIcon
                                    ? TEXT("No image assets found in resources/.")
                                    : TEXT("No playable characters (IsPlayer=true) in project."))
                                : TEXT("No matching Name or UUID.");
                            MenuList->AddSlot().AutoHeight().Padding(6.f, 4.f)
                            [
                                SNew(STextBlock)
                                .TextStyle(&TargetSelf->EditorTextStyle)
                                .ColorAndOpacity(FSlateColor(TargetSelf->CachedPalette.Muted))
                                .Text(Text(EmptyMsg))
                            ];
                        }
                    };

                    RebuildFilteredList(FString());

                    return SNew(SBorder)
                        .BorderImage(&Self->EditorCardOuterBrush)
                        .BorderBackgroundColor(CardBorderColor(Self->bDarkMode, true))
                        .Padding(1.f)
                        [
                            SNew(SBorder)
                            .BorderImage(&Self->EditorCardInnerBrush)
                            .BorderBackgroundColor(Self->CachedPalette.Panel)
                            .Padding(6.f)
                            [
                                SNew(SBox)
                                .MinDesiredWidth(280.f)
                                .MaxDesiredHeight(280.f)
                                [
                                    SNew(SVerticalBox)
                                    + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
                                    [
                                        SNew(SEditableTextBox)
                                        .Style(&Self->EditorInputStyle)
                                        .HintText(Text(TEXT("Search by Name or UUID...")))
                                        .OnTextChanged_Lambda([RebuildFilteredList](const FText& NewText)
                                        {
                                            RebuildFilteredList(NewText.ToString());
                                        })
                                    ]
                                    + SVerticalBox::Slot().FillHeight(1.f)
                                    [
                                        SNew(SScrollBox)
                                        + SScrollBox::Slot()[MenuList]
                                    ]
                                ]
                            ]
                        ];
                })
                [
                    MakeEditorButton(bIsWorldIcon ? TEXT("Select Icon ▾") : TEXT("Select Player ▾"), [AnchorRef]()
                    {
                        if (TSharedPtr<SMenuAnchor> Anchor = AnchorRef->Pin())
                        {
                            Anchor->SetIsOpen(!Anchor->IsOpen());
                        }
                    }, FMargin(10.f, 6.f))
                ];
                *AnchorRef = PickerAnchor;

                PairCardBody->AddSlot().AutoHeight()
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)[InputWidget]
                    + SHorizontalBox::Slot().AutoWidth()[PickerAnchor.ToSharedRef()]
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
                .BorderBackgroundColor(CardFillColor(Palette, bDarkMode, RowIndex, false, Depth))
                .Padding(FMargin(10.f, 8.f))
                [
                    PairCardBody
                ]
            ]
        ];
        ++RowIndex;
    }

    if (Context == TEXT("Colliders")) return;
    if (Depth == 0 && Current.IsValid() && Current->Path.EndsWith(TEXT("configs/physmats.json"), ESearchCase::IgnoreCase)) return;

    // Context-aware smart pickers (PhysicalMaterials, FootstepMappings, WeatherOverrides) so users select from
    // project 3D files/materials/physical materials/weather presets instead of typing custom keys manually.
    if (Context == TEXT("PhysicalMaterials"))
    {
        // Adding PhysicalMaterials is handled by the dedicated top AddPhysicalMaterialsSection card
        // in configs/physmats.json; material-to-physical mapping lives in each model JSON.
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

        auto ListOptions = MakeShared<TArray<TSharedPtr<FString>>>();
        ListOptions->Add(MakeShared<FString>(TEXT("")));
        TArray<FString> AllSoundLists;
        CollectSoundListNames(AllSoundLists);
        for (const FString& ListName : AllSoundLists)
        {
            ListOptions->Add(MakeShared<FString>(ListName));
        }
        auto SelectedSoundList = MakeShared<FString>(FString());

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
                        { return SelectedPhys->IsEmpty() ? Text(TEXT("(Define PhysicalMaterials in configs/physmats.json first)")) : Text(*SelectedPhys); })]
                    ]
                    + SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)
                    [
                        SNew(SComboBox<TSharedPtr<FString>>)
                        .ComboBoxStyle(&EditorComboStyle).ItemStyle(&EditorRowStyle)
                        .OptionsSource(&ListOptions.Get())
                        .OnGenerateWidget_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this), ListOptions](TSharedPtr<FString> Item)
                        {
                            const auto* Self = WeakThis.Get();
                            const FString Label = (Item.IsValid() && !Item->IsEmpty()) ? *Item : TEXT("(No SoundList — use Sounds[])");
                            return Self ? SNew(STextBlock).TextStyle(&Self->EditorTextStyle).Text(Text(Label)) : SNew(STextBlock);
                        })
                        .OnSelectionChanged_Lambda([SelectedSoundList](TSharedPtr<FString> Item, ESelectInfo::Type)
                        { if (Item.IsValid()) *SelectedSoundList = *Item; })
                        [SNew(STextBlock).TextStyle(&EditorTextStyle).Text_Lambda([SelectedSoundList]
                        { return SelectedSoundList->IsEmpty() ? Text(TEXT("(Select SoundList — optional)")) : Text(*SelectedSoundList); })]
                    ]
                    + SHorizontalBox::Slot().AutoWidth()[MakeEditorButton(TEXT("+ Add Footstep"), [WeakObjSelf, Object, SelectedPhys, SelectedSoundList]
                    {
                        auto* Self = WeakObjSelf.Get();
                        if (!Self) return;
                        if (SelectedPhys->IsEmpty() || Object->HasField(*SelectedPhys) || Self->bRawDirty)
                        { Self->Message = TEXT("Select an available PhysicalMaterial first; Apply JSON first."); return; }
                        Self->Remember();
                        TSharedPtr<FJsonObject> Entry = V3DProjectEditor::EntryTemplate(TEXT("FootstepMappings"));
                        if (!Entry.IsValid()) Entry = MakeShared<FJsonObject>();
                        if (!SelectedSoundList->IsEmpty())
                        {
                            Entry->SetStringField(TEXT("SoundList"), *SelectedSoundList);
                            Entry->RemoveField(TEXT("Sounds"));
                        }
                        Object->SetObjectField(*SelectedPhys, Entry);
                        Self->Changed();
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
                    + SHorizontalBox::Slot().AutoWidth()[MakeEditorButton(TEXT("+ Add Weather Sound"), [WeakObjSelf, Object, SelectedEnv, CustomEnvBox]
                    {
                        auto* Self = WeakObjSelf.Get();
                        if (!Self) return;
                        const FString Key = (*SelectedEnv == TEXT("Custom..."))
                            ? CustomEnvBox->GetText().ToString().TrimStartAndEnd()
                            : *SelectedEnv;
                        if (Key.IsEmpty() || Object->HasField(Key) || Self->bRawDirty)
                        { Self->Message = TEXT("Choose Rain, Snow, or enter a new custom environment name."); return; }
                        Self->Remember();
                        TSharedPtr<FJsonObject> Entry = V3DProjectEditor::EntryTemplate(TEXT("FootstepMappings"));
                        if (!Entry.IsValid()) Entry = MakeShared<FJsonObject>();
                        Entry->RemoveField(TEXT("WeatherOverrides"));
                        Object->SetObjectField(Key, Entry);
                        Self->Changed();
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
    auto NewKey = SNew(SEditableTextBox).Style(&EditorInputStyle).HintText(Text(TEXT("New custom field name")));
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
                + SHorizontalBox::Slot().AutoWidth()[MakeEditorButton(TEXT("Add Custom Field"), [WeakObjSelf, Object, NewKey, NewType, Context]
                {
                    auto* Self = WeakObjSelf.Get();
                    if (!Self) return;
                    const FString Key = NewKey->GetText().ToString().TrimStartAndEnd();
                    if (Key.IsEmpty() || Object->HasField(Key) || Self->bRawDirty) { Self->Message = TEXT("Use a new non-empty key; Apply JSON first."); return; }
                    Self->Remember();
                    const auto EntryDefaults = V3DProjectEditor::EntryTemplate(Context);
                    if (EntryDefaults.IsValid() && !EntryDefaults->Values.IsEmpty()) Object->SetObjectField(Key, EntryDefaults);
                    else if (*NewType == TEXT("Number")) Object->SetNumberField(Key, 0);
                    else if (*NewType == TEXT("Boolean")) Object->SetBoolField(Key, false);
                    else if (*NewType == TEXT("Object")) Object->SetObjectField(Key, MakeShared<FJsonObject>());
                    else if (*NewType == TEXT("Array")) Object->SetArrayField(Key, TArray<TSharedPtr<FJsonValue>>());
                    else Object->SetStringField(Key, TEXT(""));
                    Self->Changed();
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
        Copy.bIsLuaScript = Doc->bIsLuaScript; Copy.bDirty = true; Copy.bNewFile = Doc->bNewFile;
        Copy.Json = Doc->bIsLuaScript ? nullptr : V3DProjectEditor::CloneObject(Doc->Json);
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
    if (bConfirmDelete) bConfirmDelete = false;
    else if (bShowRenameLuaModal) { bShowRenameLuaModal = false; PendingRenameLuaDoc.Reset(); }
    else if (bShowNewFolderModal) bShowNewFolderModal = false;
    else if (bShowFileBrowser) CloseFileBrowser();
    else if (bConfirmBack) bConfirmBack = false;
    else if (!ActiveFieldKey.IsEmpty()) NavigateBackFromFieldEditor();
    else RequestBack();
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
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().DismissAllMenus();
    }
    if (FormScrollRestoreHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(FormScrollRestoreHandle);
        FormScrollRestoreHandle.Reset();
    }
    ++RequestGeneration;
    ++LuaAutocompleteGen;
    LuaGlbMeshLoading.Empty();
    LuaGlbMeshCache.Empty();
    LuaProjectGlbPaths.Empty();
    ExpandedSectionStates.Empty();
    ActiveFormSectionPaths.Empty();
    FormSectionWidgets.Empty();
    ActiveFieldKey.Reset();
    ActiveFieldDocumentPath.Reset();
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
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().DismissAllMenus();
    }
    if (FormScrollRestoreHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(FormScrollRestoreHandle);
        FormScrollRestoreHandle.Reset();
    }
    Super::ReleaseSlateResources(bReleaseChildren);
    bFormRefreshPending = false;
    List.Reset();
    NewFolderNameInput.Reset();
    RenameLuaNameInput.Reset();
    PendingRenameLuaDoc.Reset();
    bShowRenameLuaModal = false;
    ExplorerRowCache.Reset();
    FolderExpandAlpha.Reset();
    bExplorerAnimating = false; ClearImagePreview(); FormScrollBox.Reset(); Form.Reset(); Raw.Reset(); Preview.Reset(); JsonHighlighter.Reset(); LuaHighlighter.Reset(); LuaEditorBox.Reset(); LuaAutocompleteBox.Reset(); BrowserPathBox.Reset(); BrowserFilterBox.Reset(); BrowserListView.Reset(); NodeSearchResultsBox.Reset();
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
    FocusedPreviewMaterial.Reset();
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

void UProjectEditorWidget::StartMaterialPreview(const FString& MaterialName)
{
    if (bBusy || !Current || !ApplyRaw()) return;
    if (Current->SourcePath.IsEmpty() || FPaths::GetExtension(Current->SourcePath).Equals(TEXT("wav"), ESearchCase::IgnoreCase))
    { Message = TEXT("Select a model resource for material preview."); return; }

    const FString CleanMat = MaterialName.TrimStartAndEnd();
    if (CleanMat.IsEmpty()) return;

    // Ensure ImageWrapper module is loaded on the game thread before spawning the worker.
    FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));

    if (PreviewBuilder)
    {
        PreviewBuilder->OnFinished.RemoveAll(this);
        PreviewBuilder->Cancel();
        PreviewBuilder = nullptr;
    }

    V3DMaterialPreview::FEditorOverrides Overrides;
    if (Current->Json.IsValid())
    {
        Current->Json->TryGetStringField(TEXT("MaterialMode"), Overrides.MaterialMode);
        Current->Json->TryGetStringField(TEXT("TwoSided"), Overrides.TwoSided);
        const TSharedPtr<FJsonObject>* MatsMap = nullptr;
        if (Current->Json->TryGetObjectField(TEXT("Materials"), MatsMap) && MatsMap && MatsMap->IsValid())
        {
            const TSharedPtr<FJsonObject>* MatObj = nullptr;
            if ((*MatsMap)->TryGetObjectField(CleanMat, MatObj) && MatObj && MatObj->IsValid())
            {
                FString PerMode, PerTwoSided;
                if ((*MatObj)->TryGetStringField(TEXT("MaterialMode"), PerMode)
                    && !PerMode.IsEmpty() && !PerMode.Equals(TEXT("Auto"), ESearchCase::IgnoreCase))
                {
                    Overrides.MaterialMode = PerMode;
                }
                if ((*MatObj)->TryGetStringField(TEXT("TwoSided"), PerTwoSided)
                    && !PerTwoSided.IsEmpty() && !PerTwoSided.Equals(TEXT("Auto"), ESearchCase::IgnoreCase))
                {
                    Overrides.TwoSided = PerTwoSided;
                }
                (*MatObj)->TryGetStringField(TEXT("PhysicalMaterial"), Overrides.PhysicalMaterial);
            }
        }
        if (Overrides.PhysicalMaterial.IsEmpty())
        {
            Overrides.PhysicalMaterial = V3DMaterialDiscovery::FindMappedSurface(Current->Json, CleanMat);
        }
    }

    bPreviewAfterNodeScan = false;
    const uint64 Gen = ++NodePreviewGeneration;
    bNodePreviewLoading = true;
    FocusedPreviewNode.Reset();
    FocusedPreviewMaterial = CleanMat;
    PreviewDocument = Current->Path;
    const FString SourcePath = Current->SourcePath;
    const FString DocPath = Current->Path;
    Message = FString::Printf(TEXT("Rendering material preview for '%s'..."), *CleanMat);
    RebuildNodeSearchResults();

    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakSelf, Gen, SourcePath, DocPath, CleanMat, Overrides]()
        {
            SV3DModelPreview::FMaterialPreviewData PreviewData;
            FString Error;
            const bool bOk = V3DMaterialPreview::ExtractMaterialPreview(SourcePath, CleanMat, Overrides, PreviewData, Error);

            FSafeFileIO::DispatchTrackedGameThread(
                [WeakSelf, Gen, DocPath, CleanMat, bOk, PreviewData = MoveTemp(PreviewData), Error = MoveTemp(Error)]() mutable
                {
                    UProjectEditorWidget* Self = WeakSelf.Get();
                    if (!Self || Gen != Self->NodePreviewGeneration) return;
                    Self->bNodePreviewLoading = false;
                    if (!Self->Current || Self->Current->Path != DocPath || !Self->Preview.IsValid()) return;

                    if (bOk)
                    {
                        Self->Preview->SetMaterialPreview(PreviewData);
                        Self->Message = FString::Printf(
                            TEXT("Material preview ready: '%s' (%s, Two-Sided: %s, Metallic: %.2f, Roughness: %.2f)."),
                            *CleanMat,
                            *PreviewData.AlphaMode,
                            PreviewData.bDoubleSided ? TEXT("On") : TEXT("Off"),
                            PreviewData.MetallicFactor,
                            PreviewData.RoughnessFactor);
                    }
                    else
                    {
                        Self->FocusedPreviewMaterial.Reset();
                        Self->Message = Error;
                    }
                });
        });

    if (!bQueued)
    {
        bNodePreviewLoading = false;
        FocusedPreviewMaterial.Reset();
        Message = TEXT("Preview worker queue is unavailable.");
    }
}

void UProjectEditorWidget::StartPreview()
{
    if (bBusy || !Current || !ApplyRaw()) return;
    if (auto* M = UGameManagerSubSystem::GetSubSystem(this); M && M->IsProjectBuildInProgress()) return;
    if (PreviewBuilder) { Message = TEXT("A model preview is already loading."); return; }
    if (!Current->SourcePath.IsEmpty() && V3DSimulatorAssetTypes::IsImageExtension(Current->SourcePath))
    {
        UpdateImagePreviewForCurrentDocument();
        Message = bShowingImagePreview ? FString::Printf(TEXT("Image preview: %s"), *PreviewImageInfoText) : TEXT("Failed to decode image preview.");
        return;
    }
    if (Current->SourcePath.IsEmpty() || FPaths::GetExtension(Current->SourcePath).Equals(TEXT("wav"), ESearchCase::IgnoreCase))
    { Message = TEXT("Select a model or image resource for preview."); return; }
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
        SyncBlendShapesToPreview();
        Preview->SetOverlaysFromJson(Current->Json);
        if (ActiveFieldKey == TEXT("BlendShapes") || ActiveFieldKey == TEXT("BlendShapeEvents"))
        {
            RefreshForm();
        }
        const int32 AnimCount = Preview->GetAnimationCount();
        Message = AnimCount > 0
            ? FString::Printf(TEXT("Live preview ready with %d animation(s) playing (%s). Use Play/Pause/Prev/Next below preview."),
                AnimCount, *Preview->GetActiveAnimationName())
            : TEXT("Live preview ready (wireframe + Collider/Light/Transform/Hand overlays). LMB: Orbit, RMB: Pan, Wheel: Zoom.");
    }
    else if (!bSuccess && IsValid(Builder)) Message = Builder->GetError();
    PreviewBuilder = nullptr;
}


void UProjectEditorWidget::CreateNewLuaScript(const FString& PreferredRelPath)
{
    if (bBusy || Project.IsEmpty() || !ApplyRaw()) return;
    const FString Root = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project));
    FString RelPath = PreferredRelPath;
    RelPath.ReplaceInline(TEXT("\\"), TEXT("/"));
    RelPath.RemoveFromStart(TEXT("/"));

    // Enforce scripts/-only policy for all Lua files (supports subfolders inside scripts/).
    if (RelPath.IsEmpty())
    {
        FString TargetScriptsDir = TEXT("scripts");
        if (SelectedFolderKey.Equals(TEXT("scripts"), ESearchCase::IgnoreCase)
            || SelectedFolderKey.StartsWith(TEXT("scripts/"), ESearchCase::IgnoreCase))
        {
            TargetScriptsDir = SelectedFolderKey;
        }
        RelPath = TargetScriptsDir + TEXT("/untitled.lua");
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
            RelPath = FString::Printf(TEXT("%s/untitled_%d.lua"), *TargetScriptsDir, Suffix++);
        }
    }
    else
    {
        if (!RelPath.StartsWith(TEXT("scripts/"), ESearchCase::IgnoreCase))
        {
            RelPath = TEXT("scripts/") + FPaths::GetCleanFilename(RelPath);
        }
        if (!RelPath.EndsWith(TEXT(".lua"), ESearchCase::IgnoreCase))
        {
            RelPath += TEXT(".lua");
        }
    }

    const FString FullPath = FSafeFileIO::NormalizeFilePath(FPaths::Combine(Root, RelPath));
    if (!V3DProjectEditor::IsInsideScriptsDirectory(Project, FullPath))
    {
        Message = TEXT("Lua scripts can only be added inside the scripts/ folder.");
        return;
    }

    ExpandedFolders.Add(TEXT("scripts"));

    for (const auto& Doc : Documents)
    {
        if (Doc && Doc->Path.Equals(FullPath, ESearchCase::IgnoreCase))
        {
            InvalidatePreview();
            Current = Doc;
            bRawDirty = false;
            RefreshFiles();
            RefreshForm();
            SelectCurrentDocumentInExplorer();
            Message = TEXT("Opened Lua script: ") + Doc->Label;
            return;
        }
    }

    auto NewDoc = MakeShared<FV3DEditorDocument>();
    NewDoc->Path = FullPath;
    NewDoc->Label = RelPath;
    NewDoc->bIsLuaScript = true;
    NewDoc->bNewFile = true;
    NewDoc->bDirty = true;
    NewDoc->TextContent.Reset();
    Documents.Add(NewDoc);

    InvalidatePreview();
    Current = NewDoc;
    bRawDirty = false;
    RefreshFiles();
    RefreshForm();
    SelectCurrentDocumentInExplorer();
    Message = TEXT("Created new Lua 5.5 script: ") + NewDoc->Label + TEXT(" (press Save to write to disk).");
}

void UProjectEditorWidget::OpenRenameLuaModal(const TSharedPtr<FV3DEditorDocument>& Doc)
{
    if (bBusy || Project.IsEmpty() || !Doc.IsValid() || !Doc->bIsLuaScript) return;
    PendingRenameLuaDoc = Doc;
    bShowRenameLuaModal = true;
    if (RenameLuaNameInput.IsValid())
    {
        const FString CurrentFileName = FPaths::GetCleanFilename(Doc->Path);
        RenameLuaNameInput->SetText(V3DEditorUI::Text(CurrentFileName));
        if (FSlateApplication::IsInitialized())
        {
            FSlateApplication::Get().SetKeyboardFocus(RenameLuaNameInput);
        }
    }
}

void UProjectEditorWidget::ConfirmRenameLuaScript()
{
    if (!bShowRenameLuaModal || Project.IsEmpty() || !PendingRenameLuaDoc.IsValid() || !PendingRenameLuaDoc->bIsLuaScript)
    {
        bShowRenameLuaModal = false;
        PendingRenameLuaDoc.Reset();
        return;
    }

    const TSharedPtr<FV3DEditorDocument> TargetDoc = PendingRenameLuaDoc;
    FString RawName = RenameLuaNameInput.IsValid() ? RenameLuaNameInput->GetText().ToString() : FString();
    RawName.TrimStartAndEndInline();

    if (RawName.IsEmpty())
    {
        Message = TEXT("Lua script filename cannot be empty.");
        return;
    }
    if (RawName.Contains(TEXT("/")) || RawName.Contains(TEXT("\\")) || RawName.Contains(TEXT("..")))
    {
        Message = TEXT("Enter a filename only without folder separators or '..'.");
        return;
    }
    for (int32 I = 0; I < RawName.Len(); ++I)
    {
        const TCHAR C = RawName[I];
        if (C < 32 || C == TEXT(':') || C == TEXT('*') || C == TEXT('?')
            || C == TEXT('"') || C == TEXT('<') || C == TEXT('>') || C == TEXT('|'))
        {
            Message = TEXT("Lua script filename contains invalid characters.");
            return;
        }
    }

    FString BaseName = RawName;
    if (BaseName.EndsWith(TEXT(".lua"), ESearchCase::IgnoreCase))
    {
        BaseName.LeftChopInline(4, EAllowShrinking::No);
    }
    BaseName.TrimStartAndEndInline();
    while (BaseName.EndsWith(TEXT(".")))
    {
        BaseName.LeftChopInline(1, EAllowShrinking::No);
    }
    if (BaseName.IsEmpty())
    {
        Message = TEXT("Lua script filename must have a valid name before '.lua'.");
        return;
    }

    // Reject Windows reserved device filenames.
    const FString UpperBase = BaseName.ToUpper();
    if (UpperBase == TEXT("CON") || UpperBase == TEXT("PRN") || UpperBase == TEXT("AUX") || UpperBase == TEXT("NUL")
        || (UpperBase.Len() == 4 && (UpperBase.StartsWith(TEXT("COM")) || UpperBase.StartsWith(TEXT("LPT")))
            && UpperBase[3] >= TEXT('1') && UpperBase[3] <= TEXT('9')))
    {
        Message = TEXT("Lua script filename uses a reserved system name.");
        return;
    }

    const FString FinalFileName = BaseName + TEXT(".lua");
    const FString Root = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project));
    const FString OldFullPath = FSafeFileIO::NormalizeFilePath(TargetDoc->Path);
    const FString ParentDir = FSafeFileIO::NormalizeFilePath(FPaths::GetPath(OldFullPath));
    const FString NewFullPath = FSafeFileIO::NormalizeFilePath(FPaths::Combine(ParentDir, FinalFileName));

    if (!V3DProjectEditor::IsInsideScriptsDirectory(Project, NewFullPath))
    {
        Message = TEXT("Lua scripts must stay inside the scripts/ directory.");
        return;
    }

    if (NewFullPath.Equals(OldFullPath, ESearchCase::CaseSensitive))
    {
        bShowRenameLuaModal = false;
        PendingRenameLuaDoc.Reset();
        Message = TEXT("Lua script name unchanged.");
        return;
    }

    // Collision check against other loaded documents and on-disk files (allow case-only self-rename).
    const bool bCaseOnlySelfRename = NewFullPath.Equals(OldFullPath, ESearchCase::IgnoreCase);
    for (const auto& Doc : Documents)
    {
        if (Doc.IsValid() && Doc != TargetDoc && Doc->Path.Equals(NewFullPath, ESearchCase::IgnoreCase))
        {
            Message = TEXT("A Lua script with that name already exists: ") + FinalFileName;
            return;
        }
    }

    IFileManager& Files = IFileManager::Get();
    if (!bCaseOnlySelfRename && Files.FileExists(*NewFullPath))
    {
        Message = TEXT("A file with that name already exists on disk: ") + FinalFileName;
        return;
    }

    if (Files.FileExists(*OldFullPath))
    {
        bool bMoved = false;
        if (bCaseOnlySelfRename)
        {
            // Two-step rename guarantees case-only renames succeed on case-insensitive filesystems.
            const FString TempPath = OldFullPath + FString::Printf(TEXT(".rename_%u.tmp"), FPlatformProcess::GetCurrentProcessId());
            if (Files.Move(*TempPath, *OldFullPath, false, true, false, true))
            {
                if (Files.Move(*NewFullPath, *TempPath, false, true, false, true))
                {
                    bMoved = true;
                }
                else
                {
                    Files.Move(*OldFullPath, *TempPath, false, true, false, true);
                }
            }
        }
        else
        {
            bMoved = Files.Move(*NewFullPath, *OldFullPath, false, true, false, true);
        }
        if (!bMoved)
        {
            Message = TEXT("Failed to rename Lua script on disk: ") + TargetDoc->Label;
            return;
        }
    }

    FString NewRelPath = NewFullPath;
    FPaths::MakePathRelativeTo(NewRelPath, *(Root / TEXT("")));
    NewRelPath.ReplaceInline(TEXT("\\"), TEXT("/"));
    NewRelPath.RemoveFromStart(TEXT("/"));

    const FString OldLabel = TargetDoc->Label;
    TargetDoc->Path = NewFullPath;
    TargetDoc->Label = NewRelPath;

    bShowRenameLuaModal = false;
    PendingRenameLuaDoc.Reset();

    RefreshFiles();
    SelectCurrentDocumentInExplorer();
    if (Current == TargetDoc)
    {
        CompileCurrentLuaScript(false);
    }
    Message = FString::Printf(TEXT("Renamed Lua script: %s -> %s"), *OldLabel, *NewRelPath);
}

bool UProjectEditorWidget::CompileCurrentLuaScript(bool bShowSuccessMessage)
{
    if (!Current || !Current->bIsLuaScript) return false;

    TArray<uint8> Encoded;
    FString Err;
    if (!FV3DLuaCompiler::CompileSourceToV3DBinary(Current->TextContent, Current->Label, Encoded, Err, false))
    {
        LuaCompileSummary = FString::Printf(TEXT("Lua 5.5 compile error: %s"), *Err);
        Message = LuaCompileSummary;
        return false;
    }

    LuaCompileSummary = FString::Printf(
        TEXT("Lua 5.5 %s | %d bytes (.luac V3D binary ready)"),
        FV3DLuaCompiler::IsLuaAvailable() ? TEXT("OK") : TEXT("Unavailable (place Lua 5.5 headers in V3DRuntime/Public/Format/lua/ and C sources in V3DRuntime/Private/Format/lua/)"),
        Encoded.Num());
    if (bShowSuccessMessage)
    {
        Message = LuaCompileSummary;
    }
    return true;
}

void UProjectEditorWidget::RefreshLuaProjectGlbIndex()
{
    LuaProjectGlbPaths.Reset();
    for (const auto& Doc : Documents)
    {
        if (!Doc || Doc->SourcePath.IsEmpty() || !V3DSourceModelImport::IsModelSource(Doc->SourcePath)) continue;
        const FString GlbName = FPaths::GetBaseFilename(Doc->SourcePath);
        if (!GlbName.IsEmpty())
        {
            LuaProjectGlbPaths.Add(GlbName, Doc->SourcePath);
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
                if (!GlbName.IsEmpty() && !LuaProjectGlbPaths.Contains(GlbName))
                {
                    LuaProjectGlbPaths.Add(GlbName, FSafeFileIO::NormalizeFilePath(Path));
                }
            }
        }
    }
}

void UProjectEditorWidget::EnsureLuaGlbMeshesLoaded(const FString& GlbName)
{
    const FString Key = GlbName.TrimStartAndEnd().ToLower();
    if (Key.IsEmpty() || LuaGlbMeshCache.Contains(Key) || LuaGlbMeshLoading.Contains(Key)) return;

    FString SourcePath;
    for (const TPair<FString, FString>& Pair : LuaProjectGlbPaths)
    {
        if (Pair.Key.Equals(GlbName, ESearchCase::IgnoreCase))
        {
            SourcePath = Pair.Value;
            break;
        }
    }
    if (SourcePath.IsEmpty()) return;

    LuaGlbMeshLoading.Add(Key);
    const uint64 Gen = LuaAutocompleteGen;
    const TWeakObjectPtr<UProjectEditorWidget> Weak(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker([Weak, Gen, Key, SourcePath]()
    {
        TArray<FString> Names;
        V3DNodeDiscovery::ExtractModelNodeNames(SourcePath, Names);
        FSafeFileIO::DispatchTrackedGameThread([Weak, Gen, Key, Names = MoveTemp(Names)]() mutable
        {
            UProjectEditorWidget* Self = Weak.Get();
            if (!Self || Self->LuaAutocompleteGen != Gen) return;
            Self->LuaGlbMeshLoading.Remove(Key);
            Self->LuaGlbMeshCache.Add(Key, MoveTemp(Names));
            Self->UpdateLuaAutocomplete();
        });
    });
    if (!bQueued)
    {
        LuaGlbMeshLoading.Remove(Key);
    }
}

namespace V3DLuaIndent
{
    constexpr int32 IndentWidth = 4;

    int32 CursorToOffset(const FString& Text, int32 TargetLine, int32 TargetCol)
    {
        int32 CurLine = 0;
        int32 CurCol = 0;
        for (int32 I = 0; I <= Text.Len(); ++I)
        {
            if (CurLine == TargetLine && CurCol == TargetCol)
            {
                return I;
            }
            if (I == Text.Len())
            {
                return I;
            }
            if (Text[I] == TEXT('\n'))
            {
                if (CurLine == TargetLine)
                {
                    return I;
                }
                ++CurLine;
                CurCol = 0;
            }
            else if (Text[I] != TEXT('\r'))
            {
                ++CurCol;
            }
        }
        return Text.Len();
    }

    void OffsetToCursor(const FString& Text, int32 Offset, int32& OutLine, int32& OutCol)
    {
        OutLine = 0;
        OutCol = 0;
        const int32 Limit = FMath::Clamp(Offset, 0, Text.Len());
        for (int32 I = 0; I < Limit; ++I)
        {
            if (Text[I] == TEXT('\n'))
            {
                ++OutLine;
                OutCol = 0;
            }
            else if (Text[I] != TEXT('\r'))
            {
                ++OutCol;
            }
        }
    }

    int32 CountLeadingSpaces(const FString& Line)
    {
        int32 Spaces = 0;
        for (int32 I = 0; I < Line.Len(); ++I)
        {
            if (Line[I] == TEXT(' '))
            {
                ++Spaces;
            }
            else if (Line[I] == TEXT('\t'))
            {
                Spaces += IndentWidth;
            }
            else
            {
                break;
            }
        }
        return Spaces;
    }

    int32 CountLeadingWhitespaceChars(const FString& Line)
    {
        int32 Count = 0;
        while (Count < Line.Len() && (Line[Count] == TEXT(' ') || Line[Count] == TEXT('\t')))
        {
            ++Count;
        }
        return Count;
    }

    FString StripLineComment(const FString& Line)
    {
        TCHAR ActiveQuote = 0;
        for (int32 I = 0; I < Line.Len(); ++I)
        {
            const TCHAR C = Line[I];
            if (ActiveQuote != 0)
            {
                if (C == TEXT('\\') && I + 1 < Line.Len())
                {
                    ++I;
                    continue;
                }
                if (C == ActiveQuote)
                {
                    ActiveQuote = 0;
                }
                continue;
            }
            if (C == TEXT('"') || C == TEXT('\''))
            {
                ActiveQuote = C;
                continue;
            }
            if (C == TEXT('-') && I + 1 < Line.Len() && Line[I + 1] == TEXT('-'))
            {
                return Line.Left(I);
            }
        }
        return Line;
    }

    bool EndsWithWord(const FString& Text, const TCHAR* Word)
    {
        const int32 WordLen = FCString::Strlen(Word);
        if (Text.Len() < WordLen || !Text.EndsWith(Word, ESearchCase::CaseSensitive))
        {
            return false;
        }
        if (Text.Len() == WordLen)
        {
            return true;
        }
        const TCHAR Prev = Text[Text.Len() - WordLen - 1];
        return !(FChar::IsAlnum(Prev) || Prev == TEXT('_'));
    }

    bool ContainsStandaloneWord(const FString& Text, const TCHAR* Word)
    {
        const int32 WordLen = FCString::Strlen(Word);
        int32 SearchFrom = 0;
        while (SearchFrom <= Text.Len() - WordLen)
        {
            const int32 Pos = Text.Find(Word, ESearchCase::CaseSensitive, ESearchDir::FromStart, SearchFrom);
            if (Pos == INDEX_NONE)
            {
                return false;
            }
            const bool bLeftOk = (Pos == 0) || !(FChar::IsAlnum(Text[Pos - 1]) || Text[Pos - 1] == TEXT('_'));
            const int32 EndPos = Pos + WordLen;
            const bool bRightOk = (EndPos >= Text.Len()) || !(FChar::IsAlnum(Text[EndPos]) || Text[EndPos] == TEXT('_'));
            if (bLeftOk && bRightOk)
            {
                return true;
            }
            SearchFrom = Pos + 1;
        }
        return false;
    }

    bool DoesLineOpenBlock(const FString& LineBeforeCursor)
    {
        const FString Code = StripLineComment(LineBeforeCursor).TrimStartAndEnd();
        if (Code.IsEmpty())
        {
            return false;
        }
        if (EndsWithWord(Code, TEXT("end")) || Code.EndsWith(TEXT("end)"))
            || Code.EndsWith(TEXT("end,")) || Code.EndsWith(TEXT("end;")))
        {
            return false;
        }
        const TCHAR LastChar = Code[Code.Len() - 1];
        if (LastChar == TEXT('{') || LastChar == TEXT('('))
        {
            return true;
        }
        if (EndsWithWord(Code, TEXT("then"))
            || EndsWithWord(Code, TEXT("do"))
            || EndsWithWord(Code, TEXT("else"))
            || EndsWithWord(Code, TEXT("repeat")))
        {
            return true;
        }
        if (LastChar == TEXT(')') && ContainsStandaloneWord(Code, TEXT("function")))
        {
            return true;
        }
        return false;
    }

    bool IsClosingTokenLine(const FString& TrimmedCode)
    {
        return TrimmedCode == TEXT("end")
            || TrimmedCode == TEXT("end)")
            || TrimmedCode == TEXT("end,")
            || TrimmedCode == TEXT("end;")
            || TrimmedCode == TEXT("else")
            || TrimmedCode == TEXT("elseif")
            || TrimmedCode == TEXT("until")
            || TrimmedCode == TEXT("}");
    }

    // Matches Lua long-bracket opener `[=*[` at Index; returns eq count (>= 0) or -1.
    int32 MatchLongBracketOpen(const FString& Text, int32 Index, int32 End, int32& OutNextIndex)
    {
        if (Index >= End || Text[Index] != TEXT('[')) return -1;
        int32 I = Index + 1;
        while (I < End && Text[I] == TEXT('=')) ++I;
        if (I < End && Text[I] == TEXT('['))
        {
            OutNextIndex = I + 1;
            return I - (Index + 1);
        }
        return -1;
    }

    // Matches Lua long-bracket closer `]=*]` with exact EqCount at Index.
    bool MatchLongBracketClose(const FString& Text, int32 Index, int32 End, int32 EqCount, int32& OutNextIndex)
    {
        if (Index >= End || Text[Index] != TEXT(']')) return false;
        int32 I = Index + 1;
        int32 SeenEq = 0;
        while (I < End && Text[I] == TEXT('=')) { ++I; ++SeenEq; }
        if (SeenEq == EqCount && I < End && Text[I] == TEXT(']'))
        {
            OutNextIndex = I + 1;
            return true;
        }
        return false;
    }

    enum class EBlockKind : uint8
    {
        Generic, // function, for, while, standalone do
        If,      // if ... then
        Repeat,  // repeat ... until
        Brace    // { ... }
    };

    struct FBlockEntry
    {
        EBlockKind Kind = EBlockKind::Generic;
        int32 Indent = 0;
    };

    // Scans lines [0, LineStartOffset) with a Lua block stack to find the exact indentation
    // of the opening statement matching ClosingToken (`end`, `else`, `elseif`, `until`, `}`).
    int32 ComputeMatchingCloseIndent(const FString& FullText, int32 LineStartOffset, const FString& ClosingToken)
    {
        const int32 Limit = FMath::Clamp(LineStartOffset, 0, FullText.Len());
        TArray<FBlockEntry> Stack;
        Stack.Reserve(16);

        int32 LongBracketEq = -1; // >= 0 when inside --[[ ... ]] or [[ ... ]]
        bool bExpectLoopDo = false;

        int32 Pos = 0;
        while (Pos < Limit)
        {
            int32 LineEnd = Pos;
            while (LineEnd < Limit && FullText[LineEnd] != TEXT('\n')) ++LineEnd;
            const int32 CleanEnd = (LineEnd > Pos && FullText[LineEnd - 1] == TEXT('\r')) ? (LineEnd - 1) : LineEnd;

            // Compute this line's visual leading spaces.
            int32 LineIndent = 0;
            for (int32 K = Pos; K < CleanEnd; ++K)
            {
                if (FullText[K] == TEXT(' ')) ++LineIndent;
                else if (FullText[K] == TEXT('\t')) LineIndent += IndentWidth;
                else break;
            }

            TCHAR Quote = 0;
            int32 I = Pos;
            while (I < CleanEnd)
            {
                if (LongBracketEq >= 0)
                {
                    int32 NextI = I;
                    if (MatchLongBracketClose(FullText, I, CleanEnd, LongBracketEq, NextI))
                    {
                        LongBracketEq = -1;
                        I = NextI;
                    }
                    else
                    {
                        ++I;
                    }
                    continue;
                }

                const TCHAR C = FullText[I];
                if (Quote != 0)
                {
                    if (C == TEXT('\\') && I + 1 < CleanEnd) { I += 2; continue; }
                    if (C == Quote) { Quote = 0; }
                    ++I;
                    continue;
                }

                if (C == TEXT('"') || C == TEXT('\''))
                {
                    Quote = C;
                    ++I;
                    continue;
                }

                if (C == TEXT('-') && I + 1 < CleanEnd && FullText[I + 1] == TEXT('-'))
                {
                    int32 NextI = I + 2;
                    const int32 Eq = MatchLongBracketOpen(FullText, I + 2, CleanEnd, NextI);
                    if (Eq >= 0)
                    {
                        LongBracketEq = Eq;
                        I = NextI;
                        continue;
                    }
                    break; // single-line comment
                }

                if (C == TEXT('['))
                {
                    int32 NextI = I;
                    const int32 Eq = MatchLongBracketOpen(FullText, I, CleanEnd, NextI);
                    if (Eq >= 0)
                    {
                        LongBracketEq = Eq;
                        I = NextI;
                        continue;
                    }
                }

                if (C == TEXT('{'))
                {
                    Stack.Add({EBlockKind::Brace, LineIndent});
                    ++I;
                    continue;
                }
                if (C == TEXT('}'))
                {
                    for (int32 S = Stack.Num() - 1; S >= 0; --S)
                    {
                        if (Stack[S].Kind == EBlockKind::Brace)
                        {
                            Stack.RemoveAt(S);
                            break;
                        }
                    }
                    ++I;
                    continue;
                }

                if (FChar::IsAlpha(C) || C == TEXT('_'))
                {
                    const int32 WordStart = I;
                    while (I < CleanEnd && (FChar::IsAlnum(FullText[I]) || FullText[I] == TEXT('_'))) ++I;
                    // Skip property/method identifiers preceded by '.' or ':'.
                    int32 PrevIdx = WordStart - 1;
                    while (PrevIdx >= Pos && (FullText[PrevIdx] == TEXT(' ') || FullText[PrevIdx] == TEXT('\t'))) --PrevIdx;
                    if (PrevIdx >= Pos && (FullText[PrevIdx] == TEXT('.') || FullText[PrevIdx] == TEXT(':')))
                    {
                        continue;
                    }

                    const FStringView Word(&FullText[WordStart], I - WordStart);
                    if (Word == TEXT("function"))
                    {
                        Stack.Add({EBlockKind::Generic, LineIndent});
                    }
                    else if (Word == TEXT("if"))
                    {
                        Stack.Add({EBlockKind::If, LineIndent});
                    }
                    else if (Word == TEXT("for") || Word == TEXT("while"))
                    {
                        Stack.Add({EBlockKind::Generic, LineIndent});
                        bExpectLoopDo = true;
                    }
                    else if (Word == TEXT("do"))
                    {
                        if (bExpectLoopDo)
                        {
                            bExpectLoopDo = false;
                        }
                        else
                        {
                            Stack.Add({EBlockKind::Generic, LineIndent});
                        }
                    }
                    else if (Word == TEXT("repeat"))
                    {
                        Stack.Add({EBlockKind::Repeat, LineIndent});
                    }
                    else if (Word == TEXT("end"))
                    {
                        bExpectLoopDo = false;
                        for (int32 S = Stack.Num() - 1; S >= 0; --S)
                        {
                            if (Stack[S].Kind == EBlockKind::Generic || Stack[S].Kind == EBlockKind::If)
                            {
                                Stack.RemoveAt(S);
                                break;
                            }
                        }
                    }
                    else if (Word == TEXT("until"))
                    {
                        for (int32 S = Stack.Num() - 1; S >= 0; --S)
                        {
                            if (Stack[S].Kind == EBlockKind::Repeat)
                            {
                                Stack.RemoveAt(S);
                                break;
                            }
                        }
                    }
                    continue;
                }

                ++I;
            }

            Pos = (LineEnd < Limit) ? (LineEnd + 1) : Limit;
        }

        if (ClosingToken.StartsWith(TEXT("}")))
        {
            for (int32 S = Stack.Num() - 1; S >= 0; --S)
            {
                if (Stack[S].Kind == EBlockKind::Brace) return Stack[S].Indent;
            }
            return 0;
        }
        if (ClosingToken == TEXT("until"))
        {
            for (int32 S = Stack.Num() - 1; S >= 0; --S)
            {
                if (Stack[S].Kind == EBlockKind::Repeat) return Stack[S].Indent;
            }
            return 0;
        }
        if (ClosingToken == TEXT("else") || ClosingToken == TEXT("elseif"))
        {
            for (int32 S = Stack.Num() - 1; S >= 0; --S)
            {
                if (Stack[S].Kind == EBlockKind::If) return Stack[S].Indent;
            }
            return 0;
        }
        // `end`, `end)`, `end,`, `end;`
        for (int32 S = Stack.Num() - 1; S >= 0; --S)
        {
            if (Stack[S].Kind == EBlockKind::Generic || Stack[S].Kind == EBlockKind::If)
            {
                return Stack[S].Indent;
            }
        }
        return 0;
    }

    // Aligns the current line's leading indentation to its matching block opener when
    // the line contains a Lua closing token (`end`, `else`, `elseif`, `until`, `}`).
    bool TryAlignClosingLine(const FString& FullText, int32 CursorOffset,
        FString& OutAlignedText, int32& OutLine, int32& OutCol)
    {
        const int32 SafeCursor = FMath::Clamp(CursorOffset, 0, FullText.Len());
        int32 LineStart = SafeCursor;
        while (LineStart > 0 && FullText[LineStart - 1] != TEXT('\n')) --LineStart;
        int32 LineEnd = SafeCursor;
        while (LineEnd < FullText.Len() && FullText[LineEnd] != TEXT('\n') && FullText[LineEnd] != TEXT('\r')) ++LineEnd;

        const FString LineText = FullText.Mid(LineStart, LineEnd - LineStart);
        const FString Trimmed = StripLineComment(LineText).TrimStartAndEnd();
        if (!IsClosingTokenLine(Trimmed))
        {
            return false;
        }

        const int32 TargetSpaces = ComputeMatchingCloseIndent(FullText, LineStart, Trimmed);
        const int32 CurrentSpaces = CountLeadingSpaces(LineText);
        const int32 LeadChars = CountLeadingWhitespaceChars(LineText);
        if (CurrentSpaces == TargetSpaces && LeadChars == TargetSpaces)
        {
            return false;
        }

        OutAlignedText = FullText.Left(LineStart)
            + FString::ChrN(TargetSpaces, TEXT(' '))
            + FullText.Mid(LineStart + LeadChars);
        const int32 NewCursorOffset = FMath::Max(LineStart + TargetSpaces, SafeCursor - LeadChars + TargetSpaces);
        OffsetToCursor(OutAlignedText, NewCursorOffset, OutLine, OutCol);
        return true;
    }
}

void UProjectEditorWidget::ApplyLuaTextAndCursor(const FString& NewText, int32 NewLine, int32 NewCol)
{
    if (!Current || !Current->bIsLuaScript) return;
    Current->TextContent = NewText;
    Current->bDirty = true;
    bRawDirty = false;
    PrevLuaTextLen = Current->TextContent.Len();
    LuaCursorLine = NewLine;
    LuaCursorColumn = NewCol;

    if (LuaEditorBox.IsValid())
    {
        TGuardValue<bool> Guard(bSettingLuaText, true);
        LuaEditorBox->SetText(V3DEditorUI::Text(Current->TextContent));
        LuaEditorBox->GoTo(FTextLocation(NewLine, NewCol));
    }
    UpdateLuaAutocomplete();
}

void UProjectEditorWidget::ApplyLuaCompletion(int32 ReplaceStartOffset, int32 ReplaceEndOffset, const FString& InsertText)
{
    if (!Current || !Current->bIsLuaScript) return;
    const FString& TextRef = Current->TextContent;
    const int32 SafeStart = FMath::Clamp(ReplaceStartOffset, 0, TextRef.Len());
    const int32 SafeEnd = FMath::Clamp(ReplaceEndOffset, SafeStart, TextRef.Len());
    FString Updated = TextRef.Left(SafeStart) + InsertText + TextRef.Mid(SafeEnd);

    const int32 NewOffset = SafeStart + InsertText.Len();
    FString Aligned;
    int32 LineIdx = 0;
    int32 ColIdx = 0;
    if (V3DLuaIndent::TryAlignClosingLine(Updated, NewOffset, Aligned, LineIdx, ColIdx))
    {
        ApplyLuaTextAndCursor(Aligned, LineIdx, ColIdx);
        return;
    }

    V3DLuaIndent::OffsetToCursor(Updated, NewOffset, LineIdx, ColIdx);
    ApplyLuaTextAndCursor(Updated, LineIdx, ColIdx);
}

FReply UProjectEditorWidget::HandleLuaEditorKeyDown(const FGeometry& Geometry, const FKeyEvent& KeyEvent)
{
    if (!Current || !Current->bIsLuaScript || !LuaEditorBox.IsValid())
    {
        return FReply::Unhandled();
    }
    if (KeyEvent.IsControlDown() || KeyEvent.IsAltDown() || KeyEvent.IsCommandDown())
    {
        return FReply::Unhandled();
    }

    const FKey Key = KeyEvent.GetKey();
    if (Key != EKeys::Enter && Key != EKeys::Tab)
    {
        return FReply::Unhandled();
    }

    FString FullText = Current->TextContent;
    int32 CursorOffset = V3DLuaIndent::CursorToOffset(FullText, LuaCursorLine, LuaCursorColumn);

    int32 LineStart = CursorOffset;
    while (LineStart > 0 && FullText[LineStart - 1] != TEXT('\n')) --LineStart;
    int32 LineEnd = CursorOffset;
    while (LineEnd < FullText.Len() && FullText[LineEnd] != TEXT('\n') && FullText[LineEnd] != TEXT('\r')) ++LineEnd;

    if (Key == EKeys::Tab)
    {
        if (KeyEvent.IsShiftDown())
        {
            // Shift+Tab: outdent current line by up to 4 leading spaces (or 1 leading tab).
            int32 RemoveCount = 0;
            if (LineStart < LineEnd && FullText[LineStart] == TEXT('\t'))
            {
                RemoveCount = 1;
            }
            else
            {
                while (RemoveCount < V3DLuaIndent::IndentWidth
                    && LineStart + RemoveCount < LineEnd
                    && FullText[LineStart + RemoveCount] == TEXT(' '))
                {
                    ++RemoveCount;
                }
            }
            if (RemoveCount > 0)
            {
                const FString Updated = FullText.Left(LineStart) + FullText.Mid(LineStart + RemoveCount);
                const int32 NewCol = FMath::Max(0, LuaCursorColumn - RemoveCount);
                ApplyLuaTextAndCursor(Updated, LuaCursorLine, NewCol);
            }
            return FReply::Handled();
        }

        // Tab: insert spaces aligned to 4-space tab stops (never insert raw tabs or lose focus).
        const int32 SpacesToInsert = V3DLuaIndent::IndentWidth - (LuaCursorColumn % V3DLuaIndent::IndentWidth);
        const FString Spaces = FString::ChrN(SpacesToInsert, TEXT(' '));
        const FString Updated = FullText.Left(CursorOffset) + Spaces + FullText.Mid(CursorOffset);
        ApplyLuaTextAndCursor(Updated, LuaCursorLine, LuaCursorColumn + SpacesToInsert);
        return FReply::Handled();
    }

    // If text is currently selected, let Slate replace the selection cleanly.
    if (!LuaEditorBox->GetSelectedText().IsEmpty())
    {
        return FReply::Unhandled();
    }

    // If the current line is a closing token (`end`, `else`, `elseif`, `until`, `}`) and misaligned,
    // snap it to its matching block opener before inserting the newline.
    FString AlignedText;
    int32 AlignedLine = LuaCursorLine;
    int32 AlignedCol = LuaCursorColumn;
    if (V3DLuaIndent::TryAlignClosingLine(FullText, CursorOffset, AlignedText, AlignedLine, AlignedCol))
    {
        FullText = MoveTemp(AlignedText);
        CursorOffset = V3DLuaIndent::CursorToOffset(FullText, AlignedLine, AlignedCol);
        LineStart = CursorOffset;
        while (LineStart > 0 && FullText[LineStart - 1] != TEXT('\n')) --LineStart;
        LineEnd = CursorOffset;
        while (LineEnd < FullText.Len() && FullText[LineEnd] != TEXT('\n') && FullText[LineEnd] != TEXT('\r')) ++LineEnd;
    }

    // Enter: automatic space-based indentation for Lua blocks and braces.
    const FString LineBeforeCursor = FullText.Mid(LineStart, CursorOffset - LineStart);
    const FString LineAfterCursor = FullText.Mid(CursorOffset, LineEnd - CursorOffset);
    const int32 BaseSpaces = V3DLuaIndent::CountLeadingSpaces(LineBeforeCursor);
    const bool bOpensBlock = V3DLuaIndent::DoesLineOpenBlock(LineBeforeCursor);
    const int32 NextSpaces = BaseSpaces + (bOpensBlock ? V3DLuaIndent::IndentWidth : 0);

    const FString TrimmedBefore = V3DLuaIndent::StripLineComment(LineBeforeCursor).TrimEnd();
    const FString TrimmedAfter = LineAfterCursor.TrimStart();
    const bool bSplitPair =
        (TrimmedBefore.EndsWith(TEXT("{")) && TrimmedAfter.StartsWith(TEXT("}")))
        || (TrimmedBefore.EndsWith(TEXT("(")) && TrimmedAfter.StartsWith(TEXT(")")));

    FString Inserted = TEXT("\n") + FString::ChrN(NextSpaces, TEXT(' '));
    if (bSplitPair)
    {
        Inserted += TEXT("\n") + FString::ChrN(BaseSpaces, TEXT(' '));
    }

    const FString Updated = FullText.Left(CursorOffset) + Inserted + FullText.Mid(CursorOffset);
    ApplyLuaTextAndCursor(Updated, AlignedLine + 1, NextSpaces);
    return FReply::Handled();
}

void UProjectEditorWidget::UpdateLuaAutocomplete()
{
    using namespace V3DEditorUI;
    if (!LuaAutocompleteBox.IsValid() || !Current || !Current->bIsLuaScript) return;
    LuaAutocompleteBox->ClearChildren();

    const FString& FullText = Current->TextContent;
    const int32 CursorOffset = V3DLuaIndent::CursorToOffset(FullText, LuaCursorLine, LuaCursorColumn);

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
    LuaAutocompleteHeader.Reset();

    auto AddFiltered = [&](const TArray<FString>& Pool, const FString& FilterPrefix,
                           int32 RStart, int32 REnd, const FString& PrefixWrap, const FString& SuffixWrap,
                           int32 MaxItems = 36)
    {
        // Pass 1: exact prefix matches first
        for (const FString& Cand : Pool)
        {
            if (FilterPrefix.IsEmpty() || Cand.StartsWith(FilterPrefix, ESearchCase::IgnoreCase))
            {
                Items.Add({Cand, PrefixWrap + Cand + SuffixWrap, RStart, REnd});
                if (Items.Num() >= MaxItems) return;
            }
        }
        if (FilterPrefix.IsEmpty()) return;
        // Pass 2: substring matches
        for (const FString& Cand : Pool)
        {
            if (!Cand.StartsWith(FilterPrefix, ESearchCase::IgnoreCase)
                && Cand.Contains(FilterPrefix, ESearchCase::IgnoreCase))
            {
                Items.Add({Cand, PrefixWrap + Cand + SuffixWrap, RStart, REnd});
                if (Items.Num() >= MaxItems) return;
            }
        }
    };

    // Context 1: `model(` or `findModel(` -> 1st arg (GLB names) or 2nd arg (Mesh names inside selected GLB)
    bool bHandled = false;
    int32 ModelCallArgStart = INDEX_NONE;
    {
        const int32 ModelIdx = LinePrefix.Find(TEXT("model("), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
        const int32 FindModelIdx = LinePrefix.Find(TEXT("findModel("), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
        const bool bValidModel = (ModelIdx != INDEX_NONE)
            && (ModelIdx == 0 || !(FChar::IsAlnum(LinePrefix[ModelIdx - 1]) || LinePrefix[ModelIdx - 1] == TEXT('_')));
        const bool bValidFind = (FindModelIdx != INDEX_NONE)
            && (FindModelIdx == 0 || !(FChar::IsAlnum(LinePrefix[FindModelIdx - 1]) || LinePrefix[FindModelIdx - 1] == TEXT('_')));
        if (bValidModel && (!bValidFind || ModelIdx > FindModelIdx))
        {
            ModelCallArgStart = ModelIdx + 6;
        }
        else if (bValidFind)
        {
            ModelCallArgStart = FindModelIdx + 10;
        }
    }
    if (ModelCallArgStart != INDEX_NONE)
    {
        const FString AfterModel = LinePrefix.Mid(ModelCallArgStart);
        if (!AfterModel.Contains(TEXT(")")))
        {
            bHandled = true;
            const int32 CommaIdx = AfterModel.Find(TEXT(","));
            if (CommaIdx == INDEX_NONE)
            {
                int32 ArgStartInLine = ModelCallArgStart;
                while (ArgStartInLine < LinePrefix.Len() && FChar::IsWhitespace(LinePrefix[ArgStartInLine])) ++ArgStartInLine;
                FString Partial = LinePrefix.Mid(ArgStartInLine);
                Partial.RemoveFromStart(TEXT("\""));
                Partial.RemoveFromEnd(TEXT("\""));
                Partial.RemoveFromStart(TEXT("'"));
                Partial.RemoveFromEnd(TEXT("'"));

                TArray<FString> GlbNames;
                LuaProjectGlbPaths.GetKeys(GlbNames);
                GlbNames.Sort();
                LuaAutocompleteHeader = GlbNames.IsEmpty()
                    ? TEXT("Autocomplete · model(glb, mesh): no .glb/.gltf models in project")
                    : FString::Printf(TEXT("Autocomplete · GLB models (%d) — select 1st arg of model(...)"), GlbNames.Num());
                AddFiltered(GlbNames, Partial, LineStart + ArgStartInLine, CursorOffset, TEXT("\""), TEXT("\", \""));
            }
            else
            {
                FString FirstArg = AfterModel.Left(CommaIdx).TrimStartAndEnd();
                FirstArg.RemoveFromStart(TEXT("\""));
                FirstArg.RemoveFromEnd(TEXT("\""));
                FirstArg.RemoveFromStart(TEXT("'"));
                FirstArg.RemoveFromEnd(TEXT("'"));

                int32 Arg2StartInLine = ModelCallArgStart + CommaIdx + 1;
                while (Arg2StartInLine < LinePrefix.Len() && FChar::IsWhitespace(LinePrefix[Arg2StartInLine])) ++Arg2StartInLine;
                FString PartialMesh = LinePrefix.Mid(Arg2StartInLine);
                PartialMesh.RemoveFromStart(TEXT("\""));
                PartialMesh.RemoveFromEnd(TEXT("\""));
                PartialMesh.RemoveFromStart(TEXT("'"));
                PartialMesh.RemoveFromEnd(TEXT("'"));

                const FString Key = FirstArg.ToLower();
                if (!LuaGlbMeshCache.Contains(Key))
                {
                    EnsureLuaGlbMeshesLoaded(FirstArg);
                    LuaAutocompleteHeader = FString::Printf(TEXT("Autocomplete · Loading meshes from \"%s\"..."), *FirstArg);
                }
                else
                {
                    const TArray<FString>& Meshes = LuaGlbMeshCache[Key];
                    LuaAutocompleteHeader = Meshes.IsEmpty()
                        ? FString::Printf(TEXT("Autocomplete · No meshes found in \"%s\""), *FirstArg)
                        : FString::Printf(TEXT("Autocomplete · Meshes in \"%s\" (%d)"), *FirstArg, Meshes.Num());
                    AddFiltered(Meshes, PartialMesh, LineStart + Arg2StartInLine, CursorOffset, TEXT("\""), TEXT("\")"));
                }
            }
        }
    }

    // Context 1.5: Reserved `#` tags inside tag.* / .tags.* string argument
    if (!bHandled)
    {
        const int32 OpenParen = LinePrefix.Find(TEXT("("), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
        if (OpenParen != INDEX_NONE && !LinePrefix.Mid(OpenParen + 1).Contains(TEXT(")")))
        {
            const FString BeforeParen = LinePrefix.Left(OpenParen).TrimEnd();
            const bool bIsTagCall =
                BeforeParen.EndsWith(TEXT("tag.add")) || BeforeParen.EndsWith(TEXT("tag.remove"))
                || BeforeParen.EndsWith(TEXT("tag.has")) || BeforeParen.EndsWith(TEXT("tag.hasGlobal"))
                || BeforeParen.EndsWith(TEXT("tag.find")) || BeforeParen.EndsWith(TEXT("tag.findInstance"))
                || BeforeParen.EndsWith(TEXT("tag.findGlobal")) || BeforeParen.EndsWith(TEXT("tag.getSurfaces"))
                || BeforeParen.EndsWith(TEXT(".tags.add")) || BeforeParen.EndsWith(TEXT(".tags.remove"))
                || BeforeParen.EndsWith(TEXT(".tags.has")) || BeforeParen.EndsWith(TEXT(".tags.hasGlobal"));
            if (bIsTagCall)
            {
                const FString InsideParen = LinePrefix.Mid(OpenParen + 1);
                const int32 LastQuote = FMath::Max(
                    InsideParen.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromEnd),
                    InsideParen.Find(TEXT("'"), ESearchCase::CaseSensitive, ESearchDir::FromEnd));
                if (LastQuote != INDEX_NONE)
                {
                    // User-defined tags are project-specific; no built-in reserved tag suggestions.
                }
            }
        }
    }

    // Context 2: `<obj>.` or `<obj>:` -> V3D Lua 5.5 API & Lua 5.5 stdlib members
    if (!bHandled)
    {
        int32 WordEnd = LinePrefix.Len();
        int32 WordStart = WordEnd;
        while (WordStart > 0 && (FChar::IsAlnum(LinePrefix[WordStart - 1]) || LinePrefix[WordStart - 1] == TEXT('_'))) --WordStart;
        if (WordStart > 0 && (LinePrefix[WordStart - 1] == TEXT('.') || LinePrefix[WordStart - 1] == TEXT(':')))
        {
            bHandled = true;
            const TCHAR Sep = LinePrefix[WordStart - 1];
            const FString PartialMember = LinePrefix.Mid(WordStart);
            const FString BeforeSep = LinePrefix.Left(WordStart - 1).TrimEnd();

            // Special chained case: `system.main().` or `system.main():`
            if (BeforeSep.EndsWith(TEXT("system.main()")))
            {
                static const TArray<FString> SystemMainMembers = {
                    TEXT("awake(function()"), TEXT("start(function()"), TEXT("tick(function(dt)"),
                    TEXT("destroy(function()"), TEXT("exit(function()")
                };
                LuaAutocompleteHeader = TEXT("Autocomplete · system.main() lifecycle callbacks");
                AddFiltered(SystemMainMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
            }
            else
            {
                int32 OwnerEnd = WordStart - 1;
                int32 OwnerStart = OwnerEnd;
                while (OwnerStart > 0 && (FChar::IsAlnum(LinePrefix[OwnerStart - 1]) || LinePrefix[OwnerStart - 1] == TEXT('_'))) --OwnerStart;
                const FString OwnerName = LinePrefix.Mid(OwnerStart, OwnerEnd - OwnerStart);
                const bool bIsSubProperty = (OwnerStart > 0 && (LinePrefix[OwnerStart - 1] == TEXT('.') || LinePrefix[OwnerStart - 1] == TEXT(':')));

                if (OwnerName == TEXT("system"))
                {
                    static const TArray<FString> SystemMembers = {
                        TEXT("main()"), TEXT("dt"), TEXT("time"), TEXT("fps"),
                        TEXT("quit()"), TEXT("loadWorld(\"")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · system API");
                    AddFiltered(SystemMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("model") && !bIsSubProperty)
                {
                    static const TArray<FString> ModelGlobalMembers = { TEXT("dt") };
                    LuaAutocompleteHeader = TEXT("Autocomplete · model global");
                    AddFiltered(ModelGlobalMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("transform"))
                {
                    static const TArray<FString> TransformMembers = {
                        TEXT("translate("), TEXT("setPosition("), TEXT("getPosition()"), TEXT("move("),
                        TEXT("rotate("), TEXT("setRotation("), TEXT("getRotation()"),
                        TEXT("scale("), TEXT("setScale("), TEXT("getScale()"),
                        TEXT("getForward()"), TEXT("lookAt(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · model.transform API");
                    AddFiltered(TransformMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("physics"))
                {
                    if (bIsSubProperty)
                    {
                        static const TArray<FString> ModelPhysicsMembers = {
                            TEXT("setEnabled("), TEXT("setSimulate("), TEXT("setCollision("), TEXT("getCollision()"),
                            TEXT("addImpulse("), TEXT("setVelocity("), TEXT("getVelocity()")
                        };
                        LuaAutocompleteHeader = TEXT("Autocomplete · model.physics API");
                        AddFiltered(ModelPhysicsMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                    }
                    else
                    {
                        static const TArray<FString> GlobalPhysicsMembers = {
                            TEXT("raycast("), TEXT("overlapSphere(")
                        };
                        LuaAutocompleteHeader = TEXT("Autocomplete · physics API");
                        AddFiltered(GlobalPhysicsMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                    }
                }
                else if (OwnerName == TEXT("material"))
                {
                    static const TArray<FString> MaterialMembers = {
                        TEXT("set(\""), TEXT("setScalar(\""), TEXT("setColor(\"")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · model.material API");
                    AddFiltered(MaterialMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("anim"))
                {
                    static const TArray<FString> AnimMembers = {
                        TEXT("play(\""), TEXT("stop()"), TEXT("setRate(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · model.anim API");
                    AddFiltered(AnimMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("tags"))
                {
                    static const TArray<FString> ModelTagsMembers = {
                        TEXT("add(\""), TEXT("remove(\""), TEXT("has(\""), TEXT("hasGlobal(\""),
                        TEXT("list()"), TEXT("listGlobal()")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · model.tags API");
                    AddFiltered(ModelTagsMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("nav"))
                {
                    if (bIsSubProperty)
                    {
                        static const TArray<FString> ModelNavMembers = {
                            TEXT("moveTo("), TEXT("stop()"), TEXT("isMoving()")
                        };
                        LuaAutocompleteHeader = TEXT("Autocomplete · model.nav API");
                        AddFiltered(ModelNavMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                    }
                    else
                    {
                        static const TArray<FString> GlobalNavMembers = {
                            TEXT("moveTo("), TEXT("stop("), TEXT("isMoving("), TEXT("findPath(")
                        };
                        LuaAutocompleteHeader = TEXT("Autocomplete · nav API");
                        AddFiltered(GlobalNavMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                    }
                }
                else if (OwnerName == TEXT("tag"))
                {
                    static const TArray<FString> TagMembers = {
                        TEXT("add("), TEXT("remove("), TEXT("has("), TEXT("hasGlobal("),
                        TEXT("get("), TEXT("getGlobal("), TEXT("find(\""), TEXT("findInstance(\""),
                        TEXT("findGlobal(\""), TEXT("getSurfaces(\"")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · tag API");
                    AddFiltered(TagMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("player"))
                {
                    static const TArray<FString> PlayerMembers = {
                        TEXT("getPosition()"), TEXT("setPosition("), TEXT("teleport("),
                        TEXT("getRotation()"), TEXT("setRotation("), TEXT("getForward()"),
                        TEXT("getVelocity()"), TEXT("addImpulse("), TEXT("getSpeed()"),
                        TEXT("getHealth()"), TEXT("setHealth("), TEXT("getMaxHealth()"), TEXT("setMaxHealth("),
                        TEXT("heal("), TEXT("damage("), TEXT("kill()"), TEXT("respawn()"),
                        TEXT("isPaused()"), TEXT("setPaused("), TEXT("getMass()"), TEXT("setMass("),
                        TEXT("isGrounded()"), TEXT("isCrouching()"), TEXT("isSprinting()"),
                        TEXT("isSwimming()"), TEXT("isInVehicle()"), TEXT("isRagdoll()"), TEXT("isFlying()"),
                        TEXT("getGameMode()"), TEXT("setGameMode("),
                        TEXT("getStatus(\""), TEXT("setStatus(\""), TEXT("hasStatus(\""), TEXT("removeStatus(\"")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · player API");
                    AddFiltered(PlayerMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("world"))
                {
                    static const TArray<FString> WorldMembers = {
                        TEXT("getTime()"), TEXT("getTimeOfDay()"), TEXT("setTimeOfDay("),
                        TEXT("setWeather(\""), TEXT("getWeather()"), TEXT("getWeatherIntensity()"),
                        TEXT("setTimeScale("), TEXT("getTimeScale()"), TEXT("getDeltaTime()"), TEXT("getFPS()"),
                        TEXT("emit(\""), TEXT("raycast("), TEXT("spawn("), TEXT("destroy("),
                        TEXT("isPaused()"), TEXT("setPaused("), TEXT("getName()"), TEXT("getGravity()"),
                        TEXT("isOceanEnabled()"), TEXT("getOceanHeight()"),
                        TEXT("isMultiplayer()"), TEXT("getPlayerCount()"),
                        TEXT("getPrintToChat()"), TEXT("setPrintToChat(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · world API");
                    AddFiltered(WorldMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("sound"))
                {
                    static const TArray<FString> SoundMembers = {
                        TEXT("play(\""), TEXT("play2D(\"")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · sound API");
                    AddFiltered(SoundMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("input"))
                {
                    static const TArray<FString> InputMembers = {
                        TEXT("isKeyDown(\""), TEXT("isKeyPressed(\"")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · input API");
                    AddFiltered(InputMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("hud"))
                {
                    static const TArray<FString> HudMembers = {
                        TEXT("showMessage(\""), TEXT("setText(\""), TEXT("clearText(\""), TEXT("setBar(\"")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · hud API");
                    AddFiltered(HudMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("chat"))
                {
                    static const TArray<FString> ChatMembers = {
                        TEXT("send(\""), TEXT("broadcast(\"")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · chat API");
                    AddFiltered(ChatMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("state"))
                {
                    static const TArray<FString> StateMembers = {
                        TEXT("setNumber(\""), TEXT("getNumber(\""),
                        TEXT("setString(\""), TEXT("getString(\""),
                        TEXT("setBool(\""), TEXT("getBool(\""),
                        TEXT("has(\""), TEXT("clear(\""), TEXT("clearAll()")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · state API");
                    AddFiltered(StateMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("timer"))
                {
                    static const TArray<FString> TimerMembers = {
                        TEXT("after("), TEXT("every("), TEXT("cancel(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · timer API");
                    AddFiltered(TimerMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("parallel"))
                {
                    static const TArray<FString> ParallelMembers = {
                        TEXT("threadCount()"), TEXT("distanceBatch("), TEXT("raycastBatch("), TEXT("forChunks(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · parallel API");
                    AddFiltered(ParallelMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("ai"))
                {
                    static const TArray<FString> AIMembers = {
                        TEXT("list()"), TEXT("backend()"), TEXT("load(\""), TEXT("unload("),
                        TEXT("infer("), TEXT("encode("), TEXT("decode(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · ai API");
                    AddFiltered(AIMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("camera"))
                {
                    static const TArray<FString> CameraMembers = {
                        TEXT("getPosition()"), TEXT("getRotation()"), TEXT("getFOV()"),
                        TEXT("setFOV("), TEXT("shake(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · camera API");
                    AddFiltered(CameraMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("storage"))
                {
                    static const TArray<FString> StorageMembers = {
                        TEXT("setString(\""), TEXT("getString(\""),
                        TEXT("setNumber(\""), TEXT("getNumber(\""),
                        TEXT("setBool(\""), TEXT("getBool(\""),
                        TEXT("has(\""), TEXT("delete(\"")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · storage API");
                    AddFiltered(StorageMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("math"))
                {
                    static const TArray<FString> MathMembers = {
                        TEXT("abs("), TEXT("acos("), TEXT("asin("), TEXT("atan("),
                        TEXT("ceil("), TEXT("cos("), TEXT("deg("), TEXT("exp("),
                        TEXT("floor("), TEXT("fmod("), TEXT("huge"), TEXT("log("),
                        TEXT("max("), TEXT("maxinteger"), TEXT("min("), TEXT("mininteger"),
                        TEXT("modf("), TEXT("pi"), TEXT("rad("), TEXT("random("),
                        TEXT("randomseed("), TEXT("sin("), TEXT("sqrt("), TEXT("tan("),
                        TEXT("tointeger("), TEXT("type("), TEXT("ult(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · Lua 5.5 math");
                    AddFiltered(MathMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("string"))
                {
                    static const TArray<FString> StringMembers = {
                        TEXT("byte("), TEXT("char("), TEXT("find("), TEXT("format("),
                        TEXT("gmatch("), TEXT("gsub("), TEXT("len("), TEXT("lower("),
                        TEXT("match("), TEXT("pack("), TEXT("packsize("), TEXT("rep("),
                        TEXT("reverse("), TEXT("sub("), TEXT("unpack("), TEXT("upper(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · Lua 5.5 string");
                    AddFiltered(StringMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("table"))
                {
                    static const TArray<FString> TableMembers = {
                        TEXT("concat("), TEXT("create("), TEXT("insert("), TEXT("move("),
                        TEXT("pack("), TEXT("remove("), TEXT("sort("), TEXT("unpack(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · Lua 5.5 table");
                    AddFiltered(TableMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("utf8"))
                {
                    static const TArray<FString> Utf8Members = {
                        TEXT("char("), TEXT("charpattern"), TEXT("codepoint("),
                        TEXT("codes("), TEXT("len("), TEXT("offset(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · Lua 5.5 utf8");
                    AddFiltered(Utf8Members, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (OwnerName == TEXT("coroutine"))
                {
                    static const TArray<FString> CoroutineMembers = {
                        TEXT("close("), TEXT("create("), TEXT("isyieldable()"),
                        TEXT("resume("), TEXT("running()"), TEXT("status("),
                        TEXT("wrap("), TEXT("yield(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · Lua 5.5 coroutine");
                    AddFiltered(CoroutineMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else if (Sep == TEXT(':'))
                {
                    static const TArray<FString> ColonMembers = {
                        TEXT("length()"), TEXT("normalize()"), TEXT("dot("), TEXT("cross("), TEXT("distance("),
                        TEXT("Start()"), TEXT("Tick(dt)"), TEXT("Destroy()")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · Vec3 / Lifecycle methods");
                    AddFiltered(ColonMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
                else
                {
                    static const TArray<FString> ModelMembers = {
                        TEXT("transform."), TEXT("physics."), TEXT("material."), TEXT("anim."),
                        TEXT("tags."), TEXT("nav."), TEXT("dt"), TEXT("handle"),
                        TEXT("exists()"), TEXT("setVisible("), TEXT("isVisible()"), TEXT("spawn("),
                        TEXT("destroy()"), TEXT("kill()"), TEXT("onTick("), TEXT("onInteract("),
                        TEXT("onEnter("), TEXT("onExit(")
                    };
                    LuaAutocompleteHeader = TEXT("Autocomplete · Model instance API");
                    AddFiltered(ModelMembers, PartialMember, LineStart + WordStart, CursorOffset, TEXT(""), TEXT(""));
                }
            }
        }
        else if (WordEnd - WordStart >= 2)
        {
            // Context 3: General Lua 5.5 keyword / V3D API / stdlib prefix
            const FString Prefix = LinePrefix.Mid(WordStart);
            static const TArray<FString> GeneralTokens = {
                TEXT("local "), TEXT("global "), TEXT("function "), TEXT("end"),
                TEXT("if "), TEXT("then"), TEXT("elseif "), TEXT("else"),
                TEXT("for "), TEXT("in "), TEXT("do"), TEXT("while "),
                TEXT("repeat"), TEXT("until "), TEXT("break"), TEXT("return "),
                TEXT("and "), TEXT("or "), TEXT("not "), TEXT("true"), TEXT("false"), TEXT("nil"),
                TEXT("model(\""), TEXT("findModel(\""), TEXT("system."), TEXT("system.main()"), TEXT("system.dt"),
                TEXT("player."), TEXT("world."), TEXT("sound."), TEXT("input."),
                TEXT("hud."), TEXT("chat."), TEXT("state."), TEXT("timer."),
                TEXT("parallel."), TEXT("tag."), TEXT("nav."), TEXT("ai."),
                TEXT("camera."), TEXT("storage."), TEXT("physics."), TEXT("vec3("),
                TEXT("expose(\""), TEXT("registerFunction(\""), TEXT("onEvent(\""),
                TEXT("require(\""), TEXT("print("), TEXT("log("),
                TEXT("pairs("), TEXT("ipairs("), TEXT("next("),
                TEXT("tonumber("), TEXT("tostring("), TEXT("type("),
                TEXT("pcall("), TEXT("xpcall("), TEXT("assert("), TEXT("error("), TEXT("select("),
                TEXT("math."), TEXT("string."), TEXT("table."), TEXT("utf8."), TEXT("coroutine.")
            };
            for (const FString& Tok : GeneralTokens)
            {
                if (Tok.StartsWith(Prefix, ESearchCase::IgnoreCase) && !Tok.Equals(Prefix, ESearchCase::CaseSensitive))
                {
                    Items.Add({Tok.TrimEnd(), Tok, LineStart + WordStart, CursorOffset});
                    if (Items.Num() >= 20) break;
                }
            }
            if (!Items.IsEmpty())
            {
                LuaAutocompleteHeader = TEXT("Autocomplete · Lua 5.5 keywords & V3D API");
            }
        }
    }

    if (LuaAutocompleteHeader.IsEmpty() && Items.IsEmpty()) return;

    const TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    auto Wrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0, 4.0));
    for (const FCompletionItem& Item : Items)
    {
        Wrap->AddSlot()
        [
            MakeEditorButton(*Item.Label, [WeakSelf, RStart = Item.ReplaceStart, REnd = Item.ReplaceEnd, Ins = Item.Insert]()
            {
                if (auto* Self = WeakSelf.Get()) Self->ApplyLuaCompletion(RStart, REnd, Ins);
            })
        ];
    }

    LuaAutocompleteBox->AddSlot().AutoHeight().Padding(0, 0, 0, 4)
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
                .Text(Text(LuaAutocompleteHeader))
            ]
            + SVerticalBox::Slot().AutoHeight()[Wrap]
        ]
    ];
}

void UProjectEditorWidget::BuildLuaScriptEditor(const TSharedRef<SVerticalBox>& Box)
{
    using namespace V3DEditorUI;
    if (!Current || !Current->bIsLuaScript) return;
    if (!LuaHighlighter.IsValid())
    {
        LuaHighlighter = FV3DLuaSyntaxHighlighter::Create(bDarkMode, EditorTextStyle.Font);
    }

    RefreshLuaProjectGlbIndex();
    CompileCurrentLuaScript(false);

    const TWeakObjectPtr<UProjectEditorWidget> WeakLuaSelf(this);
    auto ActionRow = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(6.0, 6.0));
    ActionRow->AddSlot()[MakeEditorButton(TEXT("Compile / Check Lua 5.5"), [WeakLuaSelf]
    {
        if (auto* Self = WeakLuaSelf.Get()) Self->CompileCurrentLuaScript(true);
    })];
    ActionRow->AddSlot()[MakeEditorButton(TEXT("Rename Lua"), [WeakLuaSelf]
    {
        if (auto* Self = WeakLuaSelf.Get(); Self && Self->Current.IsValid() && Self->Current->bIsLuaScript)
        {
            Self->OpenRenameLuaModal(Self->Current);
        }
    })];
    ActionRow->AddSlot()[MakeDangerButton(TEXT("Delete Lua"), [WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)]
    {
        if (auto* Self = WeakThis.Get(); Self && Self->Current.IsValid() && Self->Current->bIsLuaScript)
        {
            Self->RequestDeleteTarget(Self->Current->Label, Self->Current->Path, false);
        }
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
            .Text_Lambda([WeakThis = TWeakObjectPtr<UProjectEditorWidget>(this)] { const auto* Self = WeakThis.Get(); return Self ? V3DEditorUI::Text(Self->LuaCompileSummary) : FText::GetEmpty(); })
        ]
    ];

    TWeakObjectPtr<UProjectEditorWidget> WeakSelf(this);
    Box->AddSlot().AutoHeight().Padding(0, 0, 0, 8)
    [
        SNew(SBox).MinDesiredHeight(520.f)
        [
            SAssignNew(LuaEditorBox, SMultiLineEditableTextBox)
            .Style(&EditorInputStyle)
            .Font(EditorTextStyle.Font)
            .Marshaller(LuaHighlighter)
            .AutoWrapText(false)
            .OnKeyDownHandler_Lambda([WeakSelf](const FGeometry& Geo, const FKeyEvent& KeyEvent) -> FReply
            {
                UProjectEditorWidget* Self = WeakSelf.Get();
                return Self ? Self->HandleLuaEditorKeyDown(Geo, KeyEvent) : FReply::Unhandled();
            })
            .OnCursorMoved_Lambda([WeakSelf](const FTextLocation& NewLoc)
            {
                UProjectEditorWidget* Self = WeakSelf.Get();
                if (!Self || Self->bSettingLuaText) return;
                Self->LuaCursorLine = NewLoc.GetLineIndex();
                Self->LuaCursorColumn = NewLoc.GetOffset();
                Self->UpdateLuaAutocomplete();
            })
            .OnTextChanged_Lambda([WeakSelf](const FText& NewVal)
            {
                UProjectEditorWidget* Self = WeakSelf.Get();
                if (!Self || Self->bSettingLuaText || !Self->Current || !Self->Current->bIsLuaScript) return;
                const FString OldStr = Self->Current->TextContent;
                const FString NewStr = NewVal.ToString();
                const bool bSingleCharInserted = (NewStr.Len() == OldStr.Len() + 1);
                Self->PrevLuaTextLen = NewStr.Len();
                Self->Current->TextContent = NewStr;
                Self->Current->bDirty = true;
                Self->bRawDirty = false;

                // Determine exact insertion offset from OldStr vs NewStr (Slate fires OnTextChanged
                // before OnCursorMoved updates LuaCursorLine/LuaCursorColumn).
                if (bSingleCharInserted)
                {
                    int32 DiffPos = 0;
                    const int32 OldLen = OldStr.Len();
                    while (DiffPos < OldLen && OldStr[DiffPos] == NewStr[DiffPos])
                    {
                        ++DiffPos;
                    }
                    const int32 TrueCursorOffset = DiffPos + 1;
                    V3DLuaIndent::OffsetToCursor(NewStr, TrueCursorOffset, Self->LuaCursorLine, Self->LuaCursorColumn);

                    int32 LineEnd = TrueCursorOffset;
                    while (LineEnd < NewStr.Len() && NewStr[LineEnd] != TEXT('\n') && NewStr[LineEnd] != TEXT('\r')) ++LineEnd;

                    if (TrueCursorOffset == LineEnd)
                    {
                        FString Aligned;
                        int32 NewLine = Self->LuaCursorLine;
                        int32 NewCol = Self->LuaCursorColumn;
                        if (V3DLuaIndent::TryAlignClosingLine(NewStr, TrueCursorOffset, Aligned, NewLine, NewCol))
                        {
                            Self->ApplyLuaTextAndCursor(Aligned, NewLine, NewCol);
                            return;
                        }
                    }
                }
                Self->UpdateLuaAutocomplete();
            })
        ]
    ];

    PrevLuaTextLen = Current->TextContent.Len();
    if (LuaEditorBox.IsValid())
    {
        TGuardValue<bool> Guard(bSettingLuaText, true);
        LuaEditorBox->SetText(V3DEditorUI::Text(Current->TextContent));
    }
    LuaCursorLine = 0;
    LuaCursorColumn = 0;
    UpdateLuaAutocomplete();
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
