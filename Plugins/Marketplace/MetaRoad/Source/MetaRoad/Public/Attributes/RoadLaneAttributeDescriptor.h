/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once
#include "Engine/DataAsset.h"
#include "Templates/SubclassOf.h"
#include "Attributes/RoadLaneAttribute.h"
#include "StructUtils/StructView.h"
#include "Engine/Blueprint.h"
#include "RoadLaneAttributeDescriptor.generated.h"

class URoadSplineComponent;
class URoadLaneAttributeDescriptor;
class UMaterialInterface;
class FPrimitiveDrawInterface;
class FMenuBuilder;
class FViewport;
class FSceneView;
class FCanvas;
struct FAssetOpenArgs;

/**
 * This class is used to register new road lane attribute types in UE. See https://unrealdrive.readthedocs.io/en/latest/RoadModel.html#lane-attributes.
 */
UCLASS(Abstract, BlueprintType, Blueprintable)
class METAROAD_API URoadLaneAttributeDescriptor : public UObject
{
	GENERATED_BODY()

public:

#if WITH_EDITORONLY_DATA
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FName Category = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FText LabelOverride;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FText ToolTipOverride;
#endif

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnAttributeBeginDestroyDelegate, URoadLaneAttributeDescriptor*);
	static FOnAttributeBeginDestroyDelegate OnAttributeBeginDestroy;

public:
	virtual void BeginDestroy() override;

	virtual TConstStructView<FRoadLaneAttributeValue> GetAttributeValueTemplate() const;

	/** Called right after a new key was created (its Value is a copy of the descriptor
	 *  template or of a neighbour key). Lets a descriptor initialize per-key identity -
	 *  e.g. assign a fresh FRoadLaneAttributeValueSignal::SignalId - inside the add-key
	 *  transaction, so value copies never leak duplicated identity. Default: no-op. */
	virtual void InitializeNewKey(FRoadLaneAttributeKey& Key) const {}

