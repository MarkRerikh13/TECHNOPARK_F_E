/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadEditorModule.h"
#if METAROAD_PRO
#include "Assets/LoftingDescriptorEditor/LoftingDescriptorEditor.h" // OpenLoftingDescriptorEditorDelegate bind
#include "AssetDefinition.h" // FAssetOpenArgs
#endif
#include "Misc/EngineVersionComparison.h" // UE_VERSION_NEWER_THAN_OR_EQUAL
#include "EditorMode/MetaRoadSnapshotBuildHost.h" // MetaRoad::CountUnloadedRoadActors -- the ZoneGraph build's gate
#include "MetaRoadEditorStyle.h"
#include "Components/RoadSplineComponent.h"
#include "ComponentVisualizers/RoadSplineComponentVisualizer.h"
#include "ComponentVisualizers/RoadSectionComponentVisualizer.h"
#include "ComponentVisualizers/RoadOffsetComponentVisualizer.h"
#include "ComponentVisualizers/RoadWidthComponentVisualizer.h"
#include "ComponentVisualizers/RoadAttributeComponentVisualizer.h"
#if METAROAD_PRO
#include "ComponentVisualizers/MagneticSplineComponentVisualizer.h"
#endif
// Traffic controller: a FREE feature. Its visualizer registration, detail customization and both
// unregister calls below are deliberately outside every PRO gate, so these includes must be too -
// guarding them left the Free build referencing types it had not included.
#include "ComponentVisualizers/MetaTrafficControllerVisualizer.h"
#include "DetailCustomizations/MetaTrafficControllerDetails.h"
#include "Components/MetaTrafficController.h"
#if METAROAD_PRO
#include "Components/MagneticSplineComponent.h" // visualizer is registered on the base, for every leaf at once
#include "Components/MarkSplineComponent.h"
#include "Components/SidewalkSplineComponent.h"
#endif
#include "EditorMode/MetaRoadDragDropHandler.h"
#include "EditorMode/MetaRoadSelectionModel.h"
#include "Editor.h"
#include "LevelEditorDragDropHandler.h"
#include "DetailCustomizations/RoadComponentDetails.h"
#include "Components/RoadComponent.h"           // URoadComponent — the interface the SubGroup editor is keyed on
#include "UObject/UObjectIterator.h" // TObjectIterator<UClass> for the auto-registration sweep
#include "DetailCustomizations/MetaRoadActorDetails.h"
#include "MetaRoadActor.h"
#include "DetailCustomizations/RoadZoneTypeDetails.h"
#include "DetailCustomizations/RoadZoneAttributeValueDetails.h"
#include "DetailCustomizations/RoadLaneAttributeProfileDetails.h"
#include "RoadEditorCommands.h"
#include "LevelEditor.h"
#include "Features/IModularFeatures.h"
#include "UnrealEdGlobals.h"
#include "Selection.h"
#include "Editor/UnrealEdEngine.h"
#include "EditorModeRegistry.h"
#include "PropertyEditorModule.h"
#include "IDetailCustomization.h"
#include "EditorModeManager.h"
#include "MetaRoadModule.h"
#include "MetaRoadSettings.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "RoadSceneProxy/RoadSceneProxy.h"
#if METAROAD_PRO
#include "RoadSceneProxy/MarkSplineSceneProxy.h"
#include "RoadSceneProxy/SidewalkSplineSceneProxy.h"
#include "RoadSceneProxy/CrosswalkSceneProxy.h"
#endif
#include "EngineUtils.h"
#include "MetaRoadEditorSettings.h"
#include "EditorMode/MetaRoadEditorMode.h"
#include "Tools/EdModeInteractiveToolsContext.h"
#include "InteractiveToolManager.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"
#include "MetaRoadMeshBuild/RoadComputePipeline.h"
#include "MetaRoadMeshBuild/GenericDataBackgroundCompute.h"
#include "Utils/AssetUtils.h"
#include "DetailLayoutBuilder.h"
#include "Framework/Docking/TabManager.h"
#include "IAssetTools.h"
#include "AssetToolsModule.h"
#include "Attributes/RoadLaneAttributeDescriptor.h"
#include "Assets/RoadMarkProfileEditor/RoadMarkProfileThumbnailRenderer.h"
#include "Assets/RoadProfileEditor/RoadProfileThumbnailRenderer.h"
#include "Assets/RoadProfile.h"
#include "Assets/RoadMarkProfile.h"
#include "Assets/RoadPolygonProfile.h"
#include "ThumbnailRendering/ThumbnailManager.h"
#if METAROAD_PRO
#include "Assets/RoadPolygonProfileEditor/RoadPolygonProfileThumbnailRenderer.h"
#include "Assets/LoftingDescriptorEditor/LoftingDescriptorThumbnailRenderer.h"
#include "Attributes/RoadLaneAttributeLofting.h"
#endif
#include "Widgets/Docking/SDockTab.h"

#if METAROAD_PRO
#include "ComponentVisualizers/CrosswalkComponentVisualizer.h"
#include "Components/CrosswalkComponent.h"
#include "ZoneGraphData.h"
#include "ZoneGraphDelegates.h"
#include "ZoneGraphSubsystem.h"
#include "MetaRoadLandscapeSubsystem.h"
#endif


