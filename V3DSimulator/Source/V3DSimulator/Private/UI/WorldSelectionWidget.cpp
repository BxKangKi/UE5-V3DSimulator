// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "UI/WorldSelectionWidget.h"
#include "System/GameManagerSubSystem.h"
#include "System/SimulatorFileServices.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/BorderSlot.h"
#include "Components/Button.h"
#include "Components/ButtonSlot.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/CheckBox.h"
#include "Components/ComboBoxString.h"
#include "Components/EditableTextBox.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Image.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/PanelWidget.h"
#include "Components/ScrollBox.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Engine/Texture2D.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "InputCoreTypes.h"
#include "Misc/FileHelper.h"
#include "Misc/Base64.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Serialization/JsonWriter.h"
#include "System/JsonMetadata.h"
#include "System/ProjectWorkspace.h"
#include "System/SafeFileIO.h"
#include "System/SimulatorPaths.h"
#include "System/V3DToGlbExporter.h"
#include "System/WorldArchive.h"
#include "System/V3DOnlineAuth.h"
#include "TextureResource.h"
#include "UI/HUDStyle.h"
#include "UI/MenuButtonWidget.h"

namespace V3DWorldSelectionPrivate
{
    FString NormalizeText(FString Value)
    {
        Value.TrimStartAndEndInline();
        return Value;
    }

    FString FormatByteSize(const int64 Bytes)
    {
        if (Bytes < 0) return TEXT("0 B");
        if (Bytes < 1024ll) return FString::Printf(TEXT("%lld B"), Bytes);
        const double KB = static_cast<double>(Bytes) / 1024.0;
        if (KB < 1024.0) return FString::Printf(TEXT("%.1f KB"), KB);
        const double MB = KB / 1024.0;
        if (MB < 1024.0) return FString::Printf(TEXT("%.2f MB"), MB);
        const double GB = MB / 1024.0;
        return FString::Printf(TEXT("%.2f GB"), GB);
    }

    FString MakeWorldPropsOverridePath(const FString& WorldKey)
    {
        return FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), WorldKey + TEXT(".worldprops.json"));
    }

    FString MakeWorldInitials(const FString& DisplayName)
    {
        const FString Trimmed = DisplayName.TrimStartAndEnd();
        if (Trimmed.IsEmpty()) return TEXT("W");
        return Trimmed.Left(2).ToUpper();
    }
}

UWorldSelectionWidget::UWorldSelectionWidget(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    PanelSize = FVector2D(1920.0, 1080.0);
    PanelPadding = 0.0f;
    ButtonHeight = 68.0f;
    BodyFontSize = 28;
    TitleFontSize = 84;
}

void UWorldSelectionWidget::NativeConstruct()
{
    Super::NativeConstruct();
#if WITH_EDITOR
    if (IsDesignTime()) return;
#endif

    if (IsValid(GetSelectionListPanel()))
    {
        RebuildWorldButtons();
    }
}

void UWorldSelectionWidget::NativeDestruct()
{
    ClearWorldCards();
    Super::NativeDestruct();
}

bool UWorldSelectionWidget::IsWarningDialogVisible() const
{
    return IsValid(NativeWarningOverlay)
        && NativeWarningOverlay->GetVisibility() != ESlateVisibility::Collapsed
        && NativeWarningOverlay->GetVisibility() != ESlateVisibility::Hidden;
}

bool UWorldSelectionWidget::IsEditDialogVisible() const
{
    return IsValid(NativeEditOverlay)
        && NativeEditOverlay->GetVisibility() != ESlateVisibility::Collapsed
        && NativeEditOverlay->GetVisibility() != ESlateVisibility::Hidden;
}

bool UWorldSelectionWidget::IsPasswordDialogVisible() const
{
    return IsValid(NativePasswordOverlay)
        && NativePasswordOverlay->GetVisibility() != ESlateVisibility::Collapsed
        && NativePasswordOverlay->GetVisibility() != ESlateVisibility::Hidden;
}

bool UWorldSelectionWidget::IsExplorerDialogVisible() const
{
    return IsValid(NativeExplorerOverlay)
        && NativeExplorerOverlay->GetVisibility() != ESlateVisibility::Collapsed
        && NativeExplorerOverlay->GetVisibility() != ESlateVisibility::Hidden;
}

FReply UWorldSelectionWidget::NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
    if (!InKeyEvent.IsRepeat()
        && (InKeyEvent.GetKey() == EKeys::Escape || InKeyEvent.GetKey() == EKeys::Gamepad_FaceButton_Right))
    {
        if (IsWarningDialogVisible())
        {
            HideWarningDialog();
            return FReply::Handled();
        }
        if (IsPasswordDialogVisible())
        {
            HandlePasswordCancelClicked();
            return FReply::Handled();
        }
        if (IsExplorerDialogVisible())
        {
            HandleExplorerCancelClicked();
            return FReply::Handled();
        }
        if (IsEditDialogVisible())
        {
            HandleEditCancelClicked();
            return FReply::Handled();
        }
    }
    return Super::NativeOnKeyDown(InGeometry, InKeyEvent);
}

void UWorldSelectionWidget::SetWorldSelectionData(const TMap<FString, FString>& Values)
{
    Super::SetWorldSelectionData(Values);
    RebuildWorldButtons();
}

void UWorldSelectionWidget::SetWorldListPanel(UPanelWidget* InWorldListPanel)
{
    if (!AcceptWidgetAssignment(InWorldListPanel)) return;
    SetSelectionListPanel(InWorldListPanel);
    RebuildWorldButtons();
}

UWorldSelectionWidget::FWorldCardMetadata UWorldSelectionWidget::InspectWorldMetadata(
    const FString& WorldKey, const FString& FallbackDisplayName) const
{
    FWorldCardMetadata Info;
    Info.WorldKey = WorldKey;
    Info.DisplayName = FallbackDisplayName.IsEmpty() ? WorldKey : FallbackDisplayName;
    Info.ArchivePath = FGWorldArchive::ResolveWorldArchivePath(
        FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), WorldKey));

    IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
    Info.FileSizeBytes = PlatformFile.FileSize(*Info.ArchivePath);

    FString Error;
    FString CryptoError;
    FGWorldArchive::InspectCryptoInfo(Info.ArchivePath, Info.CryptoInfo, CryptoError);
    if (Info.CryptoInfo.PermissionMode == V3D_PERM_READ_ONLY)
    {
        Info.Config.WorldPermissionMode = EV3DWorldPermissionMode::ReadOnly;
    }
    else if (Info.CryptoInfo.PermissionMode == V3D_PERM_PROTECTED)
    {
        Info.Config.WorldPermissionMode = EV3DWorldPermissionMode::Protected;
    }
    if (const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader = FGWorldArchiveReader::Open(Info.ArchivePath, Error);
        Reader.IsValid())
    {
        Info.ModelCount = Reader->Num();
        FString ConfigText;
        if (Reader->ReadWorldConfig(ConfigText, Error))
        {
            const FSafeJsonLoadResult Parsed = FSafeFileIO::ParseJsonText(ConfigText, Info.ArchivePath + TEXT("#project.json"));
            if (Parsed.IsSuccess() && Parsed.JsonObject.IsValid())
            {
                const TSharedPtr<FJsonObject>& Root = Parsed.JsonObject;
                V3DSimulatorProjectConfig::Parse(Root, WorldKey, Info.Config, Error);
                if (!Info.Config.WorldName.IsEmpty()) Info.DisplayName = Info.Config.WorldName;
                else if (!Info.Config.Name.IsEmpty()) Info.DisplayName = Info.Config.Name;

                FString EmbeddedIconB64;
                if (Root->TryGetStringField(V3DSimulatorJsonMetadata::WorldIconData, EmbeddedIconB64)
                    && !EmbeddedIconB64.IsEmpty())
                {
                    FBase64::Decode(EmbeddedIconB64, Info.PreviewPngBytes);
                }

                Root->TryGetBoolField(TEXT("bAllowProjectAssets"), Info.bAllowProjectAssets);
                double TimeSpd = 1.0;
                if (Root->TryGetNumberField(TEXT("TimeSpeed"), TimeSpd) && FMath::IsFinite(TimeSpd))
                {
                    Info.TimeSpeed = static_cast<float>(TimeSpd);
                }
                const TSharedPtr<FJsonObject>* GameplayObj = nullptr;
                if (Root->TryGetObjectField(TEXT("Gameplay"), GameplayObj) && GameplayObj && GameplayObj->IsValid())
                {
                    (*GameplayObj)->TryGetStringField(TEXT("WorldGameMode"), Info.PlayMode);
                    (*GameplayObj)->TryGetBoolField(TEXT("bCheatsEnabled"), Info.bCheatsEnabled);
                    (*GameplayObj)->TryGetBoolField(TEXT("bCreativeRagdollEnabled"), Info.bCreativeRagdollEnabled);
                    (*GameplayObj)->TryGetBoolField(TEXT("bLuaPrintToChat"), Info.bLuaPrintToChat);
                    (*GameplayObj)->TryGetBoolField(TEXT("bLockLuaPrintToChat"), Info.bLockLuaPrintToChat);
                    double MaxHp = 100.0;
                    if ((*GameplayObj)->TryGetNumberField(TEXT("PlayerMaxHealth"), MaxHp) && FMath::IsFinite(MaxHp))
                    {
                        Info.PlayerMaxHealth = static_cast<float>(MaxHp);
                    }
                    double MassKg = 80.0;
                    if ((*GameplayObj)->TryGetNumberField(TEXT("PlayerMassKg"), MassKg) && FMath::IsFinite(MassKg))
                    {
                        Info.PlayerMassKg = static_cast<float>(MassKg);
                    }
                    double Strength = 1.0;
                    if ((*GameplayObj)->TryGetNumberField(TEXT("PlayerStrength"), Strength) && FMath::IsFinite(Strength))
                    {
                        Info.PlayerStrength = static_cast<float>(FMath::Clamp(Strength, 0.0, 100.0));
                    }
                }
                else
                {
                    Root->TryGetStringField(TEXT("WorldGameMode"), Info.PlayMode);
                }
            }
        }

        // World icon is read directly from the .v3dx archive's embedded WorldIconData;
        // when absent, PreviewPngBytes stays empty so the UI displays the default icon.
    }

    // Apply any companion basic property edits saved from World Selection (.worldprops.json)
    const FString OverridePath = V3DWorldSelectionPrivate::MakeWorldPropsOverridePath(WorldKey);
    if (PlatformFile.FileExists(*OverridePath))
    {
        const FSafeJsonLoadResult OverrideJson = FSafeFileIO::LoadJsonBlocking(OverridePath);
        if (OverrideJson.IsSuccess() && V3DSimulatorJsonMetadata::IsSupportedVersion(OverrideJson.JsonObject))
        {
            const TSharedPtr<FJsonObject>& Obj = OverrideJson.JsonObject;
            FString OverrideName;
            if (Obj->TryGetStringField(TEXT("WorldName"), OverrideName) && !OverrideName.TrimStartAndEnd().IsEmpty())
            {
                Info.DisplayName = OverrideName.TrimStartAndEnd();
            }
            FString OverrideMode;
            if (Obj->TryGetStringField(TEXT("WorldGameMode"), OverrideMode) && !OverrideMode.IsEmpty())
            {
                Info.PlayMode = OverrideMode;
            }
            Obj->TryGetBoolField(TEXT("bCheatsEnabled"), Info.bCheatsEnabled);
            Obj->TryGetBoolField(TEXT("bCreativeRagdollEnabled"), Info.bCreativeRagdollEnabled);
            Obj->TryGetBoolField(TEXT("bLuaPrintToChat"), Info.bLuaPrintToChat);
            Obj->TryGetBoolField(TEXT("bLockLuaPrintToChat"), Info.bLockLuaPrintToChat);
            Obj->TryGetBoolField(TEXT("bAllowProjectAssets"), Info.bAllowProjectAssets);
            double TimeSpd = Info.TimeSpeed;
            if (Obj->TryGetNumberField(TEXT("TimeSpeed"), TimeSpd) && FMath::IsFinite(TimeSpd))
            {
                Info.TimeSpeed = static_cast<float>(TimeSpd);
            }
            double MaxHp = Info.PlayerMaxHealth;
            if (Obj->TryGetNumberField(TEXT("PlayerMaxHealth"), MaxHp) && FMath::IsFinite(MaxHp))
            {
                Info.PlayerMaxHealth = static_cast<float>(MaxHp);
            }
            double MassKg = Info.PlayerMassKg;
            if (Obj->TryGetNumberField(TEXT("PlayerMassKg"), MassKg) && FMath::IsFinite(MassKg))
            {
                Info.PlayerMassKg = static_cast<float>(MassKg);
            }
            double Strength = Info.PlayerStrength;
            if (Obj->TryGetNumberField(TEXT("PlayerStrength"), Strength) && FMath::IsFinite(Strength))
            {
                Info.PlayerStrength = static_cast<float>(FMath::Clamp(Strength, 0.0, 100.0));
            }
        }
    }

    if (Info.PlayMode.IsEmpty())
    {
        Info.PlayMode = TEXT("Default");
    }
    return Info;
}

