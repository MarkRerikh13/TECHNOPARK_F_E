/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Attributes/RoadLaneAttributeDescriptor.h"
#include "Components/SplineMeshComponent.h"
#include "PhysicsEngine/BodyInstance.h"
#include "Engine/CollisionProfile.h"
#include "RoadLaneAttributeGenerate.generated.h"

struct FReferenceSplineMeshParams;

/** Controls the anchor point used for lane-width mapping and LeftWidth/RightWidth calculation.
 *  Auto: anchor = geometric center of the lane/road; Alpha is ignored for positioning.
 *  Fixed: anchor driven by FRoadLaneAttributeGenerateValue::Alpha (0=inner edge, 0.5=center, 1=outer). */
UENUM(BlueprintType)
enum class ERoadLaneAlignment : uint8
{
	Fixed  UMETA(DisplayName = "Fixed (Use Alpha)"),
	Auto   UMETA(DisplayName = "Auto (Geometric Center)"),
};

/**
 * Base value struct for curve-like lane attributes (SplineMesh, Component, Actor, Lofting).
 *
 * Each key of a FRoadLaneAttribute holds one instance of this struct (or a subclass).
 * The central concept is the **anchor point** — the R-coordinate on the road surface where
 * X=0 of the generated cross-section or mesh lands:
 *
 *   Alignment == Auto  → anchor = geometric centre of the lane or road zone
 *   Alignment == Fixed → anchor driven by Alpha:
 *     · Non-centre lane: LeftR + Alpha × LaneWidth
 *     · Centre lane (ZeroLaneIndex) piecewise through road reference (R=0):
 *         Alpha=0.0 → LeftR, Alpha=0.5 → R=0, Alpha=1.0 → RightR
 *
 * Cubic-interpolated fields (Alpha, Scale, Offset, Roll) are blended between adjacent keys
 * via FRoadLaneAttributeGenerateValue::Interpolate(). All other fields are stepped.
 *
 * Subclasses (e.g. FRoadLaneAttributeLoftingValue) add their own payload and override
 * Interpolate() — they must NOT call Super::Interpolate() and must manually copy every
 * stepped field from the base (Alignment, bIsReverse, etc.).
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLaneAttributeGenerateValue : public FRoadLaneAttributeValue
{
	GENERATED_USTRUCT_BODY()

	virtual ~FRoadLaneAttributeGenerateValue() {}

	/** Lateral position within the lane: 0 = inner edge, 0.5 = center, 1 = outer edge.
	 *  Ignored when Alignment == Auto (anchor is always the geometric centre). */
	UPROPERTY(EditAnywhere, Category = AttributeKey, meta = (UIMin = -5.0, ClampMin = -5.0, UIMax = 5.0, ClampMax = 5.0, EditCondition = "Alignment == ERoadLaneAlignment::Fixed", EditConditionHides))
	double Alpha = 0.5;

	/** Per-axis scale of the cross-section shape (X = lateral, Y = vertical). */
	UPROPERTY(EditAnywhere, Category = AttributeKey);
	FVector2D Scale = { 1.0, 1.0 };

	/** Translation of the cross-section relative to the road surface [cm] (X = lateral / R, Y = vertical / H). */
	UPROPERTY(EditAnywhere, Category = AttributeKey, meta = (ForceUnits = "cm"));
	FVector2D Offset = {};

	/** Rotation of the cross-section around the road S-axis [degrees]. */
	UPROPERTY(EditAnywhere, Category = AttributeKey, meta = (ForceUnits = "Degrees"));
	double Roll = 0.0;

	/** Mirrors the cross-section along its lateral axis (left ↔ right flip).
	 *  All adjacent attribute segments sharing a continuous strip must use the same value. */
	UPROPERTY(EditAnywhere, Category = AttributeKey);
	bool bIsReverse = false;

	/** If true, this key's segment is skipped and any active strip is flushed. */
	UPROPERTY(EditAnywhere, Category = AttributeKey);
	bool bSkipSegment = false;

	/** Controls where X=0 of the cross-section profile is anchored within the lane/road width,
	 *  and how LeftWidth/RightWidth are computed for FReferenceSplineMeshParams.
	 *  Auto: geometric center of the lane (Alpha ignored for positioning).
	 *  Fixed: position given by Alpha (0=inner edge, 0.5=center, 1=outer edge). */
	UPROPERTY(EditAnywhere, Category = AttributeKey)
	ERoadLaneAlignment Alignment = ERoadLaneAlignment::Fixed;

	/** If true, LeftWidth overrides the computed left extent from the anchor point. */
	UPROPERTY(EditAnywhere, Category = AttributeKey)
	bool OverrideLeftWidth = false;

	/** If true, RightWidth overrides the computed right extent from the anchor point. */
	UPROPERTY(EditAnywhere, Category = AttributeKey)
	bool OverrideRightWidth = false;

	/** Override for the distance [cm] from the anchor to the left zone boundary.
	 *  Active when OverrideLeftWidth = true. */
	UPROPERTY(EditAnywhere, Category = AttributeKey, meta = (EditCondition = "OverrideLeftWidth", ClampMin = 0.0, ForceUnits = "cm"))
	double LeftWidth = 500.0;

	/** Override for the distance [cm] from the anchor to the right zone boundary.
	 *  Active when OverrideRightWidth = true. */
	UPROPERTY(EditAnywhere, Category = AttributeKey, meta = (EditCondition = "OverrideRightWidth", ClampMin = 0.0, ForceUnits = "cm"))
	double RightWidth = 500.0;

	virtual bool Interpolate(const UScriptStruct* ValueType, const FRoadLaneAttributeValue* Other, float Alpha, FRoadLaneAttributeValue* Out) const override;
	virtual bool CanInterpolate() const { return true; }
	virtual bool SupportsAlphaEditing() const override { return true; }
	virtual bool SetKeyAlpha(double InAlpha) override
	{
		Alpha = FMath::Clamp(InAlpha, 0.0, 1.0);
		return true;
	}
	virtual double GetKeyAlpha() const override { return (Alignment == ERoadLaneAlignment::Auto) ? 0.5 : Alpha; }
	virtual double GetCenterLaneROffset(double InLeftR, double InRightR) const override;
	virtual bool SetAlphaFromROffset(double AnchorR, double LaneInnerR, double LaneOuterR, bool bIsZeroLane) override;
};