#define LOCTEXT_NAMESPACE "FMetaRoadEditorModule"

bool FMetaRoadEditorModule::bIsTileRendersVisibleInEditor = true;
bool FMetaRoadEditorModule::bIsEditorModeActive = false;
bool FMetaRoadEditorModule::bIsPreviewMode = false;
bool FMetaRoadEditorModule::bAnyRoadSplineSelected = false;
bool FMetaRoadEditorModule::bNonSplineComponentSelected = false;

static TSharedPtr<FComponentVisualizer> GCrosswalkVisualizer;

// Magnetic Spline visualizer — registered persistently (not mode-gated) so a selected UMagneticSplineComponent
// (Mark / Sidewalk) stays point-editable even outside the MetaRoad editor mode (matches the road-spline visualizer).
static TSharedPtr<FComponentVisualizer> GMagneticSplineVisualizer;

// Traffic controller visualizer — persistent for the same reason: signals/links stay visible and editable
// whenever the AMetaRoad (or the controller component) is selected, in and out of the MetaRoad editor mode.
static TSharedPtr<FComponentVisualizer> GTrafficControllerVisualizer;

namespace
{
	// FCoreDelegates::OnPostEngineInit was deprecated in UE 5.8 in favour of GetOnPostEngineInit();
	// keep 5.6/5.7 building against the old member.
	FSimpleMulticastDelegate& GetPostEngineInitDelegate()
	{
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
		return FCoreDelegates::GetOnPostEngineInit();
#else
		return FCoreDelegates::OnPostEngineInit;
#endif
	}
}

class FSplineComponentDetailsFix : public IDetailCustomization
{
public:

	static TSharedRef<IDetailCustomization> MakeInstance()
	{
		return MakeShareable(new FSplineComponentDetailsFix);
	}

	virtual void CustomizeDetails(IDetailLayoutBuilder& DetailBuilder) override
	{
		TArray<TWeakObjectPtr<UObject>> ObjectsBeingCustomized;
		DetailBuilder.GetObjectsBeingCustomized(ObjectsBeingCustomized);
		for (auto& It : ObjectsBeingCustomized)
		{
			if (URoadSplineComponent* Comp = Cast<URoadSplineComponent>(It))
			{
				return;
			}
		}

		OriginDetailCustomization = OriginalSplineDetails.DetailLayoutDelegate.Execute();
		OriginDetailCustomization->CustomizeDetails(DetailBuilder);
		
	}

	static FDetailLayoutCallback OriginalSplineDetails;

	TSharedPtr<IDetailCustomization>  OriginDetailCustomization;
};

FDetailLayoutCallback FSplineComponentDetailsFix::OriginalSplineDetails;

const FName FMetaRoadEditorModule::AssetCategoryName = TEXT("MetaRoadCategory");

void FMetaRoadEditorModule::StartupModule()
{
	FMetaRoadEditorStyle::Register();

	RegisterDetailCustomizations();

	FRoadEditorCommands::Register();
	CommandList = MakeShared<FUICommandList>();
	BindCommands();

	// NOTE: the road editing UI used to live on a global Level-Editor toolbar combo button
	// (FMetaRoadEditorModule::AddToolbarExtension). It now lives inside UMetaRoadEditorMode's
	// toolkit, so the global extender is no longer registered here.

	// The compute factories are registered by FMetaRoadMeshBuildModule (a module dependency, so it loaded
	// first) — the build core is one whole module since stage A3, and this module only hosts/drives it.
	BindRuntimeDelegates();

	GetPostEngineInitDelegate().AddRaw(this, &FMetaRoadEditorModule::OnPostEngineInit);
	FCoreDelegates::OnEnginePreExit.AddRaw(this, &FMetaRoadEditorModule::OnPreExit);

#if METAROAD_PRO
	BindZoneGraphDelegates();
#endif

	IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
	AssetTools.RegisterAdvancedAssetCategory(AssetCategoryName, LOCTEXT("MetaRoadCategory", "Meta Road"));

	RegisterThumbnailRenderers();

	// If the active Attribute sub-mode's descriptor asset is destroyed, fall back to the Spline sub-mode
	// so the editor stops referencing a dead descriptor.
	OnAttributeBeginDestroydHandle = URoadLaneAttributeDescriptor::OnAttributeBeginDestroy.AddLambda([this](URoadLaneAttributeDescriptor* Attribute)
	{
		if (!bIsExiting)
		{
			if (auto* Class = FMetaRoadSelectionController::Get().GetSelectedAttributeDescriptor().Get())
			{
				if (Class->GetDefaultObject() == Attribute)
				{
					FMetaRoadSelectionController::Get().SetSplineEditorMode();
				}
			}
		}
	});
}

