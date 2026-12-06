/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "DetailCustomizations/MetaRoadActorDetails.h"
#include "DetailLayoutBuilder.h"
#include "DetailCategoryBuilder.h"
#include "DetailWidgetRow.h"
#include "DetailBuilderTypes.h" // FAddPropertyParams
#include "MetaRoadActor.h"
#include "Utils/MetaRoadBlueprintLibrary.h"
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "MetaRoadMeshBuild/MetaRoadBuildSettingsBase.h"

#include "EditorMode/MetaRoadSnapshotBuildHost.h"

#include "PropertyEditorModule.h"
#include "IDetailsView.h"
#include "Modules/ModuleManager.h"
#include "Framework/Application/SlateApplication.h"
#include "Styling/AppStyle.h"
#include "Widgets/SWindow.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Text/STextBlock.h"

#if METAROAD_PRO
#include "MetaRoadLandscapeSubsystem.h" // the "Rebuild" button's full-rebuild request
#include "Landscape.h"
#include "EngineUtils.h"               // TActorIterator
#endif

#define LOCTEXT_NAMESPACE "MetaRoadActorDetails"

namespace
{
	enum class ESnapshotStatus { NoActors, NoData, Stale, UpToDate };

	/** Aggregate snapshot status over a (possibly multi-)selection, evaluated live by the row widgets. */
	ESnapshotStatus GetSnapshotStatus(const TArray<TWeakObjectPtr<AMetaRoad>>& Roads)
	{
		bool bAnyActor = false;
		bool bAnyData = false;
		bool bAnyStale = false;
		for (const TWeakObjectPtr<AMetaRoad>& Weak : Roads)
		{
			if (const AMetaRoad* Road = Weak.Get())
			{
				bAnyActor = true;
				bAnyData |= Road->RoadSnapshot.HasData();
				bAnyStale |= Road->RoadSnapshot.bStale;
			}
		}
		if (!bAnyActor)
		{
			return ESnapshotStatus::NoActors;
		}
		if (!bAnyData)
		{
			return ESnapshotStatus::NoData;
		}
		return bAnyStale ? ESnapshotStatus::Stale : ESnapshotStatus::UpToDate;
	}
}

void MetaRoadBuildSettingsDetails::FlattenHoldersIntoCategories(IDetailLayoutBuilder& DetailBuilder, const TArray<UMetaRoadBuildSettings*>& Holders)
{
	if (Holders.Num() == 0)
	{
		return;
	}

	// HideRootObjectNode hides the expandable object/array node; CreateCategoryNodes(false) suppresses the
	// per-property-set inner category sub-node (e.g. "Mesh" / "Drive Surface") so each set's properties land
	// flat, directly under our single section category instead of nesting one level deeper.
	//
	// Flat is right for a set of three or four properties -- a group header per property is noise. It is wrong
	// for Triangulation's thirty, which is why FMetaRoadBuildPropertySetInfo::bGroupByCategory picks per set.
	const FAddPropertyParams FlattenParams = FAddPropertyParams().HideRootObjectNode(true).CreateCategoryNodes(false);
	const FAddPropertyParams GroupedParams = FAddPropertyParams().HideRootObjectNode(true).CreateCategoryNodes(true);

	// One category per property set, in canonical pipeline order (triangulation first), driven by the single
	// schema in UMetaRoadBuildSettings. Multiple holders group same-class instances for multi-edit.
	int32 SortOrder = 0;
	for (const FMetaRoadBuildPropertySetInfo& Info : UMetaRoadBuildSettings::GetBuildPropertySetInfos())
	{
		if (!Info.PropsClass)
		{
			continue;
		}

		TArray<UObject*> SectionObjects;
		for (UMetaRoadBuildSettings* Holder : Holders)
		{
			if (Holder)
			{
				if (UMetaRoadBuildSettingsBase* PropertySet = Holder->FindOrCreatePropertySet(Info.PropsClass))
				{
					SectionObjects.Add(PropertySet);
				}
			}
		}
		if (SectionObjects.Num() == 0)
		{
			continue;
		}

		const FName CategoryName(*Info.PropsClass->GetName());
		IDetailCategoryBuilder& Category = DetailBuilder.EditCategory(CategoryName, Info.SectionName);
		Category.SetSortOrder(SortOrder++);
		Category.AddExternalObjects(SectionObjects, EPropertyLocation::Default,
			Info.bGroupByCategory ? GroupedParams : FlattenParams);
	}
}