UTexture2D* UWorldSelectionWidget::DecodePreviewTexture(const TArray<uint8>& PngBytes)
{
    UTexture2D* Tex = CreateTransientPreviewTextureFromPng(PngBytes);
    if (IsValid(Tex))
    {
        GeneratedPreviewTextures.Add(Tex);
    }
    return Tex;
}

void UWorldSelectionWidget::ClearWorldCards()
{
    for (UMenuButtonWidget* Btn : GeneratedCardButtons)
    {
        if (IsValid(Btn))
        {
            Btn->OnButtonClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleWorldCardAction);
        }
    }
    GeneratedCardButtons.Reset();
    for (UWidget* Card : GeneratedWorldCards)
    {
        if (IsValid(Card))
        {
            Card->RemoveFromParent();
        }
    }
    GeneratedWorldCards.Reset();
    ReleasePreviewTextures(GeneratedPreviewTextures);
    CachedWorldMetadata.Reset();
}

void UWorldSelectionWidget::RebuildWorldButtons()
{
#if WITH_EDITOR
    if (IsDesignTime()) return;
#endif
    ClearGeneratedSelectionEntries();
    ClearWorldCards();

    UPanelWidget* ListPanel = GetSelectionListPanel();
    if (!IsValid(ListPanel) || !IsValid(WidgetTree))
    {
        return;
    }

    TArray<TPair<FString, FString>> SortedWorlds;
    const TMap<FString, FString> FolderMap = GetFolderNameMap();
    for (const TPair<FString, FString>& Pair : FolderMap)
    {
        const FString FolderName = V3DWorldSelectionPrivate::NormalizeText(Pair.Key);
        if (FolderName.IsEmpty()) continue;

        FString DisplayName = V3DWorldSelectionPrivate::NormalizeText(Pair.Value);
        if (DisplayName.IsEmpty()) DisplayName = FolderName;
        SortedWorlds.Emplace(FolderName, DisplayName);
    }

    SortedWorlds.Sort([](const TPair<FString, FString>& Left, const TPair<FString, FString>& Right)
    {
        const int32 DisplayCompare = Left.Value.Compare(Right.Value, ESearchCase::IgnoreCase);
        return DisplayCompare != 0
            ? DisplayCompare < 0
            : Left.Key.Compare(Right.Key, ESearchCase::IgnoreCase) < 0;
    });

    if (NativeWorldEmpty)
    {
        NativeWorldEmpty->SetVisibility(SortedWorlds.IsEmpty() ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed);
    }

    const bool bDarkMode = V3DHUDStyle::IsDarkMode(this);
    const V3DHUDStyle::FAuthoringPalette Palette = V3DHUDStyle::GetAuthoringPalette(bDarkMode);
    const FLinearColor CardOutline = bDarkMode
        ? FLinearColor(0.20f, 0.25f, 0.34f, 0.85f)
        : FLinearColor(0.74f, 0.79f, 0.87f, 0.90f);

    for (const TPair<FString, FString>& EntryData : SortedWorlds)
    {
        FWorldCardMetadata ScannedInfo = InspectWorldMetadata(EntryData.Key, EntryData.Value);
        UTexture2D* PreviewTex = DecodePreviewTexture(ScannedInfo.PreviewPngBytes);
        ScannedInfo.PreviewPngBytes.Empty();
        const FWorldCardMetadata& Info = CachedWorldMetadata.Add(ScannedInfo.WorldKey, MoveTemp(ScannedInfo));

        UBorder* Card = WidgetTree->ConstructWidget<UBorder>();
        if (!IsValid(Card)) continue;
        V3DHUDStyle::ApplyPanelStyle(*Card, Palette.Panel, FVector4(8.f, 8.f, 8.f, 8.f), FLinearColor::Transparent, 0.f);
        Card->SetPadding(FMargin(18.f, 14.f));

        UHorizontalBox* Row = WidgetTree->ConstructWidget<UHorizontalBox>();
        Card->SetContent(Row);

        // 1. Preview Thumbnail (68x68 rounded card)
        USizeBox* ThumbSize = WidgetTree->ConstructWidget<USizeBox>();
        ThumbSize->SetWidthOverride(68.f);
        ThumbSize->SetHeightOverride(68.f);
        UBorder* ThumbFrame = WidgetTree->ConstructWidget<UBorder>();
        ThumbFrame->SetPadding(FMargin(2.f));
        V3DHUDStyle::ApplyPanelStyle(*ThumbFrame, Palette.Input, FVector4(8.f, 8.f, 8.f, 8.f), FLinearColor::Transparent, 0.f);
        ThumbFrame->SetHorizontalAlignment(HAlign_Center);
        ThumbFrame->SetVerticalAlignment(VAlign_Center);
        ThumbSize->SetContent(ThumbFrame);

        if (IsValid(PreviewTex))
        {
            UImage* PreviewImg = WidgetTree->ConstructWidget<UImage>();
            PreviewImg->SetBrushFromTexture(PreviewTex, false);
            FSlateBrush ImgBrush = PreviewImg->GetBrush();
            ImgBrush.ImageSize = FVector2f(64.f, 64.f);
            PreviewImg->SetBrush(ImgBrush);
            ThumbFrame->SetContent(PreviewImg);
        }
        else
        {
            UTextBlock* Initials = WidgetTree->ConstructWidget<UTextBlock>();
            Initials->SetText(FText::FromString(V3DWorldSelectionPrivate::MakeWorldInitials(Info.DisplayName)));
            Initials->SetJustification(ETextJustify::Center);
            FSlateFontInfo InitFont = Initials->GetFont();
            V3DHUDStyle::ApplyFontWithWeight(InitFont, FontObject, 24, true, Palette.Selection);
            Initials->SetFont(InitFont);
            Initials->SetColorAndOpacity(FSlateColor(Palette.Selection));
            ThumbFrame->SetContent(Initials);
        }

        if (UHorizontalBoxSlot* ThumbSlot = Row->AddChildToHorizontalBox(ThumbSize))
        {
            ThumbSlot->SetPadding(FMargin(0.f, 0.f, 18.f, 0.f));
            ThumbSlot->SetVerticalAlignment(VAlign_Center);
        }

        // 2. World Title + Summary Info (Mode, Size, Models, Lock/Encryption status)
        UVerticalBox* InfoCol = WidgetTree->ConstructWidget<UVerticalBox>();
        if (UHorizontalBoxSlot* InfoSlot = Row->AddChildToHorizontalBox(InfoCol))
        {
            InfoSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            InfoSlot->SetVerticalAlignment(VAlign_Center);
            InfoSlot->SetPadding(FMargin(0.f, 0.f, 16.f, 0.f));
        }

        const EV3DWorldPermissionMode EffectivePerm = Info.CryptoInfo.bHasCryptoBlock
            ? (Info.CryptoInfo.PermissionMode == V3D_PERM_PROTECTED ? EV3DWorldPermissionMode::Protected
                : (Info.CryptoInfo.PermissionMode == V3D_PERM_READ_ONLY ? EV3DWorldPermissionMode::ReadOnly : EV3DWorldPermissionMode::Open))
            : Info.Config.WorldPermissionMode;
        const EV3DWorldAuthMethod EffectiveAuth = Info.CryptoInfo.bHasCryptoBlock
            ? (Info.CryptoInfo.AuthMethod == V3D_AUTH_KEYFILE ? EV3DWorldAuthMethod::KeyFile
                : (Info.CryptoInfo.AuthMethod == V3D_AUTH_ONLINE ? EV3DWorldAuthMethod::Online
                    : (Info.CryptoInfo.AuthMethod == V3D_AUTH_PASSWORD ? EV3DWorldAuthMethod::Password : EV3DWorldAuthMethod::None)))
            : Info.Config.WorldAuthMethod;

        UTextBlock* NameText = WidgetTree->ConstructWidget<UTextBlock>();
        NameText->SetText(FText::FromString(Info.DisplayName));
        FSlateFontInfo NameFont = NameText->GetFont();
        V3DHUDStyle::ApplyFontWithWeight(NameFont, FontObject, 26, true, Palette.Text);
        NameText->SetFont(NameFont);
        NameText->SetColorAndOpacity(FSlateColor(Palette.Text));
        InfoCol->AddChildToVerticalBox(NameText);

        const FString AccessSummary = V3DSimulatorProjectConfig::FormatAccessSummary(EffectivePerm, EffectiveAuth);

        FString MetaSummary = FString::Printf(
            TEXT("Mode: %s   •   Size: %s   •   Models: %d%s"),
            *Info.PlayMode,
            *V3DWorldSelectionPrivate::FormatByteSize(Info.FileSizeBytes),
            Info.ModelCount,
            Info.bCheatsEnabled ? TEXT("   •   Cheats") : TEXT(""));
        if (!AccessSummary.IsEmpty())
        {
            MetaSummary += TEXT("   •   ");
            MetaSummary += AccessSummary;
        }
        UTextBlock* MetaText = WidgetTree->ConstructWidget<UTextBlock>();
        MetaText->SetText(FText::FromString(MetaSummary));
        FSlateFontInfo MetaFont = MetaText->GetFont();
        V3DHUDStyle::ApplyFont(MetaFont, FontObject, 18, 0);
        MetaText->SetFont(MetaFont);
        MetaText->SetColorAndOpacity(FSlateColor(Palette.Muted));
        if (UVerticalBoxSlot* MetaSlot = InfoCol->AddChildToVerticalBox(MetaText))
        {
            MetaSlot->SetPadding(FMargin(0.f, 4.f, 0.f, 0.f));
        }

        // 3. Action Buttons: Play | Edit | Export GLB
        auto AddCardButton = [&](const FString& ActionPrefix, const FString& Label, const FLinearColor& Bg,
            const FLinearColor& Hover, const FLinearColor& Fg, const float Width, const bool bEnabled)
        {
            UMenuButtonWidget* Btn = Cast<UMenuButtonWidget>(UUserWidget::CreateWidgetInstance(*this, UMenuButtonWidget::StaticClass(), NAME_None));
            if (!IsValid(Btn)) return;
            Btn->ButtonMinSize = FVector2D(Width, 64.f);
            Btn->ContentPadding = FMargin(18.f, 10.f);
            Btn->FontObject = FontObject;
            Btn->FontOutlineSize = 0;
            Btn->ApplyButtonTheme(Fg, Bg, Hover, 22, 64.f);
            Btn->ConfigureButton(FString::Printf(TEXT("%s:%s"), *ActionPrefix, *Info.WorldKey), Label);
            Btn->SetIsEnabled(bEnabled);
            Btn->OnButtonClicked.AddUniqueDynamic(this, &UWorldSelectionWidget::HandleWorldCardAction);
            if (UHorizontalBoxSlot* BtnSlot = Row->AddChildToHorizontalBox(Btn))
            {
                BtnSlot->SetPadding(FMargin(12.f, 0.f, 0.f, 0.f));
                BtnSlot->SetVerticalAlignment(VAlign_Center);
            }
            GeneratedCardButtons.Add(Btn);
        };

        const FLinearColor PlayTextColor(0.98f, 0.99f, 1.0f, 1.0f);
        const FLinearColor PlayHover(
            FMath::Min(1.0f, Palette.Selection.R + 0.08f),
            FMath::Min(1.0f, Palette.Selection.G + 0.08f),
            FMath::Min(1.0f, Palette.Selection.B + 0.08f),
            1.0f);

        const FLinearColor DeleteBg = Palette.Danger;
        const FLinearColor DeleteHover = Palette.DangerHover;
        const FLinearColor DeleteTextColor = Palette.DangerText;

        AddCardButton(TEXT("Play"), TEXT("Play"), Palette.Selection, PlayHover, PlayTextColor, 180.f, true);
        AddCardButton(TEXT("Edit"), TEXT("Edit"), Palette.Button, Palette.Hover, Palette.Text, 120.f, true);
        AddCardButton(TEXT("Delete"), TEXT("Delete"), DeleteBg, DeleteHover, DeleteTextColor, 120.f, true);

        // Wrap card in a padded border slot inside the ScrollBox
        UBorder* CardMargin = WidgetTree->ConstructWidget<UBorder>();
        CardMargin->SetBrushColor(FLinearColor::Transparent);
        CardMargin->SetPadding(FMargin(32.f, 6.f));
        CardMargin->SetContent(Card);
        ListPanel->AddChild(CardMargin);
        GeneratedWorldCards.Add(CardMargin);
    }
}