void FMetaRoadEditorModule::ShutdownModule()
{
	if (GUnrealEd)
	{
		GUnrealEd->UnregisterComponentVisualizer(URoadSplineComponent::StaticClass()->GetFName());
		GUnrealEd->UnregisterComponentVisualizer(UMetaTrafficController::StaticClass()->GetFName());

#if METAROAD_PRO
		GUnrealEd->UnregisterComponentVisualizer(UMagneticSplineComponent::StaticClass()->GetFName());
		GUnrealEd->UnregisterComponentVisualizer(UCrosswalkComponent::StaticClass()->GetFName());
#endif
	}
	GCrosswalkVisualizer.Reset();
	GMagneticSplineVisualizer.Reset();
	GTrafficControllerVisualizer.Reset();
	UnbindRuntimeDelegates();

	GetPostEngineInitDelegate().RemoveAll(this);
	FCoreDelegates::OnEnginePreExit.RemoveAll(this);

#if METAROAD_PRO
	UnbindZoneGraphDelegates();
#endif

	URoadLaneAttributeDescriptor::OnAttributeBeginDestroy.Remove(OnAttributeBeginDestroydHandle);

	UnregisterDetailCustomizations();
}

void FMetaRoadEditorModule::RegisterDetailCustomizations()
{
	FPropertyEditorModule& PropertyModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
	// The SubGroup editor goes to EVERY IRoadComponent implementation, discovered by reflection so a
	// component type added later only has to implement the interface — no registration to remember here.
	RoadComponentLayoutClasses.Reset();
	for (TObjectIterator<UClass> ClassIt; ClassIt; ++ClassIt)
	{
		UClass* Class = *ClassIt;
		if (Class->HasAnyClassFlags(CLASS_Interface | CLASS_Deprecated | CLASS_NewerVersionExists))
		{
			continue;
		}
		if (!Class->ImplementsInterface(URoadComponent::StaticClass()))
		{
			continue;
		}
		// ONLY the class that INTRODUCES the interface (abstract bases included — their leaves inherit the
		// row). QueryCustomDetailLayout runs one callback per class in the hierarchy that has properties, so
		// registering on a base AND its leaf would run this customization twice and add two identical rows.
		const UClass* Super = Class->GetSuperClass();
		if (Super && Super->ImplementsInterface(URoadComponent::StaticClass()))
		{
			continue;
		}
		RoadComponentLayoutClasses.Add(Class->GetFName());
		PropertyModule.RegisterCustomClassLayout(Class->GetFName(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FRoadComponentDetails::MakeInstance));
	}
	PropertyModule.RegisterCustomClassLayout(AMetaRoad::StaticClass()->GetFName(), FOnGetDetailCustomizationInstance::CreateStatic(&FMetaRoadActorDetails::MakeInstance));
	PropertyModule.RegisterCustomClassLayout(UMetaRoadBuildSettings::StaticClass()->GetFName(), FOnGetDetailCustomizationInstance::CreateStatic(&FMetaRoadBuildSettingsDetails::MakeInstance));
	PropertyModule.RegisterCustomClassLayout(UMetaTrafficController::StaticClass()->GetFName(), FOnGetDetailCustomizationInstance::CreateStatic(&FMetaTrafficControllerDetails::MakeInstance));
	PropertyModule.RegisterCustomPropertyTypeLayout(TEXT("RoadZoneType"), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FRoadZoneTypeCustomization::MakeInstance));
	// Drops the curb rows from a RoadZone attribute KEY -- the attribute does not override them, and an
	// editable-but-ignored field is the failure shape this plugin works hardest to avoid. Registered on the
	// attribute value, never on FRoadZone: a real surface must keep its curb editable.
	PropertyModule.RegisterCustomPropertyTypeLayout(TEXT("RoadLaneAttributeValueZone"), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FRoadZoneAttributeValueDetails::MakeInstance));

	// The engine-type overrides ("SplineComponent" replacement + "RoadLaneAttributeProfile") are registered
	// later in OnPostEngineInit — they need the engine's own layouts to already be present.
	// UnregisterDetailCustomizations() tears down BOTH batches.
}

void FMetaRoadEditorModule::UnregisterDetailCustomizations()
{
	if (!FModuleManager::Get().IsModuleLoaded("PropertyEditor"))
	{
		return;
	}

	FPropertyEditorModule& PropertyModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");

	// Registered in RegisterDetailCustomizations().
	for (const FName& ClassName : RoadComponentLayoutClasses)
	{
		PropertyModule.UnregisterCustomClassLayout(ClassName);
	}
	RoadComponentLayoutClasses.Reset();
	PropertyModule.UnregisterCustomClassLayout(AMetaRoad::StaticClass()->GetFName());
	PropertyModule.UnregisterCustomClassLayout(UMetaRoadBuildSettings::StaticClass()->GetFName());
	PropertyModule.UnregisterCustomClassLayout(UMetaTrafficController::StaticClass()->GetFName());
	PropertyModule.UnregisterCustomPropertyTypeLayout(TEXT("RoadZoneType"));
	PropertyModule.UnregisterCustomPropertyTypeLayout(TEXT("RoadLaneAttributeValueZone"));

	// Registered in OnPostEngineInit().
	PropertyModule.UnregisterCustomPropertyTypeLayout(TEXT("RoadLaneAttributeProfile"));
	PropertyModule.UnregisterCustomClassLayout("SplineComponent");
	// Restore the engine's original SplineComponent layout that OnPostEngineInit replaced with ours.
	if (FSplineComponentDetailsFix::OriginalSplineDetails.DetailLayoutDelegate.IsBound())
	{
		PropertyModule.RegisterCustomClassLayout("SplineComponent", FSplineComponentDetailsFix::OriginalSplineDetails.DetailLayoutDelegate);
	}
}

