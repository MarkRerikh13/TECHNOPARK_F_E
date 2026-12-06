/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaTrafficControllerVisualizer.h"
#include "Components/RoadSplineComponent.h"
#include "Attributes/RoadLaneAttributeSignal.h"
#include "MetaRoadEditorSettings.h"
#include "Materials/MaterialInterface.h" // complete type for TSoftObjectPtr<UMaterialInterface>::LoadSynchronous
#include "EditorMode/MetaRoadSelectionController.h"
#include "Editor.h"
#include "EditorViewportClient.h"
#include "ScopedTransaction.h"
#include "SceneManagement.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "GameFramework/Actor.h"

#define LOCTEXT_NAMESPACE "FMetaTrafficControllerVisualizer"

IMPLEMENT_HIT_PROXY(HMetaTrafficSignalProxy, HComponentVisProxy);

namespace TrafficShellLocal
{
	// The Attribute sub-mode owns signal keys (selection, SOffset drag, its own hit proxies
	// at the SAME positions). Two visualizers drawing coincident HPP_Foreground proxies steal
	// each other's clicks, so the shell fully yields (no draw, no proxies, no menu) while
	// that sub-mode is active.
	bool ShouldYieldToAttributeMode()
	{
		return FMetaRoadSelectionController::Get().GetRoadSelectionMode() == ERoadSelectionMode::Attribute;
	}

	// The shell visualizes ONLY while a controller COMPONENT is individually selected
	// (components panel / details) - selecting the owning actor alone is not enough.
	// With several controllers selected on one actor, only the first selected one draws
	// the actor's signals (one pass per actor, as before).
	bool ShouldDrawForController(const UMetaTrafficController& Controller, const AActor& Owner)
	{
		if (!Controller.IsSelected())
		{
			return false;
		}
		TInlineComponentArray<UMetaTrafficController*> Controllers(&Owner);
		for (UMetaTrafficController* It : Controllers)
		{
			if (It && It->IsSelected())
			{
				return It == &Controller;
			}
		}
		return false;
	}
}

// -------------------------------------------------------------------------------------------------------------------------------------------------
// UMetaTrafficControllerVisualizerSelectionState

UMetaTrafficController* UMetaTrafficControllerVisualizerSelectionState::GetController() const
{
	return Cast<UMetaTrafficController>(ControllerPath.GetComponent());
}

void UMetaTrafficControllerVisualizerSelectionState::Reset()
{
	ControllerPath = FComponentPropertyPath();
	bSignalSelected = false;
	SelectedSignalId.Invalidate();
	SelectedSpline = nullptr;
	SelectedSectionIndex = INDEX_NONE;
	SelectedLaneIndex = 0;
	SelectedKeyIndex = INDEX_NONE;
	CachedWorldPos = FVector::ZeroVector;
}

// -------------------------------------------------------------------------------------------------------------------------------------------------
// FMetaTrafficControllerVisualizer

FMetaTrafficControllerVisualizer::FMetaTrafficControllerVisualizer()
{
	SelectionState = NewObject<UMetaTrafficControllerVisualizerSelectionState>(
		GetTransientPackage(), TEXT("MetaTrafficControllerVisualizerSelectionState"), RF_Transactional);
}

void FMetaTrafficControllerVisualizer::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(SelectionState);
}

URoadLaneAttributeDescriptor::FAttributeKeyRef FMetaTrafficControllerVisualizer::MakeSelectedKeyRef() const
{
	URoadLaneAttributeDescriptor::FAttributeKeyRef Ref;
	Ref.Spline = SelectionState->SelectedSpline;
	// Native descriptor class: keys authored under a Blueprint subclass descriptor draw fine
	// (value-type based visit) but resolve here only for the native class - v1 limitation.
	Ref.Descriptor = URoadLaneAttributeSignalDescriptor::StaticClass();
	Ref.SectionIndex = SelectionState->SelectedSectionIndex;
	Ref.LaneIndex = SelectionState->SelectedLaneIndex;
	Ref.KeyIndex = SelectionState->SelectedKeyIndex;
	return Ref;
}

