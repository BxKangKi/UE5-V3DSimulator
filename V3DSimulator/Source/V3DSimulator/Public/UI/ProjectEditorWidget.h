// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Styling/SlateTypes.h"
#include "Containers/Ticker.h"
#include "System/ProjectEditorDocument.h"
#include "UI/HUDStyle.h"
#include "ProjectEditorWidget.generated.h"
class SVerticalBox;
class SScrollBox;
class STextBlock;
class SEditableTextBox;
class SMultiLineEditableTextBox;
class UBuildStatusWidget;
class UProjectSourceModelBuilder;
class SV3DModelPreview;
class FV3DJsonSyntaxHighlighter;
class FV3DLuaSyntaxHighlighter;
struct FV3DExplorerRow;
struct FV3DFileBrowserEntry;
struct FV3DMaterialEntry;
template<typename ItemType> class SListView;

/** Runtime JSON authoring UI. Preview never changes authored transforms or starts a build. */
UCLASS()
class V3DSIMULATOR_API UProjectEditorWidget : public UUserWidget
{
    GENERATED_BODY()
public:
    UProjectEditorWidget(const FObjectInitializer& ObjectInitializer);
    void OpenProject(const FString& ProjectName);
    bool IsDarkMode() const { return bDarkMode; }
    FSimpleDelegate OnClosed;
    void HandleEscapeKey();
    virtual void ReleaseSlateResources(bool bReleaseChildren) override;
    virtual void NativeDestruct() override;
protected:
    virtual TSharedRef<SWidget> RebuildWidget() override;
    virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;
private:
    // Slate retains pointers to these styles; own them for the entire widget lifetime.
    UPROPERTY(Transient) TObjectPtr<UObject> FontObject;
    UPROPERTY(Transient) FTextBlockStyle EditorTextStyle;
    UPROPERTY(Transient) FTextBlockStyle EditorDangerTextStyle;
    UPROPERTY(Transient) FTextBlockStyle EditorBadgeTextStyle;
    UPROPERTY(Transient) FButtonStyle EditorButtonStyle;
    UPROPERTY(Transient) FButtonStyle EditorDangerButtonStyle;
    UPROPERTY(Transient) FButtonStyle EditorSectionHeaderButtonStyle;
    UPROPERTY(Transient) FEditableTextBoxStyle EditorInputStyle;
    UPROPERTY(Transient) FComboBoxStyle EditorComboStyle;
    UPROPERTY(Transient) FTableRowStyle EditorRowStyle;
    UPROPERTY(Transient) FTableViewStyle EditorListStyle;
    UPROPERTY(Transient) FCheckBoxStyle EditorCheckStyle;
    FSlateBrush EditorPanelBrush;
    FSlateBrush EditorCardOuterBrush;
    FSlateBrush EditorCardInnerBrush;
    FSlateBrush EditorSwatchOuterBrush;
    FSlateBrush EditorSwatchInnerBrush;
    FSlateBrush EditorHierarchyRailBrush;
    FScrollBarStyle EditorScrollBarStyle;
    FSlateFontInfo TitleFont;
    V3DHUDStyle::FAuthoringPalette CachedPalette;
    bool bDarkMode = false;
    const V3DHUDStyle::FAuthoringPalette& GetThemePalette() const { return CachedPalette; }
    void ApplyEditorTheme();
    TSharedRef<SWidget> MakeEditorButton(const TCHAR* Label, TFunction<void()> Action, const FMargin& InPadding = FMargin(14.f, 9.f));
    TSharedRef<SWidget> MakeDangerButton(const TCHAR* Label, TFunction<void()> Action, const FMargin& InPadding = FMargin(12.f, 7.f));
    bool IsFormSectionExpanded(const FString& SectionPath, bool bDefaultExpanded) const;
    void SetFormSectionExpanded(const FString& SectionPath, bool bExpanded);
    void SetAllFormSectionsExpanded(bool bExpand);
    void ScrollToFormSection(const FString& ParentSectionPath, const FString& ChildSectionPath);
    TSharedRef<SWidget> MakeCollapsibleSection(const FString& SectionPath, const FString& Title,
        const FString& CountBadge, bool bDefaultExpanded, int32 Depth,
        const TSharedRef<SWidget>& BodyContent, const TSharedPtr<SWidget>& ExtraHeaderActions = nullptr);
    void InvalidatePreview();
    void QueueFormRefresh();
    bool bFormRefreshPending = false;
    FString Project, Message, Filter, RawDraft;
    TArray<TSharedPtr<FV3DEditorDocument>> Documents;
    TArray<TSharedPtr<FV3DExplorerRow>> VisibleExplorerRows;
    TMap<FString, TSharedPtr<FV3DExplorerRow>> ExplorerRowCache;
    TSet<FString> ExpandedFolders;
    TMap<FString, float> FolderExpandAlpha;
    FString SelectedFolderKey;
    bool bExplorerAnimating = false;
    TSharedPtr<FV3DEditorDocument> Current;
    TSharedPtr<SListView<TSharedPtr<FV3DExplorerRow>>> List;
    void SelectCurrentDocumentInExplorer();
    void ToggleFolderExpanded(const FString& FolderKey);
    float GetExplorerRowAnimAlpha(const TSharedPtr<FV3DExplorerRow>& Row) const;
    void OpenNewFolderModal();
    void ConfirmCreateNewFolder();
    void RequestDeleteSelected();
    void RequestDeleteTarget(const FString& RelPath, const FString& FullPath, bool bIsFolder);
    void ConfirmDeleteTarget();
    void ResolvePairedModelForDelete(const FString& TargetFullPath, FString& OutModelFullPath, FString& OutModelRelPath) const;
    bool IsProtectedProjectItem(const FString& RelPath, bool bIsFolder) const;
    TSharedPtr<SScrollBox> FormScrollBox;
    TSharedPtr<SVerticalBox> Form;
    TMap<FString, bool> ExpandedSectionStates;
    TArray<FString> ActiveFormSectionPaths;
    TMap<FString, TWeakPtr<SWidget>> FormSectionWidgets;
    FTSTicker::FDelegateHandle FormScrollRestoreHandle;
    TSharedPtr<SMultiLineEditableTextBox> Raw;
    TSharedPtr<FV3DJsonSyntaxHighlighter> JsonHighlighter;
    TSharedPtr<FV3DLuaSyntaxHighlighter> LuaHighlighter;
    TSharedPtr<SMultiLineEditableTextBox> LuaEditorBox;
    TSharedPtr<SVerticalBox> LuaAutocompleteBox;
    FString LuaCompileSummary;
    FString LuaAutocompleteHeader;
    int32 LuaCursorLine = 0;
    int32 LuaCursorColumn = 0;
    int32 PrevLuaTextLen = 0;
    bool bSettingLuaText = false;
    TMap<FString, FString> LuaProjectGlbPaths; // GlbName -> Full SourcePath
    TMap<FString, TArray<FString>> LuaGlbMeshCache; // Lower(GlbName) -> Mesh/Node names
    TSet<FString> LuaGlbMeshLoading;
    uint64 LuaAutocompleteGen = 0;