/**
 * Road-aware per-segment parameters for a curve attribute, produced by FSplineMeshOp and consumed
 * by URoadLaneAttributeGenerateDescriptor::GenerateAsset().
 *
 * Population pipeline (all inside FSplineMeshOp::CalculateResult):
 *   1. MakePolylineSpline()        — traces the anchor path via GetRoadPosition(), taking
 *                                    Alignment and Alpha into account. For ZeroLaneIndex
 *                                    uses the 2-arg GetRoadPosition(SOffset, TotalR) because the
 *                                    4-arg overload ignores Alpha for the centre lane.
 *   2. ComputeWidths()             — derives (LeftWidth, RightWidth) from EvalLaneROffset();
 *                                    OverrideLeftWidth / OverrideRightWidth bypass road data.
 *   3. CompletePolyline()          — Arc-length-interpolates Scale/Offset/Roll/Widths on vertices
 *                                    that fall between attribute keys.
 *   4. BuildPolylineSplineCurves() — Converts the vertex list to FSplineCurves (arc-length
 *                                    re-parametrization) + per-field FInterpCurve objects.
 *   5. BuildSplineMeshSegments()   — Cuts the strip at N knots ≈LengthOfSegment cm apart. Every knot is
 *                                    sampled ONCE (position, unit direction, Scale/Offset/Roll/Widths)
 *                                    and both segments meeting there copy the same values, so a joint
 *                                    is seamless by construction. Only the tangent MAGNITUDES are fitted
 *                                    per segment (SplineFitUtils::FitHermiteTangents with the endpoint
 *                                    directions pinned) — see FSplineMeshKnot in
 *                                    MetaRoadMeshBuild/Private/MetaRoadMeshBuild/Ops/SplineMeshSegmentBuilder.h.
 *
 * Consequence for a GenerateAsset() override: consecutive segments already agree on every Start/End
 * field, so a mesh swept from them meets its neighbour exactly. Do NOT re-derive a segment's frame from
 * its own chord or re-normalize its tangents differently at the two ends — that is what reopens the gaps.
 *
 * StartScale / EndScale ← FRoadLaneAttributeGenerateValue::Scale (cubic-interpolated)
 * StartOffset / EndOffset ← FRoadLaneAttributeGenerateValue::Offset (cubic-interpolated)
 * Start/EndLeftWidth, Start/EndRightWidth ← ComputeWidths() or OverrideLeft/RightWidth
 *
 * Extends FSplineMeshParams with Left/RightWidth fields and Profile pointer.
 * Convertible to/from FSplineMeshParams via constructor and cast operator.
 */