bool FMetaTrafficControllerVisualizer::IsKeySelected(const URoadSplineComponent& Spline, int SectionIndex, int LaneIndex, int KeyIndex, const FGuid& SignalId) const
{
	if (!SelectionState->bSignalSelected)
	{
		return false;
	}
	if (SignalId.IsValid() && SelectionState->SelectedSignalId == SignalId)
	{
		return true;
	}
	return SelectionState->SelectedSpline == &Spline
		&& SelectionState->SelectedSectionIndex == SectionIndex
		&& SelectionState->SelectedLaneIndex == LaneIndex
		&& SelectionState->SelectedKeyIndex == KeyIndex;
}

void FMetaTrafficControllerVisualizer::DrawVisualization(const UActorComponent* Component, const FSceneView* View, FPrimitiveDrawInterface* PDI)
{
	if (TrafficShellLocal::ShouldYieldToAttributeMode())
	{
		return;
	}

	const UMetaTrafficController* Controller = Cast<UMetaTrafficController>(Component);
	AActor* Owner = Controller ? Controller->GetOwner() : nullptr;
	if (!Owner)
	{
		return;
	}

	if (!TrafficShellLocal::ShouldDrawForController(*Controller, *Owner))
	{
		return;
	}

	const URoadLaneAttributeSignalDescriptor* Descriptor = GetDefault<URoadLaneAttributeSignalDescriptor>();

	MetaRoad::ForEachSignalKey(*Owner, [&](URoadSplineComponent& Spline, int SectionIndex, int LaneIndex, FRoadLaneAttribute& Attribute, int KeyIndex, FRoadLaneAttributeValueSignal& Signal)
	{
		FVector Base, Head;
		if (!MetaRoad::GetSignalWorldPose(Spline, SectionIndex, LaneIndex, KeyIndex, Base, Head))
		{
			return true;
		}

		const bool bSelected = IsKeySelected(Spline, SectionIndex, LaneIndex, KeyIndex, Signal.SignalId);
		if (bSelected)
		{
			// Track edits: the gizmo/HUD follow the key as it moves.
			SelectionState->CachedWorldPos = Head;
		}

		PDI->SetHitProxy(new HMetaTrafficSignalProxy(Controller, Signal.SignalId, &Spline, SectionIndex, LaneIndex, KeyIndex, Head));

		// All geometry comes from the descriptor - the same override the Attribute sub-mode
		// calls. SetKeyHitProxy stays unbound: one proxy covers segment and handle here.
		URoadLaneAttributeDescriptor::FAttributeDrawParams Params;
		Params.PDI = PDI;
		Params.View = View;
		Params.UIVertexColorMaterial = GetDefault<UMetaRoadEditorSettings>()->UIVertexColorMaterial.LoadSynchronous();
		Params.Spline = &Spline;
		Params.Attribute = &Attribute;
		Params.SectionIndex = SectionIndex;
		Params.LaneIndex = LaneIndex;
		Params.AttributeIndex = KeyIndex;
		Params.bLowAccent = false;
		Params.bIsAttributeSelected = bSelected;
		Descriptor->Draw(Params);

		PDI->SetHitProxy(nullptr);
		return true;
	});
}

void FMetaTrafficControllerVisualizer::DrawVisualizationHUD(const UActorComponent* Component, const FViewport* Viewport, const FSceneView* View, FCanvas* Canvas)
{
	if (TrafficShellLocal::ShouldYieldToAttributeMode())
	{
		return;
	}

	const UMetaTrafficController* Controller = Cast<UMetaTrafficController>(Component);
	AActor* Owner = Controller ? Controller->GetOwner() : nullptr;
	if (!Owner || !SelectionState->bSignalSelected)
	{
		return;
	}
	if (!TrafficShellLocal::ShouldDrawForController(*Controller, *Owner))
	{
		return;
	}

	URoadLaneAttributeDescriptor::FAttributeHUDParams Params;
	Params.Key = MakeSelectedKeyRef();
	Params.View = View;
	Params.Canvas = Canvas;
	GetDefault<URoadLaneAttributeSignalDescriptor>()->DrawHUD(Params);
}