    // Built-in cross-platform 3D asset file browser modal state
    bool bShowFileBrowser = false;
    FString BrowserCurrentDir;
    FString BrowserFilter;
    FString BrowserStatus;
    TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> BrowserScanCancellation;
    TArray<TSharedPtr<FV3DFileBrowserEntry>> BrowserDirectoryEntries;
    TArray<TSharedPtr<FV3DFileBrowserEntry>> BrowserEntries;
    TSet<FString> BrowserSelectedFiles;
    TSharedPtr<SEditableTextBox> BrowserPathBox;
    TSharedPtr<SEditableTextBox> BrowserFilterBox;
    TSharedPtr<SListView<TSharedPtr<FV3DFileBrowserEntry>>> BrowserListView;

    // Per-node settings (MeshData) mesh/node name search (excluding INST)
    FString NodeSearchQuery;
    FString CachedNodeNamesSourcePath;
    uint64 NodeNamesGeneration = 0;
    bool bLoadingNodeNames = false;
    bool bPreviewAfterNodeScan = false;
    void ResetDiscoveryCaches();
    TArray<FString> CachedModelNodeNames;
    TSharedPtr<SVerticalBox> NodeSearchResultsBox;

    // Material search (Terrain: per texture layer, Foliage: default)
    FString MaterialSearchQuery;
    FString CachedMaterialsScopeKey;
    TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> MaterialScanCancellation;
    TArray<TSharedPtr<FV3DMaterialEntry>> CachedMaterials;
    TSharedPtr<SVerticalBox> MaterialSearchResultsBox;