void UWorldSelectionWidget::ClearWorldButtons()
{
    ClearGeneratedSelectionEntries();
    ClearWorldCards();
}

void UWorldSelectionWidget::OnSelectionEntryActivated(const FString& SelectionKey)
{
    SetIsEnabled(false);
    if (!OpenWorldByFolderName(SelectionKey))
    {
        SetIsEnabled(true);
    }
}

void UWorldSelectionWidget::HandleWorldCardAction(const FString& ActionKey)
{
    FString Verb, WorldKey;
    if (!ActionKey.Split(TEXT(":"), &Verb, &WorldKey) || WorldKey.IsEmpty())
    {
        return;
    }

    const FWorldCardMetadata* Info = CachedWorldMetadata.Find(WorldKey);
    if (Verb == TEXT("Play"))
    {
        TryAuthorizeWorldAction(WorldKey, EPendingPasswordAction::PlayWorld);
        return;
    }

    if (Verb == TEXT("Edit"))
    {
        TryAuthorizeWorldAction(WorldKey, EPendingPasswordAction::EditProperties);
        return;
    }

    if (Verb == TEXT("Delete"))
    {
        const FString DisplayName = (Info && !Info->DisplayName.IsEmpty()) ? Info->DisplayName : WorldKey;
        OpenDeleteConfirmModal(WorldKey, DisplayName);
        return;
    }

    // Export GLB is temporarily disabled.
    if (Verb == TEXT("Export"))
    {
        return;
    }
}

void UWorldSelectionWidget::OpenEditDialogForWorld(const FString& WorldKey)
{
    const FWorldCardMetadata* Info = CachedWorldMetadata.Find(WorldKey);
    if (!Info) return;

    ActiveEditWorldKey = WorldKey;
    if (IsValid(NativeEditTitle))
    {
        NativeEditTitle->SetText(FText::FromString(FString::Printf(TEXT("Edit World: %s"), *Info->DisplayName)));
    }
    if (IsValid(NativeEditWorldName))
    {
        NativeEditWorldName->SetText(FText::FromString(Info->DisplayName));
    }
    if (IsValid(NativeEditPlayMode))
    {
        NativeEditPlayMode->SetSelectedOption(Info->PlayMode);
    }
    if (IsValid(NativeEditCheats))
    {
        NativeEditCheats->SetIsChecked(Info->bCheatsEnabled);
    }
    if (IsValid(NativeEditCreativeRagdoll))
    {
        NativeEditCreativeRagdoll->SetIsChecked(Info->bCreativeRagdollEnabled);
    }
    if (IsValid(NativeEditLuaPrintToChat))
    {
        NativeEditLuaPrintToChat->SetIsChecked(Info->bLuaPrintToChat);
        NativeEditLuaPrintToChat->SetIsEnabled(!Info->bLockLuaPrintToChat);
    }
    if (IsValid(NativeEditAllowProjectAssets))
    {
        NativeEditAllowProjectAssets->SetIsChecked(Info->bAllowProjectAssets);
    }
    if (IsValid(NativeEditTimeSpeed))
    {
        NativeEditTimeSpeed->SetText(FText::FromString(FString::SanitizeFloat(Info->TimeSpeed)));
    }
    if (IsValid(NativeEditMaxHealth))
    {
        NativeEditMaxHealth->SetText(FText::FromString(FString::SanitizeFloat(Info->PlayerMaxHealth)));
    }
    if (IsValid(NativeEditPlayerMass))
    {
        NativeEditPlayerMass->SetText(FText::FromString(FString::SanitizeFloat(Info->PlayerMassKg)));
    }
    if (IsValid(NativeEditPlayerStrength))
    {
        NativeEditPlayerStrength->SetText(FText::FromString(FString::SanitizeFloat(Info->PlayerStrength)));
    }
    RefreshEditToggleLabels();
    if (IsValid(NativeEditOverlay))
    {
        NativeEditOverlay->SetVisibility(ESlateVisibility::Visible);
    }
}

void UWorldSelectionWidget::RefreshEditToggleLabels()
{
    auto UpdateLabel = [](UCheckBox* Box, UTextBlock* Label)
    {
        if (IsValid(Box) && IsValid(Label))
        {
            Label->SetText(FText::FromString(Box->IsChecked() ? TEXT("Enabled") : TEXT("Disabled")));
        }
    };
    UpdateLabel(NativeEditCheats, NativeEditCheatsLabel);
    UpdateLabel(NativeEditCreativeRagdoll, NativeEditCreativeRagdollLabel);
    UpdateLabel(NativeEditLuaPrintToChat, NativeEditLuaPrintToChatLabel);
    UpdateLabel(NativeEditAllowProjectAssets, NativeEditAllowProjectAssetsLabel);
}

void UWorldSelectionWidget::HandleEditToggleChanged(bool /*bIsChecked*/)
{
    RefreshEditToggleLabels();
}

bool UWorldSelectionWidget::TryAuthorizeWorldAction(const FString& WorldKey, EPendingPasswordAction Action)
{
    const FWorldCardMetadata* Info = CachedWorldMetadata.Find(WorldKey);
    if (!Info)
    {
        if (Action == EPendingPasswordAction::PlayWorld)
        {
            OnSelectionEntryActivated(WorldKey);
            return true;
        }
        return false;
    }

    const v3d_permission_mode PermMode = Info->CryptoInfo.bHasCryptoBlock
        ? Info->CryptoInfo.PermissionMode
        : (Info->Config.WorldPermissionMode == EV3DWorldPermissionMode::Protected ? V3D_PERM_PROTECTED
            : (Info->Config.WorldPermissionMode == EV3DWorldPermissionMode::ReadOnly ? V3D_PERM_READ_ONLY : V3D_PERM_OPEN));
    const v3d_auth_method AuthMethod = Info->CryptoInfo.bHasCryptoBlock
        ? Info->CryptoInfo.AuthMethod
        : (Info->Config.WorldAuthMethod == EV3DWorldAuthMethod::KeyFile ? V3D_AUTH_KEYFILE
            : (Info->Config.WorldAuthMethod == EV3DWorldAuthMethod::Online ? V3D_AUTH_ONLINE
                : (Info->Config.WorldAuthMethod == EV3DWorldAuthMethod::Password ? V3D_AUTH_PASSWORD : V3D_AUTH_NONE)));

    const bool bNeedsAuth = (Action == EPendingPasswordAction::PlayWorld)
        ? (PermMode == V3D_PERM_PROTECTED)
        : (PermMode == V3D_PERM_READ_ONLY || PermMode == V3D_PERM_PROTECTED);

    if (!bNeedsAuth)
    {
        ExecuteAuthorizedWorldAction(WorldKey, Action);
        return true;
    }

    // 1. Reuse already-verified session key for this archive if present.
    TArray<uint8> SessionKey;
    if (FGWorldArchive::GetSessionDecryptionKey(Info->ArchivePath, SessionKey))
    {
        const bool bValid = !Info->CryptoInfo.bHasCryptoBlock
            || v3d_crypto_verify_key(SessionKey.GetData(), v3d_guid{{ static_cast<uint32>(Info->CryptoInfo.BuildId.A), static_cast<uint32>(Info->CryptoInfo.BuildId.B), static_cast<uint32>(Info->CryptoInfo.BuildId.C), static_cast<uint32>(Info->CryptoInfo.BuildId.D) }}, &Info->CryptoInfo.CryptoBlock);
        v3d_secure_zero(SessionKey.GetData(), static_cast<size_t>(SessionKey.Num()));
        if (bValid)
        {
            ExecuteAuthorizedWorldAction(WorldKey, Action);
            return true;
        }
    }

    // 2. Automatic sibling .v3k key file authentication (same directory as .v3d).
    if (Info->CryptoInfo.bHasCryptoBlock)
    {
        TArray<uint8> KeyFileBytes;
        FString KeyFileError;
        if (FGWorldArchive::TryLoadSiblingKeyFile(Info->ArchivePath, Info->CryptoInfo, KeyFileBytes, KeyFileError))
        {
            FGWorldArchive::SetSessionDecryptionKey(Info->ArchivePath, KeyFileBytes);
            v3d_secure_zero(KeyFileBytes.GetData(), static_cast<size_t>(KeyFileBytes.Num()));
            ExecuteAuthorizedWorldAction(WorldKey, Action);
            return true;
        }
        if (AuthMethod == V3D_AUTH_KEYFILE)
        {
            ShowWarningDialog(
                TEXT("Decryption Key File (.v3k) Required"),
                FString::Printf(
                    TEXT("Place '%s' in the same folder as '%s' to authenticate automatically.\n\nDetail: %s"),
                    *FPaths::GetCleanFilename(FGWorldArchive::MakeSiblingKeyFilePath(Info->ArchivePath)),
                    *FPaths::GetCleanFilename(Info->ArchivePath),
                    *KeyFileError));
            return false;
        }
    }

    // 3. Prompt via modal for Password or Online (ID + Password) authentication.
    OpenPasswordDialogForWorld(WorldKey, Action);
    return false;
}

void UWorldSelectionWidget::ExecuteAuthorizedWorldAction(const FString& WorldKey, EPendingPasswordAction Action)
{
    if (Action == EPendingPasswordAction::PlayWorld)
    {
        OnSelectionEntryActivated(WorldKey);
    }
    else if (Action == EPendingPasswordAction::EditProperties)
    {
        // Re-inspect metadata now that the Protected archive is unlocked in the session vault.
        if (FWorldCardMetadata* Existing = CachedWorldMetadata.Find(WorldKey))
        {
            *Existing = InspectWorldMetadata(WorldKey, Existing->DisplayName);
        }
        OpenEditDialogForWorld(WorldKey);
    }
    else if (Action == EPendingPasswordAction::ExportGlb)
    {
        OpenExportExplorerForWorld(WorldKey);
    }
}