bool FMetaTrafficControllerVisualizer::VisProxyHandleClick(FEditorViewportClient* InViewportClient, HComponentVisProxy* VisProxy, const FViewportClick& Click)
{
	if (!VisProxy || !VisProxy->Component.IsValid() || !VisProxy->IsA(HMetaTrafficSignalProxy::StaticGetType()))
	{
		return false;
	}

	const HMetaTrafficSignalProxy* Proxy = static_cast<HMetaTrafficSignalProxy*>(VisProxy);
	UMetaTrafficController* Controller = const_cast<UMetaTrafficController*>(Cast<UMetaTrafficController>(VisProxy->Component.Get()));
	if (!Controller)
	{
		return false;
	}

	const FScopedTransaction Transaction(LOCTEXT("SelectTrafficSignal", "Select Traffic Signal"));
	SelectionState->Modify();

	SelectionState->ControllerPath = FComponentPropertyPath(Controller);
	SelectionState->bSignalSelected = true;
	SelectionState->SelectedSignalId = Proxy->SignalId;
	SelectionState->SelectedSpline = Proxy->Spline.Get();
	SelectionState->SelectedSectionIndex = Proxy->SectionIndex;
	SelectionState->SelectedLaneIndex = Proxy->LaneIndex;
	SelectionState->SelectedKeyIndex = Proxy->KeyIndex;
	SelectionState->CachedWorldPos = Proxy->WorldPos;

	GEditor->RedrawLevelEditingViewports(true);
	return true;
}

bool FMetaTrafficControllerVisualizer::GetWidgetLocation(const FEditorViewportClient* ViewportClient, FVector& OutLocation) const
{
	if (SelectionState->bSignalSelected && SelectionState->GetController())
	{
		OutLocation = SelectionState->CachedWorldPos;
		return true;
	}
	return false;
}

bool FMetaTrafficControllerVisualizer::HandleInputDelta(FEditorViewportClient* ViewportClient, FViewport* Viewport, FVector& DeltaTranslate, FRotator& DeltaRotate, FVector& DeltaScale)
{
	// Signals are placed/moved in Attribute mode; consume gizmo drags so they do not
	// fall through and move the whole actor.
	return SelectionState->bSignalSelected && SelectionState->GetController() != nullptr;
}

TSharedPtr<SWidget> FMetaTrafficControllerVisualizer::GenerateContextMenu() const
{
	if (TrafficShellLocal::ShouldYieldToAttributeMode())
	{
		return TSharedPtr<SWidget>();
	}
	if (!SelectionState->bSignalSelected || !SelectionState->GetController())
	{
		return TSharedPtr<SWidget>();
	}

	FMenuBuilder MenuBuilder(true, nullptr);
	GetDefault<URoadLaneAttributeSignalDescriptor>()->GenerateContextMenuSections(MenuBuilder, MakeSelectedKeyRef());
	return MenuBuilder.MakeWidget();
}

void FMetaTrafficControllerVisualizer::EndEditing()
{
	// Preserve state across undo/redo-driven re-entry (crosswalk pattern).
	if (!GIsTransacting)
	{
		SelectionState->Reset();
	}
}

UActorComponent* FMetaTrafficControllerVisualizer::GetEditedComponent() const
{
	return SelectionState->GetController();
}

void FMetaTrafficControllerVisualizer::SetActiveController(UMetaTrafficController* Controller)
{
	if (SelectionState->GetController() == Controller)
	{
		return;
	}
	SelectionState->ControllerPath = Controller ? FComponentPropertyPath(Controller) : FComponentPropertyPath();
	SelectionState->bSignalSelected = false;

	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(true);
	}
}

#undef LOCTEXT_NAMESPACE
