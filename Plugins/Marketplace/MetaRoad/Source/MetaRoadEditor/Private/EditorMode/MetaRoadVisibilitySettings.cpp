/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "EditorMode/MetaRoadVisibilitySettings.h"
#include "MetaRoadEditorModule.h"
#include "RoadEditorCommands.h"
#include "Editor.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MetaRoadVisibilitySettings)

bool UMetaRoadVisibilitySettings::bRoadAlwaysVisibleCache = false;

void UMetaRoadVisibilitySettings::PostInitProperties()
{
	Super::PostInitProperties();

	// Config properties are loaded into the CDO before PostInitProperties runs, so this seeds the
	// render-thread mirror with the persisted value at startup. CDO only — a stray instance must not
	// clobber the global toggle.
	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		bRoadAlwaysVisibleCache = bRoadAlwaysVisible;
	}
}

void UMetaRoadVisibilitySettings::SyncFromModule()
{
	bTilesVisibility = FMetaRoadEditorModule::IsTileRendersVisibleInEditor();
}

void UMetaRoadVisibilitySettings::UnhideAllSplines()
{
	// Reuse the bound command so the actor-iteration logic lives in one place.
	FMetaRoadEditorModule::Get().GetCommandList()->TryExecuteAction(
		FRoadEditorCommands::Get().UnhideAllSpline.ToSharedRef());
}

#if WITH_EDITOR
void UMetaRoadVisibilitySettings::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	const FName PropertyName = PropertyChangedEvent.GetPropertyName();

	if (PropertyName == GET_MEMBER_NAME_CHECKED(UMetaRoadVisibilitySettings, bTilesVisibility))
	{
		// The TileMapWindowVisibility command is a pure toggle (+ render refresh); fire it only
		// when the module flag disagrees with the new property value so they end up in sync.
		if (FMetaRoadEditorModule::IsTileRendersVisibleInEditor() != bTilesVisibility)
		{
			FMetaRoadEditorModule::Get().GetCommandList()->TryExecuteAction(
				FRoadEditorCommands::Get().TileMapWindowVisibility.ToSharedRef());
		}
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(UMetaRoadVisibilitySettings, bDrawBoundaries)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(UMetaRoadVisibilitySettings, bShowWireframe)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(UMetaRoadVisibilitySettings, bRoadAlwaysVisible))
	{
		// bRoadAlwaysVisible is read on the render thread through the mirror; the repaint below re-evaluates
		// GetViewRelevance on every road/magnetic spline proxy, so no render state has to be recreated.
		bRoadAlwaysVisibleCache = bRoadAlwaysVisible;

		// Debug-draw toggles are read live by UMetaRoadEditorMode::Render / Tick — persist + repaint.
		SaveConfig();
		if (GEditor)
		{
			GEditor->RedrawLevelEditingViewports();
		}
	}
}
#endif