void UWorldSelectionWidget::HandleEditSaveClicked()
{
    FString SafeKey;
    if (!UGameManagerSubSystem::TryNormalizeWorldFolderName(ActiveEditWorldKey, SafeKey, false) || SafeKey != ActiveEditWorldKey)
    {
        HandleEditCancelClicked();
        return;
    }

    const FString NewName = IsValid(NativeEditWorldName)
        ? NativeEditWorldName->GetText().ToString().TrimStartAndEnd()
        : ActiveEditWorldKey;
    const FString NewMode = IsValid(NativeEditPlayMode) && !NativeEditPlayMode->GetSelectedOption().IsEmpty()
        ? NativeEditPlayMode->GetSelectedOption()
        : TEXT("Default");
    const bool bNewCheats = IsValid(NativeEditCheats) && NativeEditCheats->IsChecked();
    const bool bNewCreativeRagdoll = IsValid(NativeEditCreativeRagdoll) ? NativeEditCreativeRagdoll->IsChecked() : true;
    const FWorldCardMetadata* EditInfo = CachedWorldMetadata.Find(ActiveEditWorldKey);
    const bool bPrintLocked = EditInfo ? EditInfo->bLockLuaPrintToChat : false;
    const bool bNewLuaPrintToChat = (!bPrintLocked && IsValid(NativeEditLuaPrintToChat))
        ? NativeEditLuaPrintToChat->IsChecked()
        : (EditInfo ? EditInfo->bLuaPrintToChat : true);
    const bool bNewAllowAssets = IsValid(NativeEditAllowProjectAssets) && NativeEditAllowProjectAssets->IsChecked();
    const float NewTimeSpeed = IsValid(NativeEditTimeSpeed)
        ? FMath::Clamp(FCString::Atof(*NativeEditTimeSpeed->GetText().ToString()), 0.0f, 100.0f)
        : 1.0f;
    const float NewMaxHealth = IsValid(NativeEditMaxHealth)
        ? FMath::Clamp(FCString::Atof(*NativeEditMaxHealth->GetText().ToString()), 1.0f, 100000.0f)
        : 100.0f;
    const float NewPlayerMass = IsValid(NativeEditPlayerMass)
        ? FMath::Clamp(FCString::Atof(*NativeEditPlayerMass->GetText().ToString()), 1.0f, 10000.0f)
        : 80.0f;
    const float NewPlayerStrength = IsValid(NativeEditPlayerStrength)
        ? FMath::Clamp(FCString::Atof(*NativeEditPlayerStrength->GetText().ToString()), 0.0f, 100.0f)
        : 1.0f;

    // Validate the destination before updating the project or companion properties.
    TSharedRef<FJsonObject> PropsObj = MakeShared<FJsonObject>();
    PropsObj->SetNumberField(V3DSimulatorJsonMetadata::Version, V3DSimulatorJsonMetadata::SchemaVersion);
    PropsObj->SetStringField(TEXT("WorldName"), NewName.IsEmpty() ? ActiveEditWorldKey : NewName);
    PropsObj->SetStringField(TEXT("WorldGameMode"), NewMode);
    PropsObj->SetBoolField(TEXT("bCheatsEnabled"), bNewCheats);
    PropsObj->SetBoolField(TEXT("bCreativeRagdollEnabled"), bNewCreativeRagdoll);
    PropsObj->SetBoolField(TEXT("bLuaPrintToChat"), bNewLuaPrintToChat);
    PropsObj->SetBoolField(TEXT("bLockLuaPrintToChat"), bPrintLocked);
    PropsObj->SetBoolField(TEXT("bAllowProjectAssets"), bNewAllowAssets);
    PropsObj->SetNumberField(TEXT("TimeSpeed"), NewTimeSpeed);
    PropsObj->SetNumberField(TEXT("PlayerMaxHealth"), NewMaxHealth);
    PropsObj->SetNumberField(TEXT("PlayerMassKg"), NewPlayerMass);
    PropsObj->SetNumberField(TEXT("PlayerStrength"), NewPlayerStrength);

    const FString OverridePath = V3DWorldSelectionPrivate::MakeWorldPropsOverridePath(ActiveEditWorldKey);
    if (FPlatformFileManager::Get().GetPlatformFile().FileExists(*OverridePath))
    {
        const FSafeJsonLoadResult Previous = FSafeFileIO::LoadJsonBlocking(OverridePath);
        if (!Previous.IsSuccess() || !V3DSimulatorJsonMetadata::IsSupportedVersion(Previous.JsonObject))
        {
            UE_LOG(LogTemp, Error, TEXT("Cannot update invalid world properties '%s'."), *OverridePath);
            return;
        }
    }

    // An editable project is optional for an installed world.
    const FString ProjectConfigPath = FPaths::Combine(V3DSimulatorProjectWorkspace::ProjectsRoot(), ActiveEditWorldKey, TEXT("project.json"));
    if (FPlatformFileManager::Get().GetPlatformFile().FileExists(*ProjectConfigPath))
    {
        const FSafeJsonLoadResult Loaded = FSafeFileIO::LoadJsonBlocking(ProjectConfigPath);
        if (!Loaded.IsSuccess() || !V3DSimulatorJsonMetadata::IsSupportedVersion(Loaded.JsonObject))
        {
            UE_LOG(LogTemp, Error, TEXT("Cannot update invalid project '%s'."), *ProjectConfigPath);
            return;
        }
        {
            const TSharedPtr<FJsonObject>& Cfg = Loaded.JsonObject;
            if (!NewName.IsEmpty())
            {
                Cfg->SetStringField(V3DSimulatorJsonMetadata::WorldName, NewName);
            }
            Cfg->SetBoolField(TEXT("bAllowProjectAssets"), bNewAllowAssets);
            Cfg->SetNumberField(TEXT("TimeSpeed"), NewTimeSpeed);

            TSharedPtr<FJsonObject> GameplayObj;
            const TSharedPtr<FJsonObject>* ExistingGameplay = nullptr;
            if (Cfg->TryGetObjectField(TEXT("Gameplay"), ExistingGameplay) && ExistingGameplay && ExistingGameplay->IsValid())
            {
                GameplayObj = *ExistingGameplay;
            }
            else
            {
                GameplayObj = MakeShared<FJsonObject>();
            }
            GameplayObj->SetStringField(TEXT("WorldGameMode"), NewMode);
            GameplayObj->SetBoolField(TEXT("bCheatsEnabled"), bNewCheats);
            GameplayObj->SetBoolField(TEXT("bCreativeRagdollEnabled"), bNewCreativeRagdoll);
            GameplayObj->SetBoolField(TEXT("bLuaPrintToChat"), bNewLuaPrintToChat);
            GameplayObj->SetBoolField(TEXT("bLockLuaPrintToChat"), bPrintLocked);
            GameplayObj->SetNumberField(TEXT("PlayerMaxHealth"), NewMaxHealth);
            GameplayObj->SetNumberField(TEXT("PlayerMassKg"), NewPlayerMass);
            GameplayObj->SetNumberField(TEXT("PlayerStrength"), NewPlayerStrength);
            Cfg->SetObjectField(TEXT("Gameplay"), GameplayObj);

            if (!FSafeFileIO::SaveJsonBlocking(Cfg.ToSharedRef(), ProjectConfigPath).IsSuccess())
            {
                UE_LOG(LogTemp, Error, TEXT("Cannot save project '%s'."), *ProjectConfigPath);
                return;
            }
        }
    }
    if (!FSafeFileIO::SaveJsonBlocking(PropsObj, OverridePath).IsSuccess())
    {
        UE_LOG(LogTemp, Error, TEXT("Cannot save world properties '%s'."), *OverridePath);
        return;
    }

    HandleEditCancelClicked();
    RebuildWorldButtons();
}

void UWorldSelectionWidget::HandleEditCancelClicked()
{
    ActiveEditWorldKey.Reset();
    if (IsValid(NativeEditOverlay))
    {
        NativeEditOverlay->SetVisibility(ESlateVisibility::Collapsed);
    }
}

void UWorldSelectionWidget::OpenPasswordDialogForWorld(const FString& WorldKey, const EPendingPasswordAction Action)
{
    PendingPasswordWorldKey = WorldKey;
    PendingPasswordAction = Action;
    bOnlineAuthInFlight = false;
    const FWorldCardMetadata* Info = CachedWorldMetadata.Find(WorldKey);
    const bool bIsOnline = Info && (
        (Info->CryptoInfo.bHasCryptoBlock && Info->CryptoInfo.AuthMethod == V3D_AUTH_ONLINE)
        || (!Info->CryptoInfo.bHasCryptoBlock && Info->Config.WorldAuthMethod == EV3DWorldAuthMethod::Online));

    if (IsValid(NativePasswordTitle))
    {
        FString ActionLabel = TEXT("Unlock");
        if (Action == EPendingPasswordAction::PlayWorld) ActionLabel = TEXT("Play Protected World");
        else if (Action == EPendingPasswordAction::ExportGlb) ActionLabel = TEXT("Export GLB");
        else if (Action == EPendingPasswordAction::EditProperties) ActionLabel = TEXT("Edit World");
        NativePasswordTitle->SetText(FText::FromString(
            FString::Printf(TEXT("%s - %s"), bIsOnline ? TEXT("Online Authentication") : TEXT("Password Required"), *ActionLabel)));
    }
    if (IsValid(NativePasswordPrompt))
    {
        if (bIsOnline)
        {
            const FString ServerUrl = (Info && !Info->CryptoInfo.AuthServerUrl.IsEmpty())
                ? Info->CryptoInfo.AuthServerUrl
                : (Info ? Info->Config.WorldAuthServerUrl : FString());
            NativePasswordPrompt->SetText(FText::FromString(FString::Printf(
                TEXT("Enter your ID and password to authenticate over HTTPS and retrieve the decryption key.\nServer: %s"),
                ServerUrl.IsEmpty() ? TEXT("(not configured)") : *ServerUrl)));
        }
        else
        {
            NativePasswordPrompt->SetText(FText::FromString(
                TEXT("Enter the password to authenticate and unlock this .v3d archive.")));
        }
    }
    if (IsValid(NativeAuthUsernameInput))
    {
        NativeAuthUsernameInput->SetText(FText::GetEmpty());
        NativeAuthUsernameInput->SetVisibility(bIsOnline ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
    }
    if (IsValid(NativePasswordInput))
    {
        NativePasswordInput->SetText(FText::GetEmpty());
    }
    if (IsValid(NativePasswordError))
    {
        NativePasswordError->SetText(FText::GetEmpty());
        NativePasswordError->SetVisibility(ESlateVisibility::Collapsed);
    }
    if (IsValid(NativePasswordConfirmButton))
    {
        NativePasswordConfirmButton->SetIsEnabled(true);
    }
    if (IsValid(NativePasswordOverlay))
    {
        NativePasswordOverlay->SetVisibility(ESlateVisibility::Visible);
    }
}

void UWorldSelectionWidget::HandlePasswordConfirmClicked()
{
    if (bOnlineAuthInFlight) return;

    const FWorldCardMetadata* Info = CachedWorldMetadata.Find(PendingPasswordWorldKey);
    if (!Info)
    {
        HandlePasswordCancelClicked();
        return;
    }

    const FString EnteredPassword = IsValid(NativePasswordInput) ? NativePasswordInput->GetText().ToString() : FString();
    const bool bIsOnline = (Info->CryptoInfo.bHasCryptoBlock && Info->CryptoInfo.AuthMethod == V3D_AUTH_ONLINE)
        || (!Info->CryptoInfo.bHasCryptoBlock && Info->Config.WorldAuthMethod == EV3DWorldAuthMethod::Online);

    if (bIsOnline)
    {
        const FString EnteredUser = IsValid(NativeAuthUsernameInput)
            ? NativeAuthUsernameInput->GetText().ToString().TrimStartAndEnd()
            : FString();
        const FString ServerUrl = !Info->CryptoInfo.AuthServerUrl.IsEmpty()
            ? Info->CryptoInfo.AuthServerUrl
            : Info->Config.WorldAuthServerUrl;

        FV3DOnlineAuthRequest AuthReq;
        AuthReq.ServerUrl = ServerUrl;
        AuthReq.Username = EnteredUser;
        AuthReq.Password = EnteredPassword;
        AuthReq.ArchiveBuildId = Info->CryptoInfo.BuildId;
        AuthReq.KeyId = !Info->CryptoInfo.KeyId.IsEmpty() ? Info->CryptoInfo.KeyId : Info->Config.WorldAuthKeyId;
        AuthReq.PermissionMode = Info->CryptoInfo.PermissionMode;
        AuthReq.CryptoBlock = Info->CryptoInfo.CryptoBlock;
        AuthReq.bHasCryptoBlock = Info->CryptoInfo.bHasCryptoBlock;

        bOnlineAuthInFlight = true;
        if (IsValid(NativePasswordConfirmButton)) NativePasswordConfirmButton->SetIsEnabled(false);
        if (IsValid(NativePasswordError))
        {
            NativePasswordError->SetText(FText::FromString(TEXT("Authenticating securely over HTTPS...")));
            NativePasswordError->SetVisibility(ESlateVisibility::Visible);
        }

        const FString TargetKey = PendingPasswordWorldKey;
        const FString TargetArchivePath = Info->ArchivePath;
        const EPendingPasswordAction TargetAction = PendingPasswordAction;
        TWeakObjectPtr<UWorldSelectionWidget> WeakSelf(this);

        V3DOnlineAuth::AuthenticateAsync(AuthReq,
            [WeakSelf, TargetKey, TargetArchivePath, TargetAction](FV3DOnlineAuthResult&& Result)
            {
                UWorldSelectionWidget* Self = WeakSelf.Get();
                if (!IsValid(Self)) return;
                Self->bOnlineAuthInFlight = false;
                if (IsValid(Self->NativePasswordConfirmButton)) Self->NativePasswordConfirmButton->SetIsEnabled(true);

                if (!Result.bSuccess)
                {
                    if (IsValid(Self->NativePasswordError))
                    {
                        Self->NativePasswordError->SetText(FText::FromString(
                            Result.Error.IsEmpty() ? TEXT("Online authentication failed.") : Result.Error));
                        Self->NativePasswordError->SetVisibility(ESlateVisibility::Visible);
                    }
                    return;
                }

                FGWorldArchive::SetSessionDecryptionKey(TargetArchivePath, Result.DecryptionKey);
                Self->HandlePasswordCancelClicked();
                Self->ExecuteAuthorizedWorldAction(TargetKey, TargetAction);
            });
        return;
    }

    // Password authentication: verify against crypto block (PBKDF2-HMAC-SHA256) when present, else project.json hash.
    if (Info->CryptoInfo.bHasCryptoBlock)
    {
        TArray<uint8> DerivedKey;
        FString DeriveErr;
        if (!FGWorldArchive::DeriveAndVerifyPasswordKey(EnteredPassword, Info->CryptoInfo, DerivedKey, DeriveErr))
        {
            if (IsValid(NativePasswordError))
            {
                NativePasswordError->SetText(FText::FromString(
                    DeriveErr.IsEmpty() ? TEXT("Incorrect password. Please try again.") : DeriveErr));
                NativePasswordError->SetVisibility(ESlateVisibility::Visible);
            }
            return;
        }
        FGWorldArchive::SetSessionDecryptionKey(Info->ArchivePath, DerivedKey);
        v3d_secure_zero(DerivedKey.GetData(), static_cast<size_t>(DerivedKey.Num()));
    }
    else if (!V3DSimulatorProjectConfig::VerifyWorldPassword(Info->Config, EnteredPassword))
    {
        if (IsValid(NativePasswordError))
        {
            NativePasswordError->SetText(FText::FromString(TEXT("Incorrect password. Please try again.")));
            NativePasswordError->SetVisibility(ESlateVisibility::Visible);
        }
        return;
    }

    const FString TargetKey = PendingPasswordWorldKey;
    const EPendingPasswordAction TargetAction = PendingPasswordAction;
    HandlePasswordCancelClicked();
    ExecuteAuthorizedWorldAction(TargetKey, TargetAction);
}

void UWorldSelectionWidget::HandlePasswordCancelClicked()
{
    bOnlineAuthInFlight = false;
    PendingPasswordWorldKey.Reset();
    PendingPasswordAction = EPendingPasswordAction::None;
    if (IsValid(NativePasswordConfirmButton))
    {
        NativePasswordConfirmButton->SetIsEnabled(true);
    }
    if (IsValid(NativePasswordOverlay))
    {
        NativePasswordOverlay->SetVisibility(ESlateVisibility::Collapsed);
    }
}

void UWorldSelectionWidget::OpenExportExplorerForWorld(const FString& WorldKey)
{
    const FWorldCardMetadata* Info = CachedWorldMetadata.Find(WorldKey);
    if (!Info) return;

    ActiveExportWorldKey = WorldKey;
    const FString DefaultExportDir = FPaths::ConvertRelativePathToFull(
        FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), TEXT("Export")));
    FPlatformFileManager::Get().GetPlatformFile().CreateDirectoryTree(*DefaultExportDir);

    if (IsValid(NativeExplorerTitle))
    {
        NativeExplorerTitle->SetText(FText::FromString(FString::Printf(TEXT("Export GLB: %s"), *Info->DisplayName)));
    }
    if (IsValid(NativeExplorerFileName))
    {
        NativeExplorerFileName->SetText(FText::FromString(WorldKey + TEXT(".glb")));
    }

    PopulateExplorerDirectory(DefaultExportDir);
    if (IsValid(NativeExplorerOverlay))
    {
        NativeExplorerOverlay->SetVisibility(ESlateVisibility::Visible);
    }
}