USTRUCT(BlueprintType)
struct METAROAD_API FReferenceSplineMeshParams
{
	GENERATED_USTRUCT_BODY()

	FReferenceSplineMeshParams() = default;
	FReferenceSplineMeshParams(const FSplineMeshParams& Other);

	/** Start location of spline, in component space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	FVector StartPos{};

	/** Start tangent of spline, in component space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	FVector StartTangent{};

	/** X and Y scale applied to mesh at start of spline. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh, AdvancedDisplay)
	FVector2D StartScale{ 1.0 };

	/** Roll around spline applied at start, in radians. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh, AdvancedDisplay)
	float StartRoll{};

	/** Roll around spline applied at end, in radians. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh, AdvancedDisplay, meta = (DisplayAfter = "EndTangent"))
	float EndRoll{};

	/** Starting offset of the mesh from the spline, in component space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh, AdvancedDisplay)
	FVector2D StartOffset{};

	/** End location of spline, in component space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	FVector EndPos{};

	/** X and Y scale applied to mesh at end of spline. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh, AdvancedDisplay)
	FVector2D EndScale{ 1.0 };

	/** End tangent of spline, in component space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	FVector EndTangent{};

	/** Ending offset of the mesh from the spline, in component space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh, AdvancedDisplay)
	FVector2D EndOffset{};

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	bool bAlignWorldUpVector = false;

	/** Distance [cm] from the attribute position to the left lane/road boundary at segment start.
	 *  Center lane (ZeroLaneIndex): distance from road reference line to the leftmost road edge.
	 *  Per-lane: Alpha * LaneWidth (distance from attribute to the inner/left lane boundary). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	float StartLeftWidth = 0.f;

	/** Distance [cm] from the attribute position to the right lane/road boundary at segment start.
	 *  Center lane: distance from road reference to the rightmost road edge.
	 *  Per-lane: (1 - Alpha) * LaneWidth. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	float StartRightWidth = 0.f;

	/** Distance [cm] from the attribute position to the left lane/road boundary at segment end. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	float EndLeftWidth = 0.f;

	/** Distance [cm] from the attribute position to the right lane/road boundary at segment end. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	float EndRightWidth = 0.f;

	/** True when this segment is the FIRST / LAST of its continuous run AND a cap window was reserved there —
	 *  i.e. the descriptor asked for a Start / End mesh. They say "a cap belongs here", not merely "this is the
	 *  first piece": a descriptor with no cap mesh never sees either set, and a closed loop, having no ends,
	 *  never sets them at all. Both true only for a run that came out one segment long.
	 *  "First" follows the SWEPT MESH, not the road: the reference curve is already reversed by bIsReverse /
	 *  bReversSplineDirection before it is cut. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	bool bIsRunStart = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = SplineMesh)
	bool bIsRunEnd = false;

	/** Drops bIsRunStart/bIsRunEnd, bAlignWorldUpVector and the four width fields — deliberately: they are read
	 *  by the DESCRIPTOR (to pick a mesh, to place sub-objects), and USplineMeshComponent has no use for them. */
	operator FSplineMeshParams() const;
};

/** Controls how the polyline is divided into GenerateAsset() calls. */
UENUM(BlueprintType)
enum class ERoadLaneAttributeGenerateSampler : uint8
{
	/** Splits total arc-length into N ≈ LengthOfSegment intervals (default) */
	ByLengthOfSegment  UMETA(DisplayName = "By Length of Segment"),

	/** One segment per adjacent attribute key pair; LengthOfSegment is ignored.
	 *  N keys → N-1 segments. Use ComponentToSegmentAlign/ActorToSegmentAlign
	 *  to position the object within each key interval. */
	BetweenKeys        UMETA(DisplayName = "Between Keys"),
};