    bool bBusy = false, bRawDirty = false, bSettingRaw = false, bRebuildingForm = false;
    uint64 RequestGeneration = 0;
    int32 FormRowsRemaining = 1500;
    UPROPERTY(Transient) TObjectPtr<UBuildStatusWidget> BuildStatus;
    UPROPERTY(Transient) TObjectPtr<UProjectSourceModelBuilder> PreviewBuilder;
    TSharedPtr<SV3DModelPreview> Preview;
    FString PreviewDocument;
    FString FocusedPreviewNode;
    FString FocusedPreviewMaterial;
    uint64 NodePreviewGeneration = 0;
    bool bNodePreviewLoading = false;
    void StartPreview();
    void StartNodePreview(const FString& NodeName);
    void StartMaterialPreview(const FString& MaterialName);
    void PreviewFinished(UProjectSourceModelBuilder* Builder, bool bSuccess);
    void RefreshFiles();
    void RefreshProjectDocuments(const FString& PreferredPath = FString(), const FString& CompletionMessage = FString());
    void OpenFileBrowser();
    void CloseFileBrowser();
    void NavigateFileBrowser(const FString& TargetDir, bool bUseHomeIfMissing = false);
    void NavigateFileBrowserUp();
    void RefreshFileBrowserEntries();
    void ConfirmFileBrowserImport();
    void Import3DAssetFiles(TArray<FString> SelectedFiles);
    void RefreshForm();
    void EnsureModelNodeNamesLoaded(const FString& SourcePath);
    void RebuildNodeSearchResults();
    void AddNodeSettingsSection(const TSharedRef<SVerticalBox>& Box);
    TSharedPtr<FV3DEditorDocument> FindSoundsDocument() const;
    TSharedPtr<FV3DEditorDocument> FindMaterialsDocument() const;
    void CollectPhysicalMaterialNames(TArray<FString>& OutSortedNames) const;
    void CollectSoundEventNames(TArray<FString>& OutSortedNames) const;
    bool IsReservedMaterialName(const FString& MaterialName) const;
    void AddPhysicalMaterialsSection(const TSharedRef<SVerticalBox>& Box);
    void EnsureMaterialsLoaded(const FString& SourcePath);
    void RebuildMaterialSearchResults();
    void AddMaterialSearchSection(const TSharedRef<SVerticalBox>& Box);
    void BuildLuaScriptEditor(const TSharedRef<SVerticalBox>& Box);
    void CreateNewLuaScript(const FString& PreferredRelPath = FString());
    void OpenRenameLuaModal(const TSharedPtr<FV3DEditorDocument>& Doc);
    void ConfirmRenameLuaScript();
    bool CompileCurrentLuaScript(bool bShowSuccessMessage = true);
    void RefreshLuaProjectGlbIndex();
    void EnsureLuaGlbMeshesLoaded(const FString& GlbName);
    void UpdateLuaAutocomplete();
    void ApplyLuaCompletion(int32 ReplaceStartOffset, int32 ReplaceEndOffset, const FString& InsertText);
    void ApplyLuaTextAndCursor(const FString& NewText, int32 NewLine, int32 NewCol);
    FReply HandleLuaEditorKeyDown(const FGeometry& Geometry, const FKeyEvent& KeyEvent);
    void AddObject(const TSharedPtr<FJsonObject>& Object, const TSharedPtr<FJsonObject>& Suggested,
        const TSharedRef<SVerticalBox>& Box, int32 Depth = 0, const FString& Context = FString(),
        const FString& PathPrefix = FString());
    void Remember();
    void Changed();
    bool ApplyRaw();
    void SaveAll(bool bBuild, bool bClose = false);
    void Close();
    void RequestBack();
    bool HasUnsavedChanges() const;
    bool bConfirmBack = false;
    bool bShowNewFolderModal = false;
    FString NewFolderParentRelPath;
    TSharedPtr<SEditableTextBox> NewFolderNameInput;
    bool bShowRenameLuaModal = false;
    TSharedPtr<FV3DEditorDocument> PendingRenameLuaDoc;
    TSharedPtr<SEditableTextBox> RenameLuaNameInput;
    bool bConfirmDelete = false;
    bool bPendingDeleteIsFolder = false;
    FString PendingDeleteRelPath;
    FString PendingDeleteFullPath;
    FString PendingDeletePairedModelPath;
    FString PendingDeletePairedModelRelPath;
    virtual FReply NativeOnKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override;
    void StartBuild();
    UFUNCTION() void BuildConfirmed();
};