void UWorldSelectionWidget::PopulateExplorerDirectory(const FString& DirectoryPath)
{
    FString NormalizedDir = FPaths::ConvertRelativePathToFull(DirectoryPath);
    FPaths::NormalizeDirectoryName(NormalizedDir);
    if (NormalizedDir.IsEmpty())
    {
        NormalizedDir = TEXT("/");
    }
    CurrentExplorerDir = NormalizedDir;

    if (IsValid(NativeExplorerPathText))
    {
        NativeExplorerPathText->SetText(FText::FromString(CurrentExplorerDir));
    }

    for (UMenuButtonWidget* Btn : GeneratedExplorerButtons)
    {
        if (IsValid(Btn))
        {
            Btn->OnButtonClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleExplorerDirEntryClicked);
        }
    }
    GeneratedExplorerButtons.Reset();
    if (!IsValid(NativeExplorerDirList))
    {
        return;
    }
    NativeExplorerDirList->ClearChildren();

    TArray<FString> SubDirs;
    const FString SearchPattern = FPaths::Combine(CurrentExplorerDir, TEXT("*"));
    IFileManager::Get().FindFiles(SubDirs, *SearchPattern, false, true);
    SubDirs.Sort([](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::IgnoreCase) < 0; });

    const bool bDarkMode = V3DHUDStyle::IsDarkMode(this);
    const V3DHUDStyle::FAuthoringPalette Palette = V3DHUDStyle::GetAuthoringPalette(bDarkMode);

    if (SubDirs.IsEmpty())
    {
        UTextBlock* EmptyLbl = WidgetTree->ConstructWidget<UTextBlock>();
        EmptyLbl->SetText(FText::FromString(TEXT("(No subfolders — click 'Export Here' to save in this folder)")));
        FSlateFontInfo F = EmptyLbl->GetFont();
        V3DHUDStyle::ApplyFont(F, FontObject, 17, 0);
        EmptyLbl->SetFont(F);
        EmptyLbl->SetColorAndOpacity(FSlateColor(Palette.Muted));
        if (UVerticalBoxSlot* S = NativeExplorerDirList->AddChildToVerticalBox(EmptyLbl))
        {
            S->SetPadding(FMargin(8.f, 12.f));
        }
        return;
    }

    for (const FString& SubDir : SubDirs)
    {
        if (SubDir.StartsWith(TEXT("."))) continue; // skip hidden dot-directories
        const FString FullChildPath = FPaths::Combine(CurrentExplorerDir, SubDir);
        UMenuButtonWidget* DirBtn = Cast<UMenuButtonWidget>(UUserWidget::CreateWidgetInstance(*this, UMenuButtonWidget::StaticClass(), NAME_None));
        if (!IsValid(DirBtn)) continue;
        DirBtn->ButtonMinSize = FVector2D(420.f, 40.f);
        DirBtn->ContentPadding = FMargin(12.f, 4.f);
        DirBtn->FontObject = FontObject;
        DirBtn->FontOutlineSize = 0;
        DirBtn->ApplyButtonTheme(Palette.Text, Palette.Input, Palette.Hover, 18, 40.f);
        DirBtn->ConfigureButton(FullChildPath, FString::Printf(TEXT("[Folder]  %s"), *SubDir));
        DirBtn->OnButtonClicked.AddUniqueDynamic(this, &UWorldSelectionWidget::HandleExplorerDirEntryClicked);
        if (UVerticalBoxSlot* S = NativeExplorerDirList->AddChildToVerticalBox(DirBtn))
        {
            S->SetPadding(FMargin(0.f, 3.f));
        }
        GeneratedExplorerButtons.Add(DirBtn);
    }
}

void UWorldSelectionWidget::HandleExplorerDirEntryClicked(const FString& EntryKey)
{
    if (!EntryKey.IsEmpty())
    {
        PopulateExplorerDirectory(EntryKey);
    }
}

void UWorldSelectionWidget::HandleExplorerUpClicked()
{
    const FString ParentDir = FPaths::GetPath(CurrentExplorerDir);
    if (!ParentDir.IsEmpty() && ParentDir != CurrentExplorerDir)
    {
        PopulateExplorerDirectory(ParentDir);
    }
    else
    {
        PopulateExplorerDirectory(TEXT("/"));
    }
}

void UWorldSelectionWidget::HandleExplorerExportsShortcutClicked()
{
    const FString Dir = FPaths::ConvertRelativePathToFull(FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), TEXT("Export")));
    FPlatformFileManager::Get().GetPlatformFile().CreateDirectoryTree(*Dir);
    PopulateExplorerDirectory(Dir);
}

void UWorldSelectionWidget::HandleExplorerDesktopShortcutClicked()
{
    const FString UserDocs = FPlatformProcess::UserDir();
    const FString HomeDir = FPaths::GetPath(FPaths::ConvertRelativePathToFull(UserDocs).LeftChop(1));
    const FString DesktopDir = FPaths::Combine(HomeDir, TEXT("Desktop"));
    if (FPlatformFileManager::Get().GetPlatformFile().DirectoryExists(*DesktopDir))
    {
        PopulateExplorerDirectory(DesktopDir);
    }
    else
    {
        PopulateExplorerDirectory(UserDocs);
    }
}

void UWorldSelectionWidget::HandleExplorerDocsShortcutClicked()
{
    PopulateExplorerDirectory(FPlatformProcess::UserDir());
}

void UWorldSelectionWidget::HandleExplorerConfirmClicked()
{
    if (ActiveExportWorldKey.IsEmpty())
    {
        HandleExplorerCancelClicked();
        return;
    }

    FString FileName = IsValid(NativeExplorerFileName)
        ? NativeExplorerFileName->GetText().ToString().TrimStartAndEnd()
        : (ActiveExportWorldKey + TEXT(".glb"));
    if (FileName.IsEmpty())
    {
        FileName = ActiveExportWorldKey + TEXT(".glb");
    }
    FileName = FPaths::GetCleanFilename(FileName);
    if (!FileName.EndsWith(TEXT(".glb"), ESearchCase::IgnoreCase))
    {
        FileName += TEXT(".glb");
    }

    const FString TargetKey = ActiveExportWorldKey;
    const FString OutputGlbPath = FPaths::Combine(CurrentExplorerDir, FileName);
    HandleExplorerCancelClicked();
    StartGlbExportForWorldToPath(TargetKey, OutputGlbPath);
}

void UWorldSelectionWidget::HandleExplorerCancelClicked()
{
    ActiveExportWorldKey.Reset();
    if (IsValid(NativeExplorerOverlay))
    {
        NativeExplorerOverlay->SetVisibility(ESlateVisibility::Collapsed);
    }
}

void UWorldSelectionWidget::StartGlbExportForWorldToPath(const FString& WorldKey, const FString& OutputGlbPath)
{
    const FWorldCardMetadata* Info = CachedWorldMetadata.Find(WorldKey);
    if (!Info) return;

    bExportInProgress = true;
    const FString ArchivePath = Info->ArchivePath;
    const TWeakObjectPtr<UWorldSelectionWidget> WeakThis(this);

    FSafeFileIO::RunTrackedWorker([WeakThis, ArchivePath, OutputGlbPath]()
    {
        FV3DGlbExportSummary Summary;
        FString Error;
        const bool bOk = FV3DToGlbExporter::ExportArchiveToGlb(ArchivePath, OutputGlbPath, Summary, Error);
        FSafeFileIO::DispatchTrackedGameThread([WeakThis, bOk, OutputGlbPath, Summary, Error]()
        {
            UWorldSelectionWidget* Self = WeakThis.Get();
            if (!IsValid(Self)) return;
            Self->bExportInProgress = false;
            if (bOk)
            {
                const FString Msg = FString::Printf(
                    TEXT("Exported .v3d world to GLB successfully.\n\nPath: %s\nModels: %d  |  Meshes: %d  |  Materials: %d  |  Textures: %d\nSize: %s"),
                    *OutputGlbPath,
                    Summary.ExportedModels,
                    Summary.ExportedMeshes,
                    Summary.ExportedMaterials,
                    Summary.ExportedTextures,
                    *V3DWorldSelectionPrivate::FormatByteSize(Summary.OutputBytes));
                Self->ShowWarningDialog(TEXT("GLB Export Complete"), Msg);
            }
            else
            {
                Self->ShowWarningDialog(TEXT("GLB Export Failed"), Error.IsEmpty() ? TEXT("Unknown export error.") : Error);
            }
        });
    });
}