// --- FMetaRoadActorDetails (build settings as a default object, edited in a separate window) ------------

TSharedRef<IDetailCustomization> FMetaRoadActorDetails::MakeInstance()
{
	return MakeShared<FMetaRoadActorDetails>();
}

void FMetaRoadActorDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	// Hide the raw instanced holder property: removes the class picker / "None" combo so the user can't
	// change or clear the build-settings class. It's replaced by an "Edit..." button below.
	DetailBuilder.HideProperty(GET_MEMBER_NAME_CHECKED(AMetaRoad, BuildSettings));

#if !METAROAD_PRO
	// Free edition ships no landscape code at all (raster + subsystem + attribute are stripped) — the
	// actor's Landscape category would be inert bait, so hide it. The reflected fields themselves cannot
	// be #if-stripped (UHT).
	DetailBuilder.HideCategory("Landscape");
#endif

	// Category order. The panel sorts categories by an index assigned when each is FIRST touched, so the
	// result depends on which customization got there first — which this one does not control (FObjectDetails
	// touches "Meta Road" as well, to hang the Center Spline Origins button on it, and only the first touch
	// sets the index). This callback runs after every customization, so it is the one place the order can be
	// stated outright: the road's categories in the band directly under the Transform header, in the order
	// listed, with the engine's own (Rendering, Streaming, Actor, ...) keeping their relative order below.
	DetailBuilder.SortCategories([](const TMap<FName, IDetailCategoryBuilder*>& AllCategories)
	{
		int32 SortOrder = (int32)ECategoryPriority::TypeSpecific * 1000;
		for (const FName CategoryName : { FName("Meta Road"), FName("Snapshot"), FName("Landscape") })
		{
			if (IDetailCategoryBuilder* const* CategoryBuilder = AllCategories.Find(CategoryName))
			{
				(*CategoryBuilder)->SetSortOrder(SortOrder++);
			}
		}
	});

	// Ensure each selected actor has a default build-settings holder (created on demand).
	TArray<TWeakObjectPtr<UObject>> CustomizedObjects;
	DetailBuilder.GetObjectsBeingCustomized(CustomizedObjects);

	TArray<TWeakObjectPtr<UMetaRoadBuildSettings>> Holders;
	TArray<TWeakObjectPtr<AMetaRoad>> RoadActors;
	for (const TWeakObjectPtr<UObject>& Object : CustomizedObjects)
	{
		if (AMetaRoad* Road = Cast<AMetaRoad>(Object.Get()))
		{
			RoadActors.Add(Road);
			if (UMetaRoadBuildSettings* Settings = UMetaRoadBuildSettings::GetForActor(Road, /*bCreateIfMissing=*/true))
			{
				Settings->EnsureDefaultPropertySets();
				Holders.Add(Settings);
			}
		}
	}

	IDetailCategoryBuilder& Category = DetailBuilder.EditCategory("Meta Road");
	Category.AddCustomRow(LOCTEXT("BuildSettingsRow", "Build Settings"))
	.NameContent()
	[
		SNew(STextBlock)
		.Font(IDetailLayoutBuilder::GetDetailFont())
		.Text(LOCTEXT("BuildSettingsLabel", "Build Settings"))
	]
	.ValueContent()
	[
		SNew(SButton)
		.HAlign(HAlign_Center)
		.ToolTipText(LOCTEXT("EditBuildSettingsTip", "Open the road build settings in a separate window."))
		.IsEnabled(Holders.Num() > 0)
		.OnClicked(FOnClicked::CreateSP(this, &FMetaRoadActorDetails::OpenBuildSettingsWindow, Holders))
		.Content()
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text(LOCTEXT("EditBuildSettings", "Edit..."))
		]
	];

	// A custom row sorts ABOVE a category's plain properties, so the actor's own two are re-added here —
	// otherwise the action rows below would push the settings to the bottom of the category. Re-adding is
	// what moves a property: AddProperty marks the node customized, which drops its default row.
	for (const FName ActorProperty : { GET_MEMBER_NAME_CHECKED(AMetaRoad, bReplaceOnRegenerate),
									   GET_MEMBER_NAME_CHECKED(AMetaRoad, LastGeneratedActor) })
	{
		const TSharedRef<IPropertyHandle> Handle = DetailBuilder.GetProperty(ActorProperty);
		if (Handle->IsValidHandle()) // VisibleInstanceOnly properties are absent when a Blueprint CDO is shown
		{
			Category.AddProperty(Handle);
		}
	}

	// "Save as Template" — creates a Blueprint from a single selected road actor (see
	// UMetaRoadBlueprintLibrary::SaveAsTemplate). Disabled for a multi-actor selection.
	const TWeakObjectPtr<AMetaRoad> SingleRoad = (RoadActors.Num() == 1) ? RoadActors[0] : nullptr;
	Category.AddCustomRow(LOCTEXT("SaveAsTemplateRow", "Save as Template"))
	.NameContent()
	[
		SNew(STextBlock)
		.Font(IDetailLayoutBuilder::GetDetailFont())
		.Text(LOCTEXT("SaveAsTemplateLabel", "Save as Template"))
	]
	.ValueContent()
	[
		SNew(SButton)
		.HAlign(HAlign_Center)
		.ToolTipText(LOCTEXT("SaveAsTemplateTip", "Save this road actor as a Blueprint template (connections preserved). Select a single actor."))
		.IsEnabled(SingleRoad.IsValid())
		.OnClicked(FOnClicked::CreateSP(this, &FMetaRoadActorDetails::OnSaveAsTemplateClicked, SingleRoad))
		.Content()
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text(LOCTEXT("SaveAsTemplate", "Save..."))
		]
	];

	// "Snapshot" — the stored road snapshot (AMetaRoad::RoadSnapshot: lane polylines, outer contours, base
	// mesh — what ZoneGraph, PCG and the landscape fit read) and the settings that decide what it captures.
	// The status icon and text are attribute lambdas, so the row tracks bStale live without a details refresh.
	IDetailCategoryBuilder& SnapshotCategory = DetailBuilder.EditCategory("Snapshot");
	SnapshotCategory.AddCustomRow(LOCTEXT("SnapshotStatusRow", "Status"))
	.NameContent()
	[
		SNew(STextBlock)
		.Font(IDetailLayoutBuilder::GetDetailFont())
		.Text(LOCTEXT("SnapshotStatusLabel", "Status"))
	]
	.ValueContent()
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SImage)
			.Image_Lambda([RoadActors]()
			{
				switch (GetSnapshotStatus(RoadActors))
				{
				case ESnapshotStatus::UpToDate: return FAppStyle::Get().GetBrush("Icons.SuccessWithColor");
				default:                        return FAppStyle::Get().GetBrush("Icons.WarningWithColor");
				}
			})
			.ToolTipText(LOCTEXT("SnapshotStatusTip", "Whether the stored snapshot matches the current road. Any edit marks it out of date; the live preview, Bake and the Update button refresh it."))
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.f, 0.f)
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text_Lambda([RoadActors]()
			{
				switch (GetSnapshotStatus(RoadActors))
				{
				case ESnapshotStatus::UpToDate: return LOCTEXT("SnapshotUpToDate", "Up to date");
				case ESnapshotStatus::NoData:   return LOCTEXT("SnapshotNoData", "No data");
				case ESnapshotStatus::Stale:    return LOCTEXT("SnapshotStale", "Out of date");
				default:                        return FText::GetEmpty();
				}
			})
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(8.f, 0.f, 0.f, 0.f)
		[
			SNew(SButton)
			.HAlign(HAlign_Center)
			.ToolTipText(LOCTEXT("UpdateSnapshotTip", "Rebuild the stored snapshot for the selected road(s) now (runs the road build without generating meshes)."))
			.IsEnabled(RoadActors.Num() > 0)
			.OnClicked(FOnClicked::CreateSP(this, &FMetaRoadActorDetails::OnUpdateSnapshotClicked, RoadActors))
			.Content()
			[
				SNew(STextBlock)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.Text(LOCTEXT("UpdateSnapshot", "Update"))
			]
		]
	];