/**
 * Base for the attributes that place objects repeating along a lane - guardrails, barriers, fences, kerbs,
 * lamp posts, bollards, cable ducts, power lines.
 *
 * The lane stretch between keys is chopped into segments of roughly Length Of Segment centimetres, and one
 * object is produced per segment, following the road through every curve and slope. Keys control WHERE across
 * the lane the object sits (Alignment / Alpha), plus its scale, offset, roll and mirroring - and those blend
 * smoothly between keys, so a barrier can lean or drift aside gradually. Set Skip Segment on a key to leave a
 * gap, for instance at a junction mouth.
 *
 * Ready-made attributes derive from it - Spline Mesh, Spline Component, Spline Actor. To generate something
 * they cannot, make a Blueprint from THIS class and implement the events below.
 *
 * Can be placed on any lane and on the section centre line, where the anchor spans the whole road width.
 *
 *
 * WRITING YOUR OWN IN BLUEPRINT
 *
 * Three events fire while the road builds. Each receives Target Actor (the generated road actor to put things
 * on) and Is Preview (true for the live preview, false for a real Bake - useful to keep previews cheap):
 *   Begin Generate Asset - once per road actor, before any segment. Create the one shared component here.
 *   Generate Asset       - once per segment. Spline Mesh Params describes that segment.
 *   End Generate Asset   - once per road actor, after the last segment. Finalize here (rebuild an instanced
 *                          mesh's tree, update bounds, ...).
 *
 * Nodes for placing geometry, all callable from those events:
 *   Calc Slice Transform At Spline Offset - world transform at a fractional point along the segment
 *                                           (0 = start, 0.5 = middle, 1 = end). This is what you feed to
 *                                           Add Instance for an instanced static mesh.
 *   Calc Widths At Spline Offset          - the lane's left/right width at that same point, for geometry that
 *                                           has to span the lane.
 *
 * Nodes for creating components - USE THESE, NOT the built-in "Add Component" node. A component added the
 * usual way is destroyed the next time the actor is rebuilt (a move, a property edit, loading the level), so
 * it renders for a while and then silently disappears:
 *   Get Or Add Generated Component - one shared component: creates it on the first call, finds it afterwards.
 *                                    Make it in Begin Generate Asset, fetch it in every Generate Asset.
 *   Add Generated Component        - a new component on every call, for one component per segment.
 *   Get Default Component          - finds only, returns nothing if absent.
 *
 * The descriptor is shared by every road in the project, so it must stay stateless: do NOT store the component
 * (or anything else) in a Blueprint variable on it - the next road would overwrite it. Keep state on Target
 * Actor and look it up with the nodes above; that is what their Tag pin is for.
 */
UCLASS(Abstract, BlueprintType, Blueprintable, DisplayName = "Generate")
class METAROAD_API URoadLaneAttributeGenerateDescriptor : public URoadLaneAttributeDescriptor
{
	GENERATED_BODY()

	//~ C++ side: FSplineMeshOp reads FRoadLaneAttributeGenerateValue keys from the lane, builds a set of
	//  FReferenceSplineMeshParams (one per LengthOfSegment), and calls GenerateAsset() once per segment on the
	//  descriptor CDO. Subclasses override GenerateAsset() directly instead of implementing the BP event.

public:

	/** Default attribute value applied to the lane. Acts as the initial key when no keys exist,
	 *  and determines Alignment/Alpha used for anchor placement by FSplineMeshOp. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FRoadLaneAttributeGenerateValue AttributeValueTemplate{};

	/** Target arc-length of each generated segment [cm]. FSplineMeshOp subdivides the lane span into
	 *  N = round(Length / this) segments of Length / N each, so they all come out EQUAL and only approximately
	 *  this long. The exceptions are the two cap segments a descriptor may reserve (see GetStartCapLength),
	 *  which take their own length instead. Ignored when Sampler == BetweenKeys. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute, meta = (UIMin = 1.0, ClampMin = 1.0, EditCondition = "Sampler == ERoadLaneAttributeGenerateSampler::ByLengthOfSegment"))
	double LengthOfSegment = 1500;

	/** Controls how the polyline is subdivided into GenerateAsset() calls.
	 *  ByLengthOfSegment: N segments of ≈LengthOfSegment cm (default, good for spline meshes).
	 *  BetweenKeys: one segment per adjacent attribute key pair (good for point objects). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	ERoadLaneAttributeGenerateSampler Sampler = ERoadLaneAttributeGenerateSampler::ByLengthOfSegment;

	/** When true, the up-vector used for the spline cross-section frame is locked to world Z
	 *  instead of the road surface normal. Useful for vertical elements (poles, signs). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	bool bAlignWorldUpVector = false;

	/** Reverses the direction of travel along the spline so the mesh faces the opposite way.
	 *  Use when the asset's forward axis points against the road S-direction. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	bool bReversSplineDirection = false;

	virtual TConstStructView<FRoadLaneAttributeValue> GetAttributeValueTemplate() const override { return AttributeValueTemplate; }

	/** Arc length [cm] the FIRST / LAST segment of a run must be given so this descriptor's cap sweeps
	 *  undistorted, or 0 (the default) for no cap. FSplineMeshOp reserves that much at the end of every run and
	 *  divides only the remainder into LengthOfSegment pieces; the segments filling the windows arrive with
	 *  FReferenceSplineMeshParams::bIsRunStart / bIsRunEnd set.
	 *
	 *  Called on the GAME THREAD, during operator construction — so an override may dereference an asset, which
	 *  is the whole reason it is a virtual here rather than a read on the worker.
	 *
	 *  Returning 0 leaves the cut bit-for-bit what it was before caps existed, which is why the base answers 0
	 *  and the Component / Actor descriptors do not override: they place rigid objects, where "the first one" is
	 *  not a question about shape. */
	virtual double GetStartCapLength() const { return 0.0; }
	virtual double GetEndCapLength() const { return 0.0; }

	/** Called once on TargetActor before the first GenerateAsset() of this descriptor.
	 *  Use it to prepare the actor — e.g. create a single UInstancedStaticMeshComponent that
	 *  GenerateAsset() then only adds instances to.
	 *  Scope: once per (descriptor, TargetActor) per generation pass. On bake all SubGroup pipelines of
	 *  one AMetaRoad share a single _Gen actor and are wrapped in one MetaRoad::FGeneratedAssetPassScope,
	 *  so the pair still fires ONCE for that actor no matter how many sub-groups it has. In Preview each
	 *  pipeline owns its own preview actor whose components are torn down and rebuilt on every refresh,
	 *  so the pair fires once per preview actor per rebuild.
	 *  The descriptor is the CDO (shared process-wide) — keep all state on TargetActor, not on this;
	 *  use GetOrAddGeneratedComponent() to hand a component from here to GenerateAsset() via its tag.
	 *
	 *  Blueprint gotcha: do NOT create components with the built-in "Add Component" node. It routes
	 *  through AActor::AddComponentByClass -> PostCreateBlueprintComponent, which stamps
	 *  EComponentCreationMethod::UserConstructionScript; the _Gen actor has no construction script to
	 *  recreate such a component, so the next RerunConstructionScripts() (actor move, property edit,
	 *  level load, undo, PIE) destroys it. Use GetOrAddGeneratedComponent() instead. */
	virtual void BeginGenerateAsset(AActor* TargetActor, bool bIsPreview) const { ReceiveBeginGenerateAsset(TargetActor, bIsPreview); }

	UFUNCTION(BlueprintImplementableEvent, meta = (DisplayName = "BeginGenerateAsset"))
	void ReceiveBeginGenerateAsset(AActor* TargetActor, bool bIsPreview) const;

	/** Called once per generated segment. Create components only via GetOrAddGeneratedComponent() —
	 *  see the Blueprint gotcha on BeginGenerateAsset(). */
	virtual void GenerateAsset(const FReferenceSplineMeshParams& SplineMeshParams, AActor* TargetActor, bool bIsPreview) const { ReceiveGenerateAsset(SplineMeshParams, TargetActor, bIsPreview); }

	UFUNCTION(BlueprintImplementableEvent, meta = (DisplayName = "GenerateAsset"))
	void ReceiveGenerateAsset(const FReferenceSplineMeshParams& SplineMeshParams, AActor* TargetActor, bool bIsPreview) const;

