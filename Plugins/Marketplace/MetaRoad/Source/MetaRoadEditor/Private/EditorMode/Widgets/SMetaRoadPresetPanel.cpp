/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "EditorMode/Widgets/SMetaRoadPresetPanel.h"
#include "EditorMode/Widgets/MetaRoadWidgetUtils.h"
#include "EditorMode/MetaRoadEditorMode.h"
#include "EditorMode/MetaRoadToolPresetManager.h"

#include "IDetailsView.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "SMetaRoadPresetPanel"

void SMetaRoadPresetPanel::Construct(const FArguments& InArgs)
{
	EditorMode = InArgs._EditorMode;

	// Preset manager sourced from the editor mode's working copies (FEdModePresetContext); applying a preset
	// rebuilds the live preview.
	PresetManager = MakeShared<FMetaRoadToolPresetManager>(MakeShared<FEdModePresetContext>(EditorMode.Get()));
	PresetManager->OnPresetApplied.AddSP(this, &SMetaRoadPresetPanel::OnPresetApplied);
	// "ComboButton" = framed style (bordered button) rather than the borderless "SimpleComboButton" default.
	TSharedPtr<SWidget> ToolPresetArea = PresetManager->MakePresetPanel(TEXT("ComboButton"));

	// Details view over the preview manager's transient working copies (flattened by
	// FMetaRoadBuildSettingsDetails). RefreshWorkingObjects re-points it when the working copies change.
	//
	// WITH SEARCH, unlike the other compact views in this mode. They show one small settings object; this one
	// flattens every build property set the road has -- Triangulation, Drive Surface, Decals, Sidewalks, Curbs,
	// Marks, Lofting, Spline Meshes, Road Snapshot -- so finding one property means knowing which category its
	// author filed it under. The selection details view already makes the same call for the same reason.
	PresetDetailsView = MetaRoadWidgetUtils::MakeCompactDetailsView(/*bAllowSearch=*/true);

	ChildSlot
	[
		SNew(SVerticalBox)
		// Preset combo.
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right).Padding(FMargin(5.f, 2.f, 5.f, 5.f))
		[
			ToolPresetArea.ToSharedRef()
		]
		// Working-copy build settings (multi-edit over the selected actors' working copies).
		// The commit ("Apply") lives in the toolkit's viewport overlay, not here -- see
		// FMetaRoadEditorModeToolkit::MakePresetOverlayWidget.
		+ SVerticalBox::Slot().FillHeight(1.f).HAlign(HAlign_Fill)
		[
			PresetDetailsView->AsShared()
		]
	];
}

void SMetaRoadPresetPanel::RefreshWorkingObjects()
{
	if (PresetDetailsView.IsValid())
	{
		if (UMetaRoadEditorMode* Mode = EditorMode.Get())
		{
			PresetDetailsView->SetObjects(Mode->GetPresetWorkingObjects());
		}
	}
}

void SMetaRoadPresetPanel::OnPresetApplied()
{
	if (UMetaRoadEditorMode* Mode = EditorMode.Get())
	{
		Mode->RequestPreviewRebuild();
	}
}

#undef LOCTEXT_NAMESPACE