#if METAROAD_PRO
	// "Rebuild" — the escape hatch for a landscape that looks out of sync with the roads. Updates are
	// incremental (only the tiles a changed road touches are cleared and redrawn), which relies on each
	// actor's serialized record of where it last wrote; this clears the whole layer and redraws it from
	// every road, which also re-stamps those records.
	IDetailCategoryBuilder& LandscapeCategory = DetailBuilder.EditCategory("Landscape");
	LandscapeCategory.AddCustomRow(LOCTEXT("RebuildLandscapeRow", "Landscape Layer"))
	.NameContent()
	[
		SNew(STextBlock)
		.Font(IDetailLayoutBuilder::GetDetailFont())
		.Text(LOCTEXT("LandscapeLayerName", "Landscape Layer"))
	]
	.ValueContent()
	[
		SNew(SButton)
		.HAlign(HAlign_Center)
		.ToolTipText(LOCTEXT("RebuildLandscapeTip", "Clear the road edit layer and redraw it from every road in the level. Use this if the terrain looks out of sync with the roads."))
		.IsEnabled_Lambda([RoadActors]()
		{
			return RoadActors.ContainsByPredicate([](const TWeakObjectPtr<AMetaRoad>& Road)
			{
				return Road.IsValid() && !Road->Landscape.IsNull();
			});
		})
		.OnClicked(FOnClicked::CreateSP(this, &FMetaRoadActorDetails::OnRebuildLandscapeClicked, RoadActors))
		.Content()
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text(LOCTEXT("RebuildLandscape", "Rebuild"))
		]
	];