void UWorldSelectionWidget::BuildNativeLayout()
{
    SetIsFocusable(true);
    NativeWorldPanel = AddPanel(PanelSize, FVector2D::ZeroVector);
    UOverlay* PanelRoot = WidgetTree->ConstructWidget<UOverlay>();
    NativeWorldPanel->SetContent(PanelRoot);
    UVerticalBox* Box = WidgetTree->ConstructWidget<UVerticalBox>();
    if (UOverlaySlot* BoxSlot = PanelRoot->AddChildToOverlay(Box))
    {
        BoxSlot->SetHorizontalAlignment(HAlign_Fill);
        BoxSlot->SetVerticalAlignment(VAlign_Fill);
    }

    UOverlay* Header = WidgetTree->ConstructWidget<UOverlay>();
    Box->AddChildToVerticalBox(Header);
    UTextBlock* Title = AddText(Header, NSLOCTEXT("V3DMenu", "V3DWorldsTitle", "V3D Worlds"), true);
    Title->SetAutoWrapText(false);
    Title->SetJustification(ETextJustify::Center);
    UOverlaySlot* TitleSlot = Cast<UOverlaySlot>(Title->Slot);
    TitleSlot->SetHorizontalAlignment(HAlign_Center);
    TitleSlot->SetVerticalAlignment(VAlign_Top);

    auto AddNavigation = [this, Header](const FText& Text, bool bRight)
    {
        UButton* Button = AddButton(Header, Text);
        if (UWidget* ParentWidget = Button ? Button->GetParent() : nullptr)
            if (UOverlaySlot* OverlaySlot = Cast<UOverlaySlot>(ParentWidget->Slot))
            {
                OverlaySlot->SetPadding(bRight ? FMargin(0.0f, 0.0f, 32.0f, 0.0f) : FMargin(32.0f, 0.0f, 0.0f, 0.0f));
                OverlaySlot->SetHorizontalAlignment(bRight ? HAlign_Right : HAlign_Left);
                OverlaySlot->SetVerticalAlignment(VAlign_Center);
            }
        if (UWidget* ContentWidget = Button ? Button->GetContent() : nullptr)
            if (UButtonSlot* ContentSlot = Cast<UButtonSlot>(ContentWidget->Slot))
                ContentSlot->SetPadding(FMargin(18.0f, 12.0f));
        if (UTextBlock* Label = Cast<UTextBlock>(Button->GetContent()))
        {
            Label->SetMinDesiredWidth(160.0f);
            Label->SetAutoWrapText(false);
        }
        return Button;
    };
    NativeWorldBack = AddNavigation(NSLOCTEXT("V3DMenu", "Back", "Back"), false);
    NativeWorldRefresh = AddNavigation(NSLOCTEXT("V3DMenu", "Refresh", "Refresh"), true);

    UScrollBox* Scroll = WidgetTree->ConstructWidget<UScrollBox>(UScrollBox::StaticClass(), TEXT("NativeWorldList"));
    V3DHUDStyle::ConfigureScrollBox(Scroll, 3.0f);
    NativeWorldList = Scroll;
    NativeWorldEmpty = AddText(Scroll, NSLOCTEXT("V3DMenu", "NoWorlds", "No built worlds (.v3d) found in V3Ds. Build a World project in Editor, then refresh this list."));
#if WITH_EDITOR
    NativeWorldEmpty->SetVisibility(IsDesignTime() ? ESlateVisibility::Collapsed : ESlateVisibility::HitTestInvisible);
#else
    NativeWorldEmpty->SetVisibility(ESlateVisibility::HitTestInvisible);
#endif
    UVerticalBoxSlot* ListSlot = Box->AddChildToVerticalBox(Scroll);
    ListSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));

    // Helper to construct a centered modal overlay + rounded card
    auto CreateModal = [this, PanelRoot](const float CardWidth, TObjectPtr<UBorder>& OutOverlay, TObjectPtr<UBorder>& OutCard) -> UVerticalBox*
    {
        OutOverlay = WidgetTree->ConstructWidget<UBorder>();
        OutOverlay->SetBrushColor(FLinearColor(0.0f, 0.0f, 0.0f, 0.60f));
        OutOverlay->SetVisibility(ESlateVisibility::Collapsed);
        if (UOverlaySlot* OverlaySlot = PanelRoot->AddChildToOverlay(OutOverlay))
        {
            OverlaySlot->SetHorizontalAlignment(HAlign_Fill);
            OverlaySlot->SetVerticalAlignment(VAlign_Fill);
        }
        USizeBox* CardSize = WidgetTree->ConstructWidget<USizeBox>();
        CardSize->SetWidthOverride(CardWidth);
        OutOverlay->SetContent(CardSize);
        if (UBorderSlot* ContentSlot = Cast<UBorderSlot>(CardSize->Slot))
        {
            ContentSlot->SetHorizontalAlignment(HAlign_Center);
            ContentSlot->SetVerticalAlignment(VAlign_Center);
        }
        OutCard = WidgetTree->ConstructWidget<UBorder>();
        OutCard->SetPadding(FMargin(32.0f, 26.0f));
        CardSize->SetContent(OutCard);
        UVerticalBox* VBox = WidgetTree->ConstructWidget<UVerticalBox>();
        OutCard->SetContent(VBox);
        return VBox;
    };

    // 1. Warning / Info Modal
    {
        UVerticalBox* WarnBox = CreateModal(780.0f, NativeWarningOverlay, NativeWarningCard);
        NativeWarningTitle = AddText(WarnBox, FText::FromString(TEXT("Notice")), true);
        NativeWarningTitle->SetAutoWrapText(true);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativeWarningTitle->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 14.f));

        NativeWarningMessage = AddText(WarnBox, FText::GetEmpty(), false);
        NativeWarningMessage->SetAutoWrapText(true);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativeWarningMessage->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 22.f));

        NativeWarningOkButton = AddButton(WarnBox, FText::FromString(TEXT("OK")));
        if (UWidget* P = NativeWarningOkButton ? NativeWarningOkButton->GetParent() : nullptr)
            if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(P->Slot)) S->SetHorizontalAlignment(HAlign_Right);
    }

    // 2. Basic World Property Edit Modal
    {
        UVerticalBox* EditBox = CreateModal(660.0f, NativeEditOverlay, NativeEditCard);
        NativeEditTitle = AddText(EditBox, FText::FromString(TEXT("Edit World Properties")), true);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativeEditTitle->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 16.f));

        auto AddFieldRow = [this, EditBox](const FString& LabelText, UWidget* Control)
        {
            UHorizontalBox* Row = WidgetTree->ConstructWidget<UHorizontalBox>();
            if (UVerticalBoxSlot* RS = EditBox->AddChildToVerticalBox(Row)) RS->SetPadding(FMargin(0.f, 6.f));
            USizeBox* LabelBox = WidgetTree->ConstructWidget<USizeBox>();
            LabelBox->SetWidthOverride(220.f);
            UTextBlock* Lbl = AddText(LabelBox, FText::FromString(LabelText), false);
            if (UHorizontalBoxSlot* LS = Row->AddChildToHorizontalBox(LabelBox)) LS->SetVerticalAlignment(VAlign_Center);
            if (UHorizontalBoxSlot* CS = Row->AddChildToHorizontalBox(Control))
            {
                CS->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
                CS->SetVerticalAlignment(VAlign_Center);
            }
            (void)Lbl;
        };

        NativeEditWorldName = WidgetTree->ConstructWidget<UEditableTextBox>();
        AddFieldRow(TEXT("World Name"), NativeEditWorldName);

        NativeEditPlayMode = WidgetTree->ConstructWidget<UComboBoxString>();
        NativeEditPlayMode->AddOption(TEXT("Default"));
        NativeEditPlayMode->AddOption(TEXT("Creator"));
        NativeEditPlayMode->AddOption(TEXT("RealLife"));
        NativeEditPlayMode->SetSelectedOption(TEXT("Default"));
        AddFieldRow(TEXT("Play Mode"), NativeEditPlayMode);

        auto MakeToggleCheckBox = [&](const TCHAR* RowLabel, TObjectPtr<UCheckBox>& OutBox, TObjectPtr<UTextBlock>& OutLabel)
        {
            OutBox = WidgetTree->ConstructWidget<UCheckBox>();
            OutLabel = WidgetTree->ConstructWidget<UTextBlock>();
            OutLabel->SetText(FText::FromString(TEXT("Disabled")));
            OutBox->SetContent(OutLabel);
            OutBox->OnCheckStateChanged.AddUniqueDynamic(this, &UWorldSelectionWidget::HandleEditToggleChanged);
            AddFieldRow(RowLabel, OutBox);
        };

        MakeToggleCheckBox(TEXT("Cheats"), NativeEditCheats, NativeEditCheatsLabel);
        MakeToggleCheckBox(TEXT("Creative Ragdoll"), NativeEditCreativeRagdoll, NativeEditCreativeRagdollLabel);
        MakeToggleCheckBox(TEXT("Lua Print To Chat"), NativeEditLuaPrintToChat, NativeEditLuaPrintToChatLabel);
        MakeToggleCheckBox(TEXT("Project Assets"), NativeEditAllowProjectAssets, NativeEditAllowProjectAssetsLabel);

        NativeEditTimeSpeed = WidgetTree->ConstructWidget<UEditableTextBox>();
        AddFieldRow(TEXT("Time Speed"), NativeEditTimeSpeed);

        NativeEditMaxHealth = WidgetTree->ConstructWidget<UEditableTextBox>();
        AddFieldRow(TEXT("Max Health"), NativeEditMaxHealth);

        NativeEditPlayerMass = WidgetTree->ConstructWidget<UEditableTextBox>();
        AddFieldRow(TEXT("Player Mass (kg)"), NativeEditPlayerMass);

        NativeEditPlayerStrength = WidgetTree->ConstructWidget<UEditableTextBox>();
        AddFieldRow(TEXT("Player Strength"), NativeEditPlayerStrength);

        UHorizontalBox* ActionRow = WidgetTree->ConstructWidget<UHorizontalBox>();
        if (UVerticalBoxSlot* AS = EditBox->AddChildToVerticalBox(ActionRow))
        {
            AS->SetPadding(FMargin(0.f, 18.f, 0.f, 0.f));
            AS->SetHorizontalAlignment(HAlign_Right);
        }
        NativeEditCancelButton = AddButton(ActionRow, FText::FromString(TEXT("Cancel")));
        if (UWidget* P = NativeEditCancelButton ? NativeEditCancelButton->GetParent() : nullptr)
            if (UHorizontalBoxSlot* HS = Cast<UHorizontalBoxSlot>(P->Slot)) HS->SetPadding(FMargin(0.f, 0.f, 10.f, 0.f));
        NativeEditSaveButton = AddButton(ActionRow, FText::FromString(TEXT("Save")));
    }

    // 3. Password Prompt Modal
    {
        UVerticalBox* PwBox = CreateModal(580.0f, NativePasswordOverlay, NativePasswordCard);
        NativePasswordTitle = AddText(PwBox, FText::FromString(TEXT("Password Required")), true);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativePasswordTitle->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 12.f));

        NativePasswordPrompt = AddText(PwBox, FText::FromString(TEXT("Enter password to unlock this world.")), false);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativePasswordPrompt->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 14.f));

        NativeAuthUsernameInput = WidgetTree->ConstructWidget<UEditableTextBox>();
        NativeAuthUsernameInput->SetHintText(FText::FromString(TEXT("User ID")));
        NativeAuthUsernameInput->SetVisibility(ESlateVisibility::Collapsed);
        if (UVerticalBoxSlot* S = PwBox->AddChildToVerticalBox(NativeAuthUsernameInput)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 8.f));

        NativePasswordInput = WidgetTree->ConstructWidget<UEditableTextBox>();
        NativePasswordInput->SetHintText(FText::FromString(TEXT("Password")));
        NativePasswordInput->SetIsPassword(true);
        if (UVerticalBoxSlot* S = PwBox->AddChildToVerticalBox(NativePasswordInput)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 10.f));

        NativePasswordError = AddText(PwBox, FText::GetEmpty(), false);
        NativePasswordError->SetVisibility(ESlateVisibility::Collapsed);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativePasswordError->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 14.f));

        UHorizontalBox* PwButtons = WidgetTree->ConstructWidget<UHorizontalBox>();
        if (UVerticalBoxSlot* S = PwBox->AddChildToVerticalBox(PwButtons))
        {
            S->SetHorizontalAlignment(HAlign_Right);
            S->SetPadding(FMargin(0.f, 8.f, 0.f, 0.f));
        }
        NativePasswordCancelButton = AddButton(PwButtons, FText::FromString(TEXT("Cancel")));
        if (UWidget* P = NativePasswordCancelButton ? NativePasswordCancelButton->GetParent() : nullptr)
            if (UHorizontalBoxSlot* HS = Cast<UHorizontalBoxSlot>(P->Slot)) HS->SetPadding(FMargin(0.f, 0.f, 10.f, 0.f));
        NativePasswordConfirmButton = AddButton(PwButtons, FText::FromString(TEXT("Confirm")));
    }

    // 4. In-Game File Explorer Modal (for GLB Export destination)
    {
        UVerticalBox* ExpBox = CreateModal(820.0f, NativeExplorerOverlay, NativeExplorerCard);
        NativeExplorerTitle = AddText(ExpBox, FText::FromString(TEXT("Export GLB")), true);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativeExplorerTitle->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 8.f));

        NativeExplorerPathText = AddText(ExpBox, FText::FromString(TEXT("/")), false);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativeExplorerPathText->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 10.f));

        UHorizontalBox* NavRow = WidgetTree->ConstructWidget<UHorizontalBox>();
        if (UVerticalBoxSlot* S = ExpBox->AddChildToVerticalBox(NavRow)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 10.f));
        auto AddNavBtn = [this, NavRow](const FString& Label) -> UButton*
        {
            UButton* Btn = AddButton(NavRow, FText::FromString(Label));
            if (UWidget* P = Btn ? Btn->GetParent() : nullptr)
                if (UHorizontalBoxSlot* HS = Cast<UHorizontalBoxSlot>(P->Slot)) HS->SetPadding(FMargin(0.f, 0.f, 8.f, 0.f));
            return Btn;
        };
        NativeExplorerUpButton = AddNavBtn(TEXT("Up (..)"));
        NativeExplorerExportsButton = AddNavBtn(TEXT("Export"));
        NativeExplorerDesktopButton = AddNavBtn(TEXT("Desktop"));
        NativeExplorerDocsButton = AddNavBtn(TEXT("Documents"));

        USizeBox* DirScrollSize = WidgetTree->ConstructWidget<USizeBox>();
        DirScrollSize->SetHeightOverride(300.f);
        if (UVerticalBoxSlot* S = ExpBox->AddChildToVerticalBox(DirScrollSize)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 12.f));
        NativeExplorerDirScroll = WidgetTree->ConstructWidget<UScrollBox>();
        V3DHUDStyle::ConfigureScrollBox(NativeExplorerDirScroll, 3.0f);
        DirScrollSize->SetContent(NativeExplorerDirScroll);
        NativeExplorerDirList = WidgetTree->ConstructWidget<UVerticalBox>();
        NativeExplorerDirScroll->AddChild(NativeExplorerDirList);

        UHorizontalBox* FileRow = WidgetTree->ConstructWidget<UHorizontalBox>();
        if (UVerticalBoxSlot* S = ExpBox->AddChildToVerticalBox(FileRow)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 14.f));
        USizeBox* FileLblBox = WidgetTree->ConstructWidget<USizeBox>();
        FileLblBox->SetWidthOverride(140.f);
        AddText(FileLblBox, FText::FromString(TEXT("File Name")), false);
        if (UHorizontalBoxSlot* LS = FileRow->AddChildToHorizontalBox(FileLblBox)) LS->SetVerticalAlignment(VAlign_Center);
        NativeExplorerFileName = WidgetTree->ConstructWidget<UEditableTextBox>();
        if (UHorizontalBoxSlot* FS = FileRow->AddChildToHorizontalBox(NativeExplorerFileName))
        {
            FS->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            FS->SetVerticalAlignment(VAlign_Center);
        }

        UHorizontalBox* ActionRow = WidgetTree->ConstructWidget<UHorizontalBox>();
        if (UVerticalBoxSlot* S = ExpBox->AddChildToVerticalBox(ActionRow)) S->SetHorizontalAlignment(HAlign_Right);
        NativeExplorerCancelButton = AddButton(ActionRow, FText::FromString(TEXT("Cancel")));
        if (UWidget* P = NativeExplorerCancelButton ? NativeExplorerCancelButton->GetParent() : nullptr)
            if (UHorizontalBoxSlot* HS = Cast<UHorizontalBoxSlot>(P->Slot)) HS->SetPadding(FMargin(0.f, 0.f, 10.f, 0.f));
        NativeExplorerConfirmButton = AddButton(ActionRow, FText::FromString(TEXT("Export Here")));
    }

    // 5. 2-Step Irreversible World Delete Confirmation Modal
    {
        UVerticalBox* DelBox = CreateModal(660.0f, NativeDeleteOverlay, NativeDeleteCard);
        NativeDeleteTitle = AddText(DelBox, FText::FromString(TEXT("Delete World Warning")), true);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativeDeleteTitle->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 14.f));

        NativeDeleteMessage = AddText(DelBox, FText::GetEmpty(), false);
        NativeDeleteMessage->SetAutoWrapText(true);
        if (UVerticalBoxSlot* S = Cast<UVerticalBoxSlot>(NativeDeleteMessage->Slot)) S->SetPadding(FMargin(0.f, 0.f, 0.f, 22.f));

        UHorizontalBox* DelButtons = WidgetTree->ConstructWidget<UHorizontalBox>();
        if (UVerticalBoxSlot* S = DelBox->AddChildToVerticalBox(DelButtons))
        {
            S->SetHorizontalAlignment(HAlign_Right);
            S->SetPadding(FMargin(0.f, 6.f, 0.f, 0.f));
        }
        NativeDeleteCancelButton = AddButton(DelButtons, FText::FromString(TEXT("Cancel")));
        if (UWidget* P = NativeDeleteCancelButton ? NativeDeleteCancelButton->GetParent() : nullptr)
            if (UHorizontalBoxSlot* HS = Cast<UHorizontalBoxSlot>(P->Slot)) HS->SetPadding(FMargin(0.f, 0.f, 12.f, 0.f));
        NativeDeleteConfirmButton = AddButton(DelButtons, FText::FromString(TEXT("Continue")));
    }
}