	/** Called once on TargetActor after the last GenerateAsset() of this descriptor.
	 *  Use it to finalize whatever BeginGenerateAsset() created (rebuild ISM/HISM trees, bounds, ...).
	 *  Same scope rules and the same Blueprint gotcha as BeginGenerateAsset(). */
	virtual void EndGenerateAsset(AActor* TargetActor, bool bIsPreview) const { ReceiveEndGenerateAsset(TargetActor, bIsPreview); }

	UFUNCTION(BlueprintImplementableEvent, meta = (DisplayName = "EndGenerateAsset"))
	void ReceiveEndGenerateAsset(AActor* TargetActor, bool bIsPreview) const;

	/** World transform at fractional position Alpha along the segment [MinT, MaxT].
	 *  Applies StartOffset/EndOffset and StartRoll/EndRoll interpolation identically to
	 *  USplineMeshComponent. Use for placing sub-objects (bolts, joints) at a known point. */
	UFUNCTION(BlueprintCallable, Category = "CustomSplineBuilder")
	static FTransform CalcSliceTransformAtSplineOffset(const FReferenceSplineMeshParams& SplineMeshParams, const float Alpha, const float MinT = 0.0, const float MaxT = 1.0);

	/** Interpolates LeftWidth and RightWidth at a given position along the segment.
	 *  Returns FVector2D(LeftWidth, RightWidth). Alpha is in [MinT, MaxT], clamped. */
	UFUNCTION(BlueprintCallable, Category = "CustomSplineBuilder")
	static FVector2D CalcWidthsAtSplineOffset(const FReferenceSplineMeshParams& SplineMeshParams, const float Alpha, const float MinT = 0.0, const float MaxT = 1.0);

	/** Returns this descriptor's component of ComponentClass on TargetActor, creating it if absent.
	 *  This is the ONLY correct way to create a component from BeginGenerateAsset() / GenerateAsset() /
	 *  EndGenerateAsset() — see the Blueprint gotcha on BeginGenerateAsset() for why the built-in
	 *  "Add Component" node does not work here. The new component is registered through
	 *  AActor::AddInstanceComponent (CreationMethod == Instance), so it shows up in the Details panel,
	 *  survives RerunConstructionScripts(), is saved with the level and exists in PIE.
	 *
	 *  The component is found again by a ComponentTag, because the descriptor is the CDO and cannot hold
	 *  per-actor state — calling this from GenerateAsset() returns what BeginGenerateAsset() created.
	 *  Leave Tag empty for that: the tag then defaults to this descriptor's class name, which is unique
	 *  per descriptor and needs no bookkeeping. Pass an explicit Tag only when ONE descriptor creates
	 *  SEVERAL components and has to tell them apart (e.g. posts + rails).
	 *
	 *  bIsPreview mirrors the event's pin: preview components are non-transactional and collision-free.
	 *  Returns null (and logs) if TargetActor/ComponentClass is null or Tag is the reserved bake tag.
	 *  bOutWasCreated is true only on the call that actually created the component — do one-time setup
	 *  (SetStaticMesh, materials) under it. */
	UFUNCTION(BlueprintCallable, Category = "CustomSplineBuilder", meta = (DeterminesOutputType = "ComponentClass", AdvancedDisplay = "Tag"))
	USceneComponent* GetOrAddGeneratedComponent(AActor* TargetActor, TSubclassOf<class USceneComponent> ComponentClass, bool bIsPreview, bool& bOutWasCreated, FName Tag) const;

	/** Returns the component of ComponentClass that this descriptor generated on TargetActor WITHOUT an
	 *  explicit tag — i.e. whatever GetOrAddGeneratedComponent() created with its Tag pin left empty —
	 *  or null if it does not exist (yet).
	 *  Pure lookup: unlike GetOrAddGeneratedComponent() it never creates anything, so it is safe to call
	 *  before BeginGenerateAsset() has run. Use it to branch on "already prepared?" or to reach the
	 *  component from code that must not mutate TargetActor.
	 *  Components created with an explicit Tag are NOT found here — look those up by their own tag. */
	UFUNCTION(BlueprintPure, Category = "CustomSplineBuilder", meta = (DeterminesOutputType = "ComponentClass"))
	USceneComponent* GetDefaultComponent(AActor* TargetActor, TSubclassOf<class USceneComponent> ComponentClass) const;