#endif // METAROAD_PRO
}

FReply FMetaRoadActorDetails::OpenBuildSettingsWindow(TArray<TWeakObjectPtr<UMetaRoadBuildSettings>> Holders)
{
	TArray<UObject*> Objects;
	for (const TWeakObjectPtr<UMetaRoadBuildSettings>& Holder : Holders)
	{
		if (UMetaRoadBuildSettings* Settings = Holder.Get())
		{
			Objects.Add(Settings);
		}
	}
	if (Objects.Num() == 0)
	{
		return FReply::Handled();
	}

	// Reuse an already-open window instead of stacking duplicates.
	if (TSharedPtr<SWindow> Existing = SettingsWindow.Pin())
	{
		Existing->BringToFront();
		return FReply::Handled();
	}

	FPropertyEditorModule& PropertyEditorModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
	FDetailsViewArgs Args;
	Args.bAllowSearch = true;
	Args.bShowOptions = true;
	Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	// The view shows the UMetaRoadBuildSettings object(s) — the registered FMetaRoadBuildSettingsDetails
	// flattens the property sets into categories automatically.
	TSharedRef<IDetailsView> DetailsView = PropertyEditorModule.CreateDetailView(Args);
	DetailsView->SetObjects(Objects);

	TSharedRef<SWindow> Window = SNew(SWindow)
		.Title(LOCTEXT("BuildSettingsWindowTitle", "Road Build Settings"))
		.ClientSize(FVector2D(420.f, 640.f))
		.SupportsMaximize(false)
		.SupportsMinimize(false)
		[
			DetailsView
		];
	SettingsWindow = Window;
	FSlateApplication::Get().AddWindow(Window);

	return FReply::Handled();
}

FReply FMetaRoadActorDetails::OnSaveAsTemplateClicked(TWeakObjectPtr<AMetaRoad> Road)
{
	if (AMetaRoad* RoadPtr = Road.Get())
	{
		UMetaRoadBlueprintLibrary::SaveAsTemplate(RoadPtr);
	}
	return FReply::Handled();
}