void FMetaRoadEditorModule::RegisterThumbnailRenderers()
{
	// Registered by UClass and kept for the editor's lifetime — no explicit unregister needed
	// (UThumbnailManager owns them; the renderer classes are GC objects, not dangling native pointers).
	UThumbnailManager::Get().RegisterCustomRenderer(URoadMarkProfile::StaticClass(), URoadMarkProfileThumbnailRenderer::StaticClass());
#if METAROAD_PRO
	UThumbnailManager::Get().RegisterCustomRenderer(URoadPolygonProfile::StaticClass(), URoadPolygonProfileThumbnailRenderer::StaticClass());
	UThumbnailManager::Get().RegisterCustomRenderer(URoadLaneAttributeLoftingDescriptor::StaticClass(), ULoftingDescriptorThumbnailRenderer::StaticClass());
#endif
	UThumbnailManager::Get().RegisterCustomRenderer(URoadProfile::StaticClass(), URoadProfileThumbnailRenderer::StaticClass());
}

void FMetaRoadEditorModule::BindRuntimeDelegates()
{
	// The schematic road-spline scene proxy lives in this editor module; bind the runtime factory delegates
	// so URoadSplineComponent (runtime) can create it / report its materials without referencing editor types.
	FMetaRoadDelegates::CreateRoadSplineSceneProxyDelegate.BindLambda(
		[](URoadSplineComponent* Component) -> FPrimitiveSceneProxy*
		{
			return new FRoadSplineSceneProxy(Component);
		});
	FMetaRoadDelegates::GetRoadSplineUsedMaterialsDelegate.BindLambda(
		[](const URoadSplineComponent* /*Spline*/, TArray<UMaterialInterface*>& OutMaterials)
		{
			for (const auto& It : GetDefault<UMetaRoadSettings>()->RoadZoneTypes)
			{
				OutMaterials.Add(It.Value.GetEditorMaterial());
			}
			const UMetaRoadEditorSettings* Settings = GetDefault<UMetaRoadEditorSettings>();
			OutMaterials.Add(Settings->SplineArrowMatrtial.Get());
			OutMaterials.Add(Settings->SelectedLaneMatrtial.Get());
			OutMaterials.Add(Settings->HiddenLaneMatrtial.Get());
			OutMaterials.Add(Settings->EmptyLaneMatrtial.Get());
		});

#if METAROAD_PRO
	// Crosswalks: the COMPONENT moved to the runtime module so MetaRoadPCG can name it; its stripe proxy
	// stayed here. PRO-gated to match every other crosswalk reference in this module (the draw tool and the
	// visualizer already are) — in the Free edition the component still exists, being a reflected type, and
	// simply renders nothing, exactly as it does in a packaged game.
	FMetaRoadDelegates::CreateCrosswalkSceneProxyDelegate.BindStatic(&MetaRoad::CreateCrosswalkSceneProxy);
	FMetaRoadDelegates::GetCrosswalkUsedMaterialsDelegate.BindStatic(&MetaRoad::GetCrosswalkUsedMaterials);
#endif

#if METAROAD_PRO
	// Same decoupling for the mark-spline chevron preview proxy (FMarkSplineSceneProxy lives here).
	// PRO only: the proxies are stripped from the Free edition, so the magnetic splines simply render nothing there
	// (the runtime components survive — a reflected type cannot be stripped — but stay unbound, as in a packaged game).
	FMetaRoadDelegates::CreateMarkSplineSceneProxyDelegate.BindLambda(
		[](UMarkSplineComponent* Component) -> FPrimitiveSceneProxy*
		{
			UMaterialInterface* Material = nullptr;
			if (const UMetaRoadEditorSettings* Settings = GetDefault<UMetaRoadEditorSettings>())
			{
				Material = Settings->UIVertexColorTransperentMaterial.LoadSynchronous();
			}
			return new FMarkSplineSceneProxy(Component, Material, Component->GetComponentTransform());
		});
	FMetaRoadDelegates::GetMarkSplineUsedMaterialsDelegate.BindLambda(
		[](const UMarkSplineComponent* Spline, TArray<UMaterialInterface*>& OutMaterials)
		{
			// Must mirror FMarkSplineSceneProxy's materials so the renderer's material-validation check passes.
			const UMetaRoadEditorSettings* Settings = GetDefault<UMetaRoadEditorSettings>();
			if (!Settings)
			{
				return;
			}
			// Chevron fill material — also the material of the mark stripes AND of the closed-loop fill
			// pattern (which deliberately shares the proxy's Mark batch), so those need no entry of their
			// own. If a future EMarkFillPattern ever draws with its OWN material, this lambda must gain a
			// Spline->WantsFillPattern() branch mirroring the WantsLoopFill() one below.
			if (UMaterialInterface* Material = Settings->UIVertexColorTransperentMaterial.LoadSynchronous())
			{
				OutMaterials.Add(Material);
			}
			// Closed-loop fill material — the zone's editor material, added whenever the loop batch can render
			// (same gate as GetLoopFillOutline). Missing it triggers the "material not in GetUsedMaterials" ensure.
			if (Spline && Spline->WantsLoopFill())
			{
				if (UMaterialInterface* LoopMaterial = Settings->GetEditorLaneMatrtial(Spline->LoopedRoadZone.ZoneType))
				{
					OutMaterials.Add(LoopMaterial);
				}
			}
			// Selection highlight — the proxy swaps this in for BOTH filled batches while the component is
			// individually selected. Reported UNCONDITIONALLY (as the road-spline lambda does): GetUsedMaterials is
			// not re-queried when selection changes, so gating it on "is selected" would report it too late.
			OutMaterials.Add(Settings->SelectedLaneMatrtial.Get());
		});

	// Sidewalk-spline surface preview proxy (FSidewalkSplineSceneProxy lives here; material from the zone type).
	FMetaRoadDelegates::CreateSidewalkSplineSceneProxyDelegate.BindLambda(
		[](USidewalkSplineComponent* Component) -> FPrimitiveSceneProxy*
		{
			return new FSidewalkSplineSceneProxy(Component, Component->GetComponentTransform());
		});
	FMetaRoadDelegates::GetSidewalkSplineUsedMaterialsDelegate.BindLambda(
		[](const USidewalkSplineComponent* Spline, TArray<UMaterialInterface*>& OutMaterials)
		{
			// Mirror FSidewalkSplineSceneProxy: the zone's editor material, added whenever the fill can render.
			const UMetaRoadEditorSettings* Settings = GetDefault<UMetaRoadEditorSettings>();
			if (!Settings)
			{
				return;
			}
			if (Spline && Spline->WantsSidewalkFill())
			{
				if (UMaterialInterface* Material = Settings->GetEditorLaneMatrtial(Spline->SidewalkZone.ZoneType))
				{
					OutMaterials.Add(Material);
				}
			}
			// Selection highlight — the proxy swaps this in for the fill while the component is individually
			// selected. Reported UNCONDITIONALLY (as the road-spline lambda does): GetUsedMaterials is not
			// re-queried when selection changes, so gating it on "is selected" would report it too late.
			OutMaterials.Add(Settings->SelectedLaneMatrtial.Get());
		});
	// Lofting descriptor double-click -> its custom asset editor. The descriptor is runtime (stage A3c), the
	// toolkit is editor — decoupled exactly like the scene-proxy factories above. PRO: the toolkit is
	// deleted in Free; unbound, the descriptor falls back to the default asset editor.
	FMetaRoadDelegates::OpenLoftingDescriptorEditorDelegate.BindLambda(
		[](const FAssetOpenArgs& OpenArgs, UObject* AssetToEdit) -> bool
		{
			TSharedRef<FLoftingDescriptorEditor> Editor(new FLoftingDescriptorEditor());
			Editor->InitEditor(OpenArgs.GetToolkitMode(), OpenArgs.ToolkitHost, AssetToEdit);
			return true;
		});
#endif // METAROAD_PRO
}

