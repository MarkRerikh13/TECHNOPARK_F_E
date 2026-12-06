/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/GCObject.h"
#include "ComponentVisualizer.h"
#include "ComponentUtils.h"
#include "Components/MetaTrafficController.h"
#include "Attributes/RoadLaneAttributeDescriptor.h" // nested FAttributeKeyRef (cannot be forward-declared)
#include "MetaTrafficControllerVisualizer.generated.h"

class URoadSplineComponent;

/** Click target for one signal key (point + head). Component = the controller component
 *  whose DrawVisualization pass emitted it (routing only - the descriptor logic is
 *  controller-agnostic). Carries the layout address so actions can resolve the key. */
struct HMetaTrafficSignalProxy : public HComponentVisProxy
{
	DECLARE_HIT_PROXY();

	FGuid SignalId;
	TWeakObjectPtr<URoadSplineComponent> Spline;
	int32 SectionIndex;
	int32 LaneIndex;
	int32 KeyIndex;
	FVector WorldPos;

	HMetaTrafficSignalProxy(const UActorComponent* InComponent, const FGuid& InSignalId, URoadSplineComponent* InSpline,
		int32 InSectionIndex, int32 InLaneIndex, int32 InKeyIndex, const FVector& InWorldPos)
		: HComponentVisProxy(InComponent, HPP_Foreground)
		, SignalId(InSignalId)
		, Spline(InSpline)
		, SectionIndex(InSectionIndex)
		, LaneIndex(InLaneIndex)
		, KeyIndex(InKeyIndex)
		, WorldPos(InWorldPos)
	{}

	virtual EMouseCursor::Type GetMouseCursor() override
	{
		return EMouseCursor::Crosshairs;
	}
};

UCLASS(Transient)
class UMetaTrafficControllerVisualizerSelectionState : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FComponentPropertyPath ControllerPath;

	UPROPERTY()
	bool bSignalSelected = false;

	UPROPERTY()
	FGuid SelectedSignalId;

	// Layout address of the selected key (see HMetaTrafficSignalProxy)
	UPROPERTY()
	TObjectPtr<URoadSplineComponent> SelectedSpline;

	UPROPERTY()
	int32 SelectedSectionIndex = INDEX_NONE;

	UPROPERTY()
	int32 SelectedLaneIndex = 0;

	UPROPERTY()
	int32 SelectedKeyIndex = INDEX_NONE;

	UPROPERTY()
	FVector CachedWorldPos = FVector::ZeroVector;

	UMetaTrafficController* GetController() const;
	void Reset();
};

/**
 * THIN shell around URoadLaneAttributeSignalDescriptor's descriptor-hosted visualization:
 * it only provides what a shared CDO cannot - the engine FComponentVisualizer callbacks,
 * per-user selection state, hit-proxy routing and the Details bridge. ALL drawing, HUD
 * and context-menu content is delegated to the descriptor (single source of truth with
 * the Attribute sub-mode). Registered persistently (GMagneticSplineVisualizer pattern).
 */
class FMetaTrafficControllerVisualizer : public FComponentVisualizer, public FGCObject
{
public:
	FMetaTrafficControllerVisualizer();

	//~ FComponentVisualizer
	virtual void DrawVisualization(const UActorComponent* Component, const FSceneView* View, FPrimitiveDrawInterface* PDI) override;
	virtual void DrawVisualizationHUD(const UActorComponent* Component, const FViewport* Viewport, const FSceneView* View, FCanvas* Canvas) override;
	virtual bool VisProxyHandleClick(FEditorViewportClient* InViewportClient, HComponentVisProxy* VisProxy, const FViewportClick& Click) override;
	virtual bool GetWidgetLocation(const FEditorViewportClient* ViewportClient, FVector& OutLocation) const override;
	virtual bool HandleInputDelta(FEditorViewportClient* ViewportClient, FViewport* Viewport, FVector& DeltaTranslate, FRotator& DeltaRotate, FVector& DeltaScale) override;
	virtual TSharedPtr<SWidget> GenerateContextMenu() const override;
	virtual void EndEditing() override;
	virtual UActorComponent* GetEditedComponent() const override;
	//~ End FComponentVisualizer

	//~ FGCObject
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FMetaTrafficControllerVisualizer"); }
	//~ End FGCObject

	/** Details bridge: routes GetEditedComponent to the controller shown in the Details panel. */
	void SetActiveController(UMetaTrafficController* Controller);

private:
	/** The selected key as a descriptor-hook context. */
	URoadLaneAttributeDescriptor::FAttributeKeyRef MakeSelectedKeyRef() const;

	bool IsKeySelected(const URoadSplineComponent& Spline, int SectionIndex, int LaneIndex, int KeyIndex, const FGuid& SignalId) const;

private:
	TObjectPtr<UMetaTrafficControllerVisualizerSelectionState> SelectionState;
};