#if WITH_EDITOR

	virtual FText GetDisplayName() const;
	virtual FText GetToolTip() const;
	virtual FText GetAssetDisplayName() const;
	virtual FSlateIcon GetIcon() const;
	virtual bool OpenCustomAssetEditor(const FAssetOpenArgs& OpenArgs)  { return false; }

	//~ Host-hook param structs are NESTED in the descriptor class (subclasses see them
	//  unqualified; hosts spell URoadLaneAttributeDescriptor::F...). Keep new ones here too.

	/**
	 * Address of one attribute key inside a road layout (transient, editor-side).
	 * The common context for descriptor-hosted visualization hooks (DrawHUD /
	 * GenerateContextMenuSections): a host hands the descriptor the key the user is
	 * looking at; the descriptor resolves it against the live layout on demand.
	 */
	struct METAROAD_API FAttributeKeyRef
	{
		URoadSplineComponent* Spline = nullptr;
		TSubclassOf<URoadLaneAttributeDescriptor> Descriptor;
		int SectionIndex = INDEX_NONE;
		int LaneIndex = 0;       // MetaRoad::ZeroLaneIndex = section centre line
		int KeyIndex = INDEX_NONE;

		/** Resolves against the layout; null when the address went stale. */
		FRoadLaneAttribute* GetAttribute() const;
		FRoadLaneAttributeKey* GetKey() const;
		bool IsResolved() const { return GetKey() != nullptr; }
	};

	/** Per-key HUD pass context (see DrawHUD).
	 *  Hosts invoke the HUD pass only for the SELECTED key, so the ref is always selected. */
	struct METAROAD_API FAttributeHUDParams
	{
		FAttributeKeyRef Key;
		const FSceneView* View = nullptr;
		FCanvas* Canvas = nullptr;
	};

	struct METAROAD_API FAttributeDrawParams
	{
		FPrimitiveDrawInterface* PDI = nullptr;
		/** Scene view of the PDI pass - for screen-space sizing / distance culling in Draw().
		 *  Optional: hosts SHOULD fill it, descriptors must tolerate null. */
		const FSceneView* View = nullptr;
		/** Editor UI vertex-color material for filled helper geometry (DrawUtils::DrawScreenSizedDisc
		 *  etc.). Filled by hosts from UMetaRoadEditorSettings::UIVertexColorMaterial - the runtime
		 *  module cannot reach the editor settings itself. May be null; descriptors must tolerate it. */
		UMaterialInterface* UIVertexColorMaterial = nullptr;
		const URoadSplineComponent* Spline = nullptr;
		const FRoadLaneAttribute* Attribute = nullptr;
		int SectionIndex = INDEX_NONE;
		int LaneIndex = 0;       // MetaRoad::ZeroLaneIndex = section centre line
		int AttributeIndex = INDEX_NONE;
		bool bLowAccent = false;
		bool bIsAttributeSelected = false;

		/** Editor-side hook: switches the active PDI hit proxy from the host's SEGMENT proxy
		 *  to its KEY-HANDLE proxy (HRoadLaneAttributeKeyVisProxy in the attribute sub-mode).
		 *  A descriptor calls it at most once, right before drawing the final key-handle
		 *  primitives - nothing may be drawn under the segment proxy afterwards. Unbound
		 *  (e.g. the traffic shell uses one proxy for everything) = keep the current proxy. */
		TFunction<void()> SetKeyHitProxy;

		/** [S0, S1] of this key's validity segment.
		 *  bInTrafficDirection = false: geometric order - [key S, next key S], lane/section end
		 *  fallback for the last key. true: traffic order - identical for forward lanes and the
		 *  centre line, but a REVERSE lane mirrors toward decreasing S: [previous key S, key S],
		 *  lane start fallback for the first key. */
		TPair<double, double> GetRange(bool bInTrafficDirection = false) const;

		UE_DEPRECATED(3.1, "Use GetRange() instead.")
		TPair<double, double> GetRang() const { return GetRange(); }

		/** The house accent scheme for attribute geometry: selected key -> SelectedColor,
		 *  unselected lane (bLowAccent) -> dimmed BaseColor, else BaseColor. */
		FColor ResolveAccentColor(const FColor& BaseColor) const;
	};

	/** Complete per-key visualization: the attribute segment [key S, next key S] AND the key
	 *  handle. Called once per key by every host (attribute sub-mode, traffic shell). Draw
	 *  handle primitives LAST, after invoking Params.SetKeyHitProxy (see above). The default
	 *  implementation draws the lane-border strip + DrawStandardKeyHandle(). */
	virtual void Draw(const FAttributeDrawParams& Params) const;
	virtual bool CanBeAddedTo(const URoadSplineComponent* Spline, int SectionIndex, int LaneIndex) const;

	/** HUD pass, called by hosts from their DrawVisualizationHUD for the SELECTED key only.
	 *  Stateless (CDO) - everything comes through Params. Default: no-op. */
	virtual void DrawHUD(const FAttributeHUDParams& Params) const {}

	/** Appends attribute-specific sections to a right-click menu opened on Key.
	 *  Entries MUST be FUIAction lambdas - host command lists differ (attribute sub-mode
	 *  vs the traffic-controller shell visualizer). Default: no-op. */
	virtual void GenerateContextMenuSections(FMenuBuilder& InMenuBuilder, const FAttributeKeyRef& Key) const {}

protected:
	/** The standard 14px key-handle point at the key's anchor. Applies the selected-lane gate
	 *  (!Params.bLowAccent) and the SetKeyHitProxy switch. Overriders that keep the default
	 *  handle call this at the END of their Draw(). HandleColor = the unselected handle color,
	 *  owned explicitly by each Draw() (a selected key always draws SelectedColor). */
	void DrawStandardKeyHandle(const FAttributeDrawParams& Params, const FColor& HandleColor) const;

#endif
};

UCLASS()
class METAROAD_API URoadLaneAttributeDescriptorBlueprint : public UBlueprint
{
	GENERATED_BODY()

	// UBlueprint interface
	//virtual bool SupportedByDefaultBlueprintFactory() const override { return false; }
	//virtual bool AlwaysCompileOnLoad() const override { return true; }
	// End of UBlueprint interface
};