FReply FMetaRoadActorDetails::OnUpdateSnapshotClicked(TArray<TWeakObjectPtr<AMetaRoad>> Roads)
{
	TArray<AMetaRoad*> ValidRoads;
	for (const TWeakObjectPtr<AMetaRoad>& Weak : Roads)
	{
		if (AMetaRoad* Road = Weak.Get())
		{
			ValidRoads.Add(Road);
		}
	}
	if (ValidRoads.Num() == 0)
	{
		return FReply::Handled();
	}

	// The batch driver is shared with the level-wide "Rebuild" action of the road-data actionable message
	// (UMetaRoadSnapshotStatusSubsystem), so the two cannot drift. No cancel button here: this button acts on
	// the current SELECTION, which the user can see the size of.
	MetaRoad::RebuildRoadSnapshots(ValidRoads, LOCTEXT("UpdateSnapshotTransaction", "Update Snapshot"),
		/*bAllowCancel=*/false);

	return FReply::Handled();
}

// --- FMetaRoadBuildSettingsDetails (holders shown directly — the Preset panel's working copies) ---------

TSharedRef<IDetailCustomization> FMetaRoadBuildSettingsDetails::MakeInstance()
{
	return MakeShared<FMetaRoadBuildSettingsDetails>();
}

void FMetaRoadBuildSettingsDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	// Hide the raw instanced PropertySets array — re-injected flat as categories below.
	DetailBuilder.HideProperty(GET_MEMBER_NAME_CHECKED(UMetaRoadBuildSettings, PropertySets));

	TArray<TWeakObjectPtr<UObject>> CustomizedObjects;
	DetailBuilder.GetObjectsBeingCustomized(CustomizedObjects);

	TArray<UMetaRoadBuildSettings*> Holders;
	for (const TWeakObjectPtr<UObject>& Object : CustomizedObjects)
	{
		if (UMetaRoadBuildSettings* Settings = Cast<UMetaRoadBuildSettings>(Object.Get()))
		{
			Settings->EnsureDefaultPropertySets();
			Holders.Add(Settings);
		}
	}

	MetaRoadBuildSettingsDetails::FlattenHoldersIntoCategories(DetailBuilder, Holders);
}

#if METAROAD_PRO
FReply FMetaRoadActorDetails::OnRebuildLandscapeClicked(TArray<TWeakObjectPtr<AMetaRoad>> Roads)
{
	// Collect the distinct landscapes the selection targets.
	TSet<ALandscape*> Landscapes;
	UWorld* World = nullptr;
	for (const TWeakObjectPtr<AMetaRoad>& Weak : Roads)
	{
		if (AMetaRoad* Road = Weak.Get(); Road)
		{
			if (ALandscape* Target = Road->Landscape.Get())
			{
				Landscapes.Add(Target);
				World = Road->GetWorld();
			}
		}
	}
	if (Landscapes.IsEmpty() || !World)
	{
		return FReply::Handled();
	}

	UMetaRoadLandscapeSubsystem* Subsystem = World->GetSubsystem<UMetaRoadLandscapeSubsystem>();
	if (!Subsystem)
	{
		return FReply::Handled();
	}

	// Invalidate the imprint of EVERY road targeting those landscapes, not just the selected ones: the
	// point of the button is to stop trusting the records, and the full pass re-stamps them all (which is
	// also how a level saved before imprints existed gets upgraded in one click).
	for (TActorIterator<AMetaRoad> Itr(World); Itr; ++Itr)
	{
		AMetaRoad* Actor = *Itr;
		if (ALandscape* Target = IsValid(Actor) ? Actor->Landscape.Get() : nullptr; Target && Landscapes.Contains(Target))
		{
			Actor->LandscapeImprint.bValid = false;
			Actor->LandscapeImprint.SourceBounds.Reset();
		}
	}

	for (ALandscape* Landscape : Landscapes)
	{
		Subsystem->RequestLandscapeSplineLayerUpdate(Landscape, /*ChangedActor*/ nullptr);
	}
	return FReply::Handled();
}
#endif // METAROAD_PRO

#undef LOCTEXT_NAMESPACE