	/** Creates a NEW component of ComponentClass on TargetActor and returns it, wired to persist exactly as
	 *  GetOrAddGeneratedComponent() does. Unlike that call it never looks for an existing one, so every
	 *  invocation yields another component.
	 *  This is the one-component-per-segment pattern — call it from GenerateAsset() to mirror what
	 *  URoadLaneAttributeSplineMeshDescriptor does natively (one USplineMeshComponent per segment).
	 *  GetOrAddGeneratedComponent() cannot serve that case: its ComponentTag is the identity, and
	 *  GenerateAsset() has no segment index to build a unique tag from, so it would keep returning the
	 *  component made for the first segment.
	 *
	 *  Every component still carries this descriptor's tag (the class name unless Tag is given), so they
	 *  stay attributable. Consequence when ONE descriptor mixes both patterns — a shared component from
	 *  BeginGenerateAsset() plus per-segment ones from here — they share that tag, and since the lookup
	 *  also matches subclasses, GetOrAddGeneratedComponent()/GetDefaultComponent() may return a per-segment
	 *  component instead of the shared one. Give at least one of the two an explicit Tag in that case. */
	UFUNCTION(BlueprintCallable, Category = "CustomSplineBuilder", meta = (DeterminesOutputType = "ComponentClass", AdvancedDisplay = "Tag"))
	USceneComponent* AddGeneratedComponent(AActor* TargetActor, TSubclassOf<class USceneComponent> ComponentClass, bool bIsPreview, FName Tag) const;

	/** Spawns ActorClass in TargetActor's world and attaches it to TargetActor, with Transform taken as
	 *  TARGETACTOR-RELATIVE — the CalcSliceTransformAtSplineOffset convention, and exactly what
	 *  URoadLaneAttributeActortTemplateDescriptor does natively per segment. The world HAS to come from
	 *  TargetActor: the descriptor is a world-less CDO, which is also why a Blueprint graph here cannot
	 *  place the engine's own SpawnActor node. (Replacement for the editor-only
	 *  EditorLevelLibrary.SpawnActorFromClass the sample BPs used before the descriptors went runtime.)
	 *  Returns null (and logs) if TargetActor or ActorClass is null. */
	UFUNCTION(BlueprintCallable, Category = "CustomSplineBuilder", meta = (DeterminesOutputType = "ActorClass"))
	AActor* SpawnGeneratedActor(AActor* TargetActor, TSubclassOf<AActor> ActorClass, const FTransform& Transform) const;

protected:

	/** ComponentTag stamped on components created through GetOrAddGeneratedComponent() / AddGeneratedComponent()
	 *  with an empty Tag, and the key GetDefaultComponent() searches by — the single source of truth for all three.
	 *  The class name, deliberately not GetDisplayName(): the latter is overridable by the user-editable
	 *  LabelOverride and would move the key mid-project. */
	FName GetDefaultGeneratedComponentTag() const { return GetClass()->GetFName(); }

	/** Validates the arguments shared by GetOrAddGeneratedComponent() and AddGeneratedComponent() and resolves
	 *  the effective ComponentTag plus the (cosmetic) component name base. Returns false — having logged the
	 *  reason under CallerName — when the call cannot proceed. */
	bool ResolveGeneratedComponentKey(AActor* TargetActor, TSubclassOf<class USceneComponent> ComponentClass, FName Tag, const TCHAR* CallerName, FName& OutTag, FString& OutNameBase) const;

};

/**
 * Sweeps a static mesh along a lane, BENDING it to follow the road.
 *
 * Set Static Mesh to a straight piece - a guardrail span, a barrier, a fence, a cable duct - and it is bent
 * and stretched into every segment along the lane, so curves come out continuous with no visible joints. Give
 * it a collision profile and the result blocks traffic like any other geometry.
 *
 * Best for anything continuous that has to follow the road exactly. For objects that should stay rigid and
 * merely be repeated (lamp posts, signs, bollards), use Spline Component or Spline Actor instead.
 *
 * Make a Blueprint from this class, set its mesh, then add that Blueprint to a lane.
 */