void FMetaRoadEditorModule::UnbindRuntimeDelegates()
{
	FMetaRoadDelegates::OpenLoftingDescriptorEditorDelegate.Unbind();
	FMetaRoadDelegates::CreateRoadSplineSceneProxyDelegate.Unbind();
	FMetaRoadDelegates::GetRoadSplineUsedMaterialsDelegate.Unbind();
	FMetaRoadDelegates::CreateMarkSplineSceneProxyDelegate.Unbind();
	FMetaRoadDelegates::GetMarkSplineUsedMaterialsDelegate.Unbind();
	FMetaRoadDelegates::CreateSidewalkSplineSceneProxyDelegate.Unbind();
	FMetaRoadDelegates::GetSidewalkSplineUsedMaterialsDelegate.Unbind();
	FMetaRoadDelegates::CreateCrosswalkSceneProxyDelegate.Unbind();
	FMetaRoadDelegates::GetCrosswalkUsedMaterialsDelegate.Unbind();
}

void FMetaRoadEditorModule::OnPostEngineInit()
{
	// Register the default road-spline visualizer (FRoadSplineComponentVisualizer) persistently — it stays
	// active even OUTSIDE the MetaRoad editor mode, so a selected road spline is always editable at the
	// spline-point level. The MetaRoad mode swaps it to sub-mode visualizers while active and restores it on
	// exit; the crosswalk visualizer stays mode-gated (see Activate/DeactivateEditing).
	FMetaRoadSelectionController::Get().RegisterDefaultVisualizer();

	// Register the Magnetic Spline visualizer persistently too (same rationale as the road-spline one) so a
	// selected UMagneticSplineComponent (Mark / Sidewalk) stays point-editable in and out of the MetaRoad editor
	// mode.
	//
	// Registered on the BASE, not per leaf: FindComponentVisualizer(UClass*) walks up the class hierarchy, so every
	// leaf resolves to this one entry. Listing leaves instead means a new leaf silently falls through to the ENGINE's
	// USplineComponent visualizer -- no error, just the wrong tool (no anchor markers, no Alt-drag linking). The
	// visualizer is type-agnostic (base magnetism only), so the base is where it belongs anyway.
#if METAROAD_PRO
	if (GUnrealEd && !GMagneticSplineVisualizer.IsValid())
	{
		GMagneticSplineVisualizer = MakeShared<FMagneticSplineComponentVisualizer>();
		GUnrealEd->RegisterComponentVisualizer(UMagneticSplineComponent::StaticClass()->GetFName(), GMagneticSplineVisualizer);
		GMagneticSplineVisualizer->OnRegister();
	}
#endif

	// Traffic controller visualizer (free feature — no PRO gate).
	if (GUnrealEd && !GTrafficControllerVisualizer.IsValid())
	{
		GTrafficControllerVisualizer = MakeShared<FMetaTrafficControllerVisualizer>();
		GUnrealEd->RegisterComponentVisualizer(UMetaTrafficController::StaticClass()->GetFName(), GTrafficControllerVisualizer);
		GTrafficControllerVisualizer->OnRegister();
	}

	FPropertyEditorModule& PropertyModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
	if (const FDetailLayoutCallback* SplineDetails = PropertyModule.GetClassNameToDetailLayoutNameMap().Find("SplineComponent"))
	{
		FSplineComponentDetailsFix::OriginalSplineDetails = *SplineDetails;
	}
	// Replace the engine's SplineComponent layout with our fix (its original is saved above so
	// UnregisterDetailCustomizations() can restore it). This override + RoadLaneAttributeProfile are
	// registered here (not at startup) because they need engine-registered layouts to already exist.
	PropertyModule.UnregisterCustomClassLayout("SplineComponent");
	PropertyModule.RegisterCustomClassLayout("SplineComponent", FOnGetDetailCustomizationInstance::CreateStatic(&FSplineComponentDetailsFix::MakeInstance));
	PropertyModule.RegisterCustomPropertyTypeLayout("RoadLaneAttributeProfile", FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FRoadLaneAttributeProfileDetails::MakeInstance));

	// Route viewport asset drops through our handler so attribute/profile assets can be dropped onto
	// the selected RoadLane (see UMetaRoadLevelEditorDragDropHandler). The handler chains to the
	// engine default for any other asset.
	if (GEditor)
	{
		if (!GEditor->OnCreateLevelEditorDragDropHandler().IsBound())
		{
			GEditor->OnCreateLevelEditorDragDropHandler().BindLambda([]() -> ULevelEditorDragDropHandler*
			{
				return NewObject<UMetaRoadLevelEditorDragDropHandler>(GEditor);
			});
		}
		else
		{
			UE_LOG(LogMetaRoad, Warning,
				TEXT("OnCreateLevelEditorDragDropHandler is already bound; MetaRoad drag-and-drop of attribute assets is disabled."));
		}
	}

	// Track whether any road spline is selected (drives FRoadSplineSceneProxy's dimming of unselected roads).
	// Event-driven via the editor selection-changed signal; seed the initial value once.
	SelectionChangedHandle = USelection::SelectionChangedEvent.AddRaw(this, &FMetaRoadEditorModule::OnEditorSelectionChanged);
	OnEditorSelectionChanged(nullptr);
}