void UWorldSelectionWidget::ApplyNativeStyle()
{
    Super::ApplyNativeStyle();
    const bool bDarkMode = V3DHUDStyle::IsDarkMode(this);
    const V3DHUDStyle::FAuthoringPalette Palette = V3DHUDStyle::GetAuthoringPalette(bDarkMode);
    const FLinearColor CardOutline = bDarkMode
        ? FLinearColor(0.22f, 0.28f, 0.38f, 0.85f)
        : FLinearColor(0.72f, 0.78f, 0.86f, 0.90f);

    (void)CardOutline;
    if (IsValid(NativeWarningOverlay)) NativeWarningOverlay->SetBrushColor(Palette.ModalScrim);
    if (IsValid(NativeEditOverlay)) NativeEditOverlay->SetBrushColor(Palette.ModalScrim);
    if (IsValid(NativePasswordOverlay)) NativePasswordOverlay->SetBrushColor(Palette.ModalScrim);
    if (IsValid(NativeExplorerOverlay)) NativeExplorerOverlay->SetBrushColor(Palette.ModalScrim);
    if (IsValid(NativeDeleteOverlay)) NativeDeleteOverlay->SetBrushColor(Palette.ModalScrim);

    if (IsValid(NativeWarningCard)) V3DHUDStyle::ApplyPanelStyle(*NativeWarningCard, Palette.Panel, FVector4(10.f, 10.f, 10.f, 10.f), FLinearColor::Transparent, 0.f);
    if (IsValid(NativeEditCard)) V3DHUDStyle::ApplyPanelStyle(*NativeEditCard, Palette.Panel, FVector4(10.f, 10.f, 10.f, 10.f), FLinearColor::Transparent, 0.f);
    if (IsValid(NativePasswordCard)) V3DHUDStyle::ApplyPanelStyle(*NativePasswordCard, Palette.Panel, FVector4(10.f, 10.f, 10.f, 10.f), FLinearColor::Transparent, 0.f);
    if (IsValid(NativeExplorerCard)) V3DHUDStyle::ApplyPanelStyle(*NativeExplorerCard, Palette.Panel, FVector4(10.f, 10.f, 10.f, 10.f), FLinearColor::Transparent, 0.f);
    if (IsValid(NativeDeleteCard)) V3DHUDStyle::ApplyPanelStyle(*NativeDeleteCard, Palette.Panel, FVector4(10.f, 10.f, 10.f, 10.f), FLinearColor::Transparent, 0.f);

    auto StyleModalHeading = [this, &Palette](UTextBlock* Heading, const FLinearColor& Color)
    {
        if (!IsValid(Heading)) return;
        FSlateFontInfo F = Heading->GetFont();
        V3DHUDStyle::ApplyFontWithWeight(F, FontObject, 32, true, Color);
        Heading->SetFont(F);
        Heading->SetColorAndOpacity(FSlateColor(Color));
    };
    StyleModalHeading(NativeWarningTitle, Palette.Selection);
    StyleModalHeading(NativeEditTitle, Palette.Text);
    StyleModalHeading(NativePasswordTitle, Palette.Text);

    if (IsValid(NativeWarningMessage))
    {
        FSlateFontInfo F = NativeWarningMessage->GetFont();
        V3DHUDStyle::ApplyFont(F, FontObject, 20, 0);
        NativeWarningMessage->SetFont(F);
        NativeWarningMessage->SetColorAndOpacity(FSlateColor(Palette.Text));
    }
    if (IsValid(NativePasswordPrompt))
    {
        FSlateFontInfo F = NativePasswordPrompt->GetFont();
        V3DHUDStyle::ApplyFont(F, FontObject, 19, 0);
        NativePasswordPrompt->SetFont(F);
        NativePasswordPrompt->SetColorAndOpacity(FSlateColor(Palette.Muted));
    }
    if (IsValid(NativePasswordError))
    {
        FSlateFontInfo F = NativePasswordError->GetFont();
        V3DHUDStyle::ApplyFont(F, FontObject, 18, 0);
        NativePasswordError->SetFont(F);
        NativePasswordError->SetColorAndOpacity(FSlateColor(FLinearColor(0.92f, 0.28f, 0.24f, 1.0f)));
    }

    StyleModalHeading(NativeExplorerTitle, Palette.Text);
    StyleModalHeading(NativeDeleteTitle, Palette.Text);
    if (IsValid(NativeDeleteMessage))
    {
        FSlateFontInfo F = NativeDeleteMessage->GetFont();
        V3DHUDStyle::ApplyFont(F, FontObject, 20, 0);
        NativeDeleteMessage->SetFont(F);
        NativeDeleteMessage->SetColorAndOpacity(FSlateColor(Palette.Text));
    }
    if (DeleteConfirmStage > 0)
    {
        UpdateDeleteConfirmModalContent();
    }
    if (IsValid(NativeExplorerPathText))
    {
        FSlateFontInfo F = NativeExplorerPathText->GetFont();
        V3DHUDStyle::ApplyFont(F, FontObject, 16, 0);
        NativeExplorerPathText->SetFont(F);
        NativeExplorerPathText->SetColorAndOpacity(FSlateColor(Palette.Muted));
    }
    if (IsValid(NativeEditWorldName)) V3DHUDStyle::ApplyEditableTextBox(*NativeEditWorldName, Palette, FontObject, 20, 0);
    if (IsValid(NativeEditTimeSpeed)) V3DHUDStyle::ApplyEditableTextBox(*NativeEditTimeSpeed, Palette, FontObject, 20, 0);
    if (IsValid(NativeEditMaxHealth)) V3DHUDStyle::ApplyEditableTextBox(*NativeEditMaxHealth, Palette, FontObject, 20, 0);
    if (IsValid(NativeEditPlayerMass)) V3DHUDStyle::ApplyEditableTextBox(*NativeEditPlayerMass, Palette, FontObject, 20, 0);
    if (IsValid(NativeEditPlayerStrength)) V3DHUDStyle::ApplyEditableTextBox(*NativeEditPlayerStrength, Palette, FontObject, 20, 0);
    if (IsValid(NativePasswordInput)) V3DHUDStyle::ApplyEditableTextBox(*NativePasswordInput, Palette, FontObject, 20, 0);
    if (IsValid(NativeExplorerFileName)) V3DHUDStyle::ApplyEditableTextBox(*NativeExplorerFileName, Palette, FontObject, 20, 0);
    if (IsValid(NativeEditPlayMode)) V3DHUDStyle::ApplyComboBox(*NativeEditPlayMode, Palette, bDarkMode);
    if (IsValid(NativeEditCheats)) V3DHUDStyle::ApplyCheckBox(*NativeEditCheats, Palette, FontObject, 18, 0);
    if (IsValid(NativeEditCreativeRagdoll)) V3DHUDStyle::ApplyCheckBox(*NativeEditCreativeRagdoll, Palette, FontObject, 18, 0);
    if (IsValid(NativeEditLuaPrintToChat)) V3DHUDStyle::ApplyCheckBox(*NativeEditLuaPrintToChat, Palette, FontObject, 18, 0);
    if (IsValid(NativeEditAllowProjectAssets)) V3DHUDStyle::ApplyCheckBox(*NativeEditAllowProjectAssets, Palette, FontObject, 18, 0);
}