UCLASS(Abstract, BlueprintType, Blueprintable, DisplayName = "Spline Mesh")
class METAROAD_API URoadLaneAttributeSplineMeshDescriptor : public URoadLaneAttributeGenerateDescriptor
{
	GENERATED_BODY()

public:
	URoadLaneAttributeSplineMeshDescriptor()
	{
		BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAllDynamic_ProfileName);
	}

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	TObjectPtr<class UStaticMesh> StaticMesh;

	/** Mesh swept into the FIRST segment of every continuous run — a guardrail terminal, an end post.
	 *  That segment is cut to this mesh's own length along X, so the cap is NOT stretched to Length Of Segment;
	 *  only what is left of the run is divided into ordinary pieces.
	 *  Empty = the run starts with Static Mesh like any other piece. A closed loop has no ends and takes no cap.
	 *  "First" follows the swept mesh, so it moves with Revers Spline Direction. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	TObjectPtr<class UStaticMesh> StartMesh;

	/** The same for the LAST segment of every run. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	TObjectPtr<class UStaticMesh> EndMesh;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	FBodyInstance BodyInstance;

	virtual void GenerateAsset(const FReferenceSplineMeshParams& SplineMeshParams, AActor* TargetActor, bool bIsPreview) const override;

	virtual double GetStartCapLength() const override;
	virtual double GetEndCapLength() const override;
};

/**
 * Repeats a scene component along a lane - one RIGID copy per segment, upright and unbent.
 *
 * Component Template picks what to place: a static mesh component for lamp posts, signs, bollards or trees, a
 * light, a particle system, an audio component. Component To Segment Align chooses where in each segment it
 * lands (0 = start, 0.5 = middle, 1 = end), so a row of posts can be centred between keys rather than sitting
 * on them. Spacing comes from Length Of Segment.
 *
 * Lighter than Spline Actor - components live on the generated road actor instead of being separate actors in
 * the level. Use Spline Actor when the object needs its own logic or has to be selectable on its own.
 * (A spline mesh component given here still bends, but Spline Mesh is the simpler way to get that.)
 *
 * Make a Blueprint from this class, set its template, then add that Blueprint to a lane.
 */
UCLASS(Abstract, BlueprintType, Blueprintable, DisplayName = "Spline Component")
class METAROAD_API URoadLaneAttributeComponentTemplateDescriptor : public URoadLaneAttributeGenerateDescriptor
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	TSubclassOf<class USceneComponent> ComponentTemplate;

	/** Fractional position within the segment [0=start, 0.5=mid, 1=end] where the component is placed. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute, meta = (UIMin = 0.0, ClampMin = 0.0, UIMax = 1.0, ClampMax = 1.0))
	double ComponentToSegmentAlign = 0.0;

	virtual void GenerateAsset(const FReferenceSplineMeshParams& SplineMeshParams, AActor* TargetActor, bool bIsPreview) const override;
};

/**
 * Spawns a full ACTOR along a lane - one per segment, attached to the generated road actor.
 *
 * Use it when the placed object has to be more than geometry: a traffic light with its own logic, an
 * interactive prop, anything you want to select, tweak or script individually in the level. Actor To Segment
 * Align chooses where in each segment it lands (0 = start, 0.5 = middle, 1 = end); spacing comes from Length
 * Of Segment.
 *
 * Heavier than Spline Component, which places components on the road actor instead of spawning actors - prefer
 * that one for plain decoration repeated many times.
 *
 * Make a Blueprint from this class, set the actor class to spawn, then add that Blueprint to a lane.
 */
UCLASS(Abstract, BlueprintType, Blueprintable, DisplayName = "Spline Actor")
class METAROAD_API URoadLaneAttributeActortTemplateDescriptor : public URoadLaneAttributeGenerateDescriptor
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute)
	TSubclassOf<class AActor> Actor;

	/** Fractional position within the segment [0=start, 0.5=mid, 1=end] where the actor is spawned. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RoadAttribute, meta = (UIMin = 0.0, ClampMin = 0.0, UIMax = 1.0, ClampMax = 1.0))
	double ActorToSegmentAlign = 0.0;

	virtual void GenerateAsset(const FReferenceSplineMeshParams& SplineMeshParams, AActor* TargetActor, bool bIsPreview) const override;
};