void FMetaRoadEditorModule::OnEditorSelectionChanged(UObject* /*NewSelection*/)
{
	bool bAnySelected = false;
	bool bAnyNonSpline = false;
	if (GEditor)
	{
		for (FSelectionIterator It(GEditor->GetSelectedComponentIterator()); It; ++It)
		{
			if (Cast<URoadSplineComponent>(*It))
			{
				bAnySelected = true;
			}
#if METAROAD_PRO
			else if (Cast<UActorComponent>(*It) && !Cast<UMagneticSplineComponent>(*It))
#else
			else if (Cast<UActorComponent>(*It))
#endif
			{
				// A selected component that is not road-editing context (e.g. UMetaTrafficController):
				// the road proxies skip their hidden-material dimming (see IsRoadSelected()).
				// A magnetic spline IS road-editing context, so it is excluded above - in Free that type
				// does not exist and no component can be one.
				bAnyNonSpline = true;
			}
		}
	}
	bAnyRoadSplineSelected = bAnySelected;
	bNonSplineComponentSelected = bAnyNonSpline;
}

void FMetaRoadEditorModule::OnPreExit()
{
	bIsExiting = true;

	USelection::SelectionChangedEvent.Remove(SelectionChangedHandle);
	SelectionChangedHandle.Reset();

	if (GEditor)
	{
		GEditor->OnCreateLevelEditorDragDropHandler().Unbind();
	}

	if (GUnrealEd)
	{
		GUnrealEd->UnregisterComponentVisualizer(URoadSplineComponent::StaticClass()->GetFName());
		GUnrealEd->UnregisterComponentVisualizer(UMetaTrafficController::StaticClass()->GetFName());

#if METAROAD_PRO
		GUnrealEd->UnregisterComponentVisualizer(UMagneticSplineComponent::StaticClass()->GetFName());
		GUnrealEd->UnregisterComponentVisualizer(UCrosswalkComponent::StaticClass()->GetFName());
#endif
	}
	FMetaRoadSelectionController::Get().EndSelection();
	GCrosswalkVisualizer.Reset();
	GMagneticSplineVisualizer.Reset();
	GTrafficControllerVisualizer.Reset();
}