void UWorldSelectionWidget::BindNativeWidgets()
{
    if (!IsUsingNativeLayout()) return;
    SetSelectionListPanel(NativeWorldList);
    SetBackButton(NativeWorldBack);
    SetRefreshButton(NativeWorldRefresh);
#if WITH_EDITOR
    if (!IsDesignTime())
#endif
    {
        if (IsValid(NativeWarningOkButton))
        {
            NativeWarningOkButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HideWarningDialog);
            NativeWarningOkButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HideWarningDialog);
        }
        if (IsValid(NativeEditSaveButton))
        {
            NativeEditSaveButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleEditSaveClicked);
            NativeEditSaveButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleEditSaveClicked);
        }
        if (IsValid(NativeEditCancelButton))
        {
            NativeEditCancelButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleEditCancelClicked);
            NativeEditCancelButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleEditCancelClicked);
        }
        if (IsValid(NativePasswordConfirmButton))
        {
            NativePasswordConfirmButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandlePasswordConfirmClicked);
            NativePasswordConfirmButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandlePasswordConfirmClicked);
        }
        if (IsValid(NativePasswordCancelButton))
        {
            NativePasswordCancelButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandlePasswordCancelClicked);
            NativePasswordCancelButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandlePasswordCancelClicked);
        }
        if (IsValid(NativeExplorerUpButton))
        {
            NativeExplorerUpButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleExplorerUpClicked);
            NativeExplorerUpButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleExplorerUpClicked);
        }
        if (IsValid(NativeExplorerExportsButton))
        {
            NativeExplorerExportsButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleExplorerExportsShortcutClicked);
            NativeExplorerExportsButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleExplorerExportsShortcutClicked);
        }
        if (IsValid(NativeExplorerDesktopButton))
        {
            NativeExplorerDesktopButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleExplorerDesktopShortcutClicked);
            NativeExplorerDesktopButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleExplorerDesktopShortcutClicked);
        }
        if (IsValid(NativeExplorerDocsButton))
        {
            NativeExplorerDocsButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleExplorerDocsShortcutClicked);
            NativeExplorerDocsButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleExplorerDocsShortcutClicked);
        }
        if (IsValid(NativeExplorerConfirmButton))
        {
            NativeExplorerConfirmButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleExplorerConfirmClicked);
            NativeExplorerConfirmButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleExplorerConfirmClicked);
        }
        if (IsValid(NativeExplorerCancelButton))
        {
            NativeExplorerCancelButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleExplorerCancelClicked);
            NativeExplorerCancelButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleExplorerCancelClicked);
        }
        if (IsValid(NativeDeleteConfirmButton))
        {
            NativeDeleteConfirmButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleDeleteModalConfirmClicked);
            NativeDeleteConfirmButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleDeleteModalConfirmClicked);
        }
        if (IsValid(NativeDeleteCancelButton))
        {
            NativeDeleteCancelButton->OnClicked.RemoveDynamic(this, &UWorldSelectionWidget::HandleDeleteModalCancelClicked);
            NativeDeleteCancelButton->OnClicked.AddDynamic(this, &UWorldSelectionWidget::HandleDeleteModalCancelClicked);
        }
    }
}

void UWorldSelectionWidget::ShowWarningDialog(const FString& InTitle, const FString& InMessage)
{
    SetIsEnabled(true);
    if (IsValid(NativeWarningTitle))
    {
        NativeWarningTitle->SetText(FText::FromString(InTitle));
    }
    if (IsValid(NativeWarningMessage))
    {
        NativeWarningMessage->SetText(FText::FromString(InMessage));
    }
    if (IsValid(NativeWarningOverlay))
    {
        NativeWarningOverlay->SetVisibility(ESlateVisibility::Visible);
    }
}

void UWorldSelectionWidget::HideWarningDialog()
{
    if (IsValid(NativeWarningOverlay))
    {
        NativeWarningOverlay->SetVisibility(ESlateVisibility::Collapsed);
    }
    SetIsEnabled(true);
}


bool UWorldSelectionWidget::IsDeleteDialogVisible() const
{
    return IsValid(NativeDeleteOverlay)
        && NativeDeleteOverlay->GetVisibility() != ESlateVisibility::Collapsed
        && NativeDeleteOverlay->GetVisibility() != ESlateVisibility::Hidden;
}

bool UWorldSelectionWidget::HandleEscapeOrBackInput()
{
    if (IsWarningDialogVisible())
    {
        HideWarningDialog();
        return true;
    }
    if (IsDeleteDialogVisible())
    {
        HideDeleteConfirmModal();
        return true;
    }
    if (IsPasswordDialogVisible())
    {
        HandlePasswordCancelClicked();
        return true;
    }
    if (IsEditDialogVisible())
    {
        HandleEditCancelClicked();
        return true;
    }
    if (IsExplorerDialogVisible())
    {
        HandleExplorerCancelClicked();
        return true;
    }
    return false;
}

void UWorldSelectionWidget::OpenDeleteConfirmModal(const FString& WorldKey, const FString& DisplayName)
{
    PendingDeleteWorldKey = WorldKey;
    PendingDeleteWorldDisplayName = DisplayName.IsEmpty() ? WorldKey : DisplayName;
    DeleteConfirmStage = 1;
    UpdateDeleteConfirmModalContent();
    if (IsValid(NativeDeleteOverlay))
    {
        NativeDeleteOverlay->SetVisibility(ESlateVisibility::Visible);
    }
}

void UWorldSelectionWidget::UpdateDeleteConfirmModalContent()
{
    const bool bDarkMode = V3DHUDStyle::IsDarkMode(this);
    const V3DHUDStyle::FAuthoringPalette Palette = V3DHUDStyle::GetAuthoringPalette(bDarkMode);
    const FLinearColor WarningTitleColor = bDarkMode
        ? FLinearColor(1.0f, 0.72f, 0.30f, 1.0f)
        : FLinearColor(0.76f, 0.42f, 0.04f, 1.0f);
    const FLinearColor DangerTitleColor = bDarkMode
        ? FLinearColor(1.0f, 0.38f, 0.36f, 1.0f)
        : FLinearColor(0.78f, 0.12f, 0.12f, 1.0f);
    const FLinearColor DangerBtnBg = Palette.Danger;
    const FLinearColor DangerBtnHover = Palette.DangerHover;

    auto SetBtnLabel = [](UButton* Btn, const FString& Text)
    {
        if (IsValid(Btn))
        {
            if (UTextBlock* Label = Cast<UTextBlock>(Btn->GetContent()))
            {
                Label->SetText(FText::FromString(Text));
            }
        }
    };

    if (DeleteConfirmStage == 1)
    {
        if (IsValid(NativeDeleteTitle))
        {
            NativeDeleteTitle->SetText(FText::FromString(TEXT("Delete World Warning")));
            NativeDeleteTitle->SetColorAndOpacity(FSlateColor(WarningTitleColor));
        }
        if (IsValid(NativeDeleteMessage))
        {
            const FString Msg = FString::Printf(
                TEXT("You are about to permanently delete the world \"%s\" (%s.v3d) and its saved world property overrides.\n\nThis action is permanent and cannot be undone. Deleted world files cannot be recovered."),
                *PendingDeleteWorldDisplayName,
                *PendingDeleteWorldKey);
            NativeDeleteMessage->SetText(FText::FromString(Msg));
        }
        SetBtnLabel(NativeDeleteCancelButton, TEXT("Cancel"));
        SetBtnLabel(NativeDeleteConfirmButton, TEXT("Continue"));
        if (IsValid(NativeDeleteConfirmButton))
        {
            V3DHUDStyle::ApplyButton(*NativeDeleteConfirmButton, Palette.Selection,
                FLinearColor(
                    FMath::Min(1.0f, Palette.Selection.R + 0.08f),
                    FMath::Min(1.0f, Palette.Selection.G + 0.08f),
                    FMath::Min(1.0f, Palette.Selection.B + 0.08f),
                    1.0f));
            if (UTextBlock* Label = Cast<UTextBlock>(NativeDeleteConfirmButton->GetContent()))
            {
                Label->SetColorAndOpacity(FSlateColor(FLinearColor(0.98f, 0.99f, 1.0f, 1.0f)));
            }
        }
    }
    else if (DeleteConfirmStage >= 2)
    {
        if (IsValid(NativeDeleteTitle))
        {
            NativeDeleteTitle->SetText(FText::FromString(TEXT("Final Confirmation")));
            NativeDeleteTitle->SetColorAndOpacity(FSlateColor(DangerTitleColor));
        }
        if (IsValid(NativeDeleteMessage))
        {
            const FString Msg = FString::Printf(
                TEXT("Are you sure you want to permanently delete \"%s\"?\n\nOnce deleted, this world and its data cannot be recovered. Do you really want to proceed?"),
                *PendingDeleteWorldDisplayName);
            NativeDeleteMessage->SetText(FText::FromString(Msg));
        }
        SetBtnLabel(NativeDeleteCancelButton, TEXT("Cancel"));
        SetBtnLabel(NativeDeleteConfirmButton, TEXT("Delete Permanently"));
        if (IsValid(NativeDeleteConfirmButton))
        {
            V3DHUDStyle::ApplyButton(*NativeDeleteConfirmButton, DangerBtnBg, DangerBtnHover);
            if (UTextBlock* Label = Cast<UTextBlock>(NativeDeleteConfirmButton->GetContent()))
            {
                Label->SetColorAndOpacity(FSlateColor(FLinearColor(0.99f, 0.98f, 0.98f, 1.0f)));
            }
        }
    }
}

void UWorldSelectionWidget::HideDeleteConfirmModal()
{
    DeleteConfirmStage = 0;
    PendingDeleteWorldKey.Reset();
    PendingDeleteWorldDisplayName.Reset();
    if (IsValid(NativeDeleteOverlay))
    {
        NativeDeleteOverlay->SetVisibility(ESlateVisibility::Collapsed);
    }
}

void UWorldSelectionWidget::HandleDeleteModalCancelClicked()
{
#if WITH_EDITOR
    if (IsDesignTime()) return;
#endif
    HideDeleteConfirmModal();
}

void UWorldSelectionWidget::HandleDeleteModalConfirmClicked()
{
#if WITH_EDITOR
    if (IsDesignTime() || PendingDeleteWorldKey.IsEmpty())
#else
    if (PendingDeleteWorldKey.IsEmpty())
#endif
    {
        HideDeleteConfirmModal();
        return;
    }

    if (DeleteConfirmStage == 1)
    {
        DeleteConfirmStage = 2;
        UpdateDeleteConfirmModalContent();
        return;
    }

    const FString KeyToDelete = PendingDeleteWorldKey;
    FString DeleteError;
    const bool bDeleted = DeleteWorldFiles(KeyToDelete, DeleteError);
    HideDeleteConfirmModal();

    if (!bDeleted)
    {
        ShowWarningDialog(TEXT("Delete Failed"), DeleteError.IsEmpty() ? TEXT("Could not delete the selected world file.") : DeleteError);
        return;
    }

    ExecuteRefreshWorldSelectionData();
    RebuildWorldButtons();
}

bool UWorldSelectionWidget::DeleteWorldFiles(const FString& WorldKey, FString& OutError)
{
    FString SafeKey;
    if (!UGameManagerSubSystem::TryNormalizeWorldFolderName(WorldKey, SafeKey, false) || SafeKey != WorldKey)
    {
        OutError = TEXT("Invalid world identifier.");
        return false;
    }

    const FString WorldsRoot = FSafeFileIO::NormalizeFilePath(V3DSimulatorPaths::WorldsRoot());
    const FString ArchivePath = FSafeFileIO::NormalizeFilePath(
        FGWorldArchive::ResolveWorldArchivePath(FPaths::Combine(WorldsRoot, SafeKey)));
    const FString SiblingKeyPath = FGWorldArchive::MakeSiblingKeyFilePath(ArchivePath);
    const FString PropsPath = FSafeFileIO::NormalizeFilePath(FPaths::Combine(WorldsRoot, SafeKey + TEXT(".worldprops.json")));

    if (WorldsRoot.IsEmpty() || ArchivePath.IsEmpty() || !ArchivePath.StartsWith(WorldsRoot + TEXT("/")))
    {
        OutError = TEXT("Invalid world file path.");
        return false;
    }

    if (!IFileManager::Get().FileExists(*ArchivePath))
    {
        OutError = TEXT("World archive file does not exist.");
        return false;
    }

    if (!IFileManager::Get().Delete(*ArchivePath, false, true, true))
    {
        OutError = FString::Printf(TEXT("Failed to delete world file: %s"), *ArchivePath);
        return false;
    }

    if (!SiblingKeyPath.IsEmpty() && IFileManager::Get().FileExists(*SiblingKeyPath))
    {
        IFileManager::Get().Delete(*SiblingKeyPath, false, true, true);
    }
    if (IFileManager::Get().FileExists(*PropsPath))
    {
        IFileManager::Get().Delete(*PropsPath, false, true, true);
    }

    FSimulatorFileServices::WriteLogAsync(TEXT("UI"), FString::Printf(
        TEXT("Deleted world archive: %s"), *ArchivePath));
    return true;
}