void FMetaRoadEditorModule::ActivateEditing()
{
	if (!GUnrealEd)
	{
		return;
	}

	// The road-spline visualizer is already registered (default Spline visualizer, persistent since startup) —
	// just ensure it's active; the mode adds the crosswalk visualizer on top.
	FMetaRoadSelectionController::Get().RegisterDefaultVisualizer();

#if METAROAD_PRO
	if (!GCrosswalkVisualizer.IsValid())
	{
		GCrosswalkVisualizer = MakeShared<FCrosswalkComponentVisualizer>();
		GUnrealEd->RegisterComponentVisualizer(UCrosswalkComponent::StaticClass()->GetFName(), GCrosswalkVisualizer);
		GCrosswalkVisualizer->OnRegister();
	}
#endif
}

void FMetaRoadEditorModule::DeactivateEditing()
{
	if (!GUnrealEd)
	{
		return;
	}

	// Leaving the mode does NOT unregister the road-spline visualizer — it stays active outside the mode.
	// Restore the default Spline sub-mode (the mode may have swapped it to Section/Offset/Width/Attribute).
	FMetaRoadSelectionController::Get().RegisterDefaultVisualizer();

#if METAROAD_PRO
	GUnrealEd->UnregisterComponentVisualizer(UCrosswalkComponent::StaticClass()->GetFName());
	GCrosswalkVisualizer.Reset();
#endif

	// Refresh the Details panel so the spline customization re-dispatches for the (now default Spline) sub-mode.
	FModuleManager::Get().GetModuleChecked<FPropertyEditorModule>("PropertyEditor").NotifyCustomizationModuleChanged();
	if (GEditor)
	{
		GEditor->NoteSelectionChange();
	}
}

#if METAROAD_PRO

void FMetaRoadEditorModule::BindZoneGraphDelegates()
{
	OnZoneGraphRequestRebuildHandle = UE::ZoneGraphDelegates::OnZoneGraphRequestRebuild.AddRaw(this, &FMetaRoadEditorModule::OnZoneGraphRequestRebuild);
	OnZoneGraphDataBuildDoneHandle = UE::ZoneGraphDelegates::OnZoneGraphDataBuildDone.AddRaw(this, &FMetaRoadEditorModule::OnZoneGraphDataBuildDone);

	// Bridge the runtime landscape-update requests to the editor-only landscape subsystem.
	FMetaRoadDelegates::RequestLandscapeUpdateDelegate.BindStatic(&UMetaRoadLandscapeSubsystem::HandleSplineLandscapeUpdateRequest);
	FMetaRoadDelegates::RequestActorLandscapeUpdateDelegate.BindStatic(&UMetaRoadLandscapeSubsystem::HandleActorLandscapeUpdateRequest);
}

void FMetaRoadEditorModule::UnbindZoneGraphDelegates()
{
	UE::ZoneGraphDelegates::OnZoneGraphRequestRebuild.Remove(OnZoneGraphRequestRebuildHandle);
	UE::ZoneGraphDelegates::OnZoneGraphDataBuildDone.Remove(OnZoneGraphDataBuildDoneHandle);

	FMetaRoadDelegates::RequestLandscapeUpdateDelegate.Unbind();
	FMetaRoadDelegates::RequestActorLandscapeUpdateDelegate.Unbind();
}

void FMetaRoadEditorModule::OnZoneGraphRequestRebuild()
{
}

void FMetaRoadEditorModule::OnZoneGraphDataBuildDone(const FZoneGraphBuildData& /*BuildData*/)
{
	// Prevent recursive call to OnZoneGraphDataBuildDone
	if (bPreventGraphDataBuildDone)
	{
		return;
	}

	UWorld* World = GEditor->GetEditorWorldContext().World();
	if (!World)
	{
		return;
	}

	UZoneGraphSubsystem* ZoneGraphSubsystem = World->GetSubsystem<UZoneGraphSubsystem>();
	if (!ZoneGraphSubsystem)
	{
		return;
	}

	// A PARTIALLY LOADED WORLD MUST NOT BUILD, because this export REPLACES rather than merges.
	//
	// The engine resets the storage before broadcasting, and everything below gathers roads with a
	// TActorIterator — which under World Partition means "the roads currently in memory". Building with one
	// region open therefore did not produce a smaller graph to be topped up later: it produced a graph
	// containing ONLY that region, saved over the one that covered the whole world, with no message. There
	// is one AZoneGraphData for a partitioned world (it is non-spatially-loaded by construction) and no
	// per-cell export to fall back on, so the only honest outcomes are "build it all" or "build none".
	//
	// Refusing keeps the existing graph intact, which is the recoverable half: the user loads the rest and
	// presses the button again. Building would have destroyed data that no later build can reconstruct
	// without first loading exactly what is missing now.
	if (const int32 UnloadedRoads = MetaRoad::CountUnloadedRoadActors(World); UnloadedRoads > 0)
	{
		UE_LOG(LogMetaRoad, Warning,
			TEXT("ZoneGraph build skipped: %d road actor(s) are not loaded. This export replaces the whole ")
			TEXT("ZoneGraph data for the level, so building now would drop the zones of every road outside ")
			TEXT("the loaded region. Load the remaining regions (World Partition outliner, or Load All) and ")
			TEXT("build again."),
			UnloadedRoads);
		return;
	}

	auto RegisteredZoneGraphData = ZoneGraphSubsystem->GetRegisteredZoneGraphData();

	// Gather every road actor carrying a committed snapshot — the data now lives on the AMetaRoad
	// itself (updated by preview / bake / the Details "Update" button), so there is no registration
	// lifecycle to track: enumerate on demand.
	TArray<AMetaRoad*> RoadActors;
	for (TActorIterator<AMetaRoad> It(World); It; ++It)
	{
		AMetaRoad* Road = *It;
		if (!Road || !Road->RoadSnapshot.HasData())
		{
			continue;
		}

		// IsOutOfDate(), not bStale — the third case is the one that used to pass in silence. A road with
		// Surface Storage = Transient loads with its contours DROPPED (they are index chains into a mesh that
		// was never saved), so HasData() is still true, the export finds no contour, and the road contributes
		// no zone with nothing said anywhere. Each reason needs a different action, so each is named.
		if (Road->RoadSnapshot.IsOutOfDate())
		{
			const TCHAR* Reason =
				Road->RoadSnapshot.HasUnloadedSurface()
					? TEXT("its surface was not loaded (Surface Storage is Transient), so it has no contours to export")
					: TEXT("it has been edited since its snapshot was built");
			UE_LOG(LogMetaRoad, Warning,
				TEXT("ZoneGraph build: road data of '%s' is out of date — %s. Press \"Update\" in the actor's Details (or rebuild the preview) to refresh it."),
				*Road->GetActorLabel(), Reason);
		}
		RoadActors.Add(Road);
	}

	TSet<ULevel*> SupportedLevels;

	// Find all Levels with road snapshots.
	//
	// bUseWithZoneGraph is tested HERE and nowhere else in this loop, and only for the spawn decision: a level
	// whose every road opts out has nothing to put in an AZoneGraphData, and spawning one anyway costs the user
	// an actor — under World Partition, an external-actor package — in every level of a project that uses
	// MetaRoad for meshes or PCG alone. The engine spawns only for levels that hold a shape, for the same
	// reason. The gathered list stays complete: the builder still folds an excluded road into its hash, which
	// is what makes turning the flag off remove the zones it had already built.
	for (const AMetaRoad* Road : RoadActors)
	{
		if (ULevel* OwningLevel = Road->GetLevel(); OwningLevel && Road->bUseWithZoneGraph)
		{
			SupportedLevels.Add(OwningLevel);
		}
	}

	// Remove worlds which already has data.
	for (const FRegisteredZoneGraphData& RegisteredData : RegisteredZoneGraphData)
	{
		if (RegisteredData.ZoneGraphData)
		{
			if (const ULevel* Level = RegisteredData.ZoneGraphData->GetLevel())
			{
				SupportedLevels.Remove(Level);
			}
		}
	}

	// Create new data for missing worlds.
	for (ULevel* Level : SupportedLevels)
	{
		FActorSpawnParameters SpawnInfo;
		SpawnInfo.OverrideLevel = Level;
		World->SpawnActor<AZoneGraphData>(AZoneGraphData::StaticClass(), SpawnInfo);
	}

	// After creating AZoneGraphData, they are automatically registered in the ZoneGraphSubsystem, so we update the list
	RegisteredZoneGraphData = ZoneGraphSubsystem->GetRegisteredZoneGraphData();
	if (RegisteredZoneGraphData.Num() == 0)
	{
		return;
	}

	TArray<AZoneGraphData*> AllZoneGraphData;
	AllZoneGraphData.Reserve(RegisteredZoneGraphData.Num());

	for (const FRegisteredZoneGraphData& RegisteredData : RegisteredZoneGraphData)
	{
		if (RegisteredData.ZoneGraphData)
		{
			AllZoneGraphData.Add(RegisteredData.ZoneGraphData);
		}
	}

	ZoneGraphBuilder.BuildAll(AllZoneGraphData, RoadActors);

	if (GetDefault<UMetaRoadEditorSettings>()->bCallZoneGraphDataBuildDone)
	{
		bPreventGraphDataBuildDone = true;
		UE::ZoneGraphDelegates::OnZoneGraphDataBuildDone.Broadcast({});
		bPreventGraphDataBuildDone = false;
	}

	/*
	if (GCurrentLevelEditingViewportClient)
	{
		GCurrentLevelEditingViewportClient->Invalidate();
	}
	*/
}
#endif

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FMetaRoadEditorModule, MetaRoadEditor)

