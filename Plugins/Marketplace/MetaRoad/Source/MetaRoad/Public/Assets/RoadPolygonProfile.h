/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Engine/EngineTypes.h"
#include "Math/InterpCurve.h"       // FInterpCurveVector2D
#include "MetaRoadTypes.h"
#include "RoadPolygonProfile.generated.h"

/**
 * FRoadCurvePolygon — one closed 2D region of a URoadPolygonProfile: an outer boundary (Curve) plus optional inner
 * contours carved out of it (Holes). Both are FInterpCurveVector2D, in cm.
 *
 * Moved from the editor module to the runtime module (like URoadMarkProfile) so the runtime UMarkSplineComponent can
 * stamp it along its spline; the polygon-profile ASSET EDITOR stays in MetaRoadEditor.
 */
USTRUCT(BlueprintType)
struct METAROAD_API FRoadCurvePolygon
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Polygon)
	FInterpCurveVector2D Curve;

	/**
	 * Inner contours carved out of Curve. Each is a closed curve in the same 2D space, and must lie STRICTLY inside
	 * Curve and not overlap another hole -- the mesh build rejects (with a warning) one that does not, and the asset
	 * editor only offers the conversion where it holds.
	 *
	 * Holes carry NO metadata of their own ON PURPOSE: RoadZone, Texture and ChordTolerance are the polygon's, so a
	 * hole cannot disagree with the surface it is cut out of.
	 *
	 * Not EditAnywhere: like Curve, it is edited interactively on the canvas, and restructuring it from the Details
	 * panel would renumber the canvas's curve slots with no notification. A pre-holes asset simply loads it empty
	 * (an unknown property tag is skipped by SerializeTaggedProperties), so no migration is needed.
	 */
	UPROPERTY()
	TArray<FInterpCurveVector2D> Holes;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Polygon)
	TInstancedStruct<FRoadZone> RoadZone;

	/** UV placement of this polygon — see FRoadTextureTransform. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Polygon)
	FRoadTextureTransform Texture;

	/**
	 * How deeply this polygon takes part in the road body when stamped — see ERoadSurfaceMode.
	 *
	 * It lives HERE, beside RoadZone and Texture, because both stampers read the polygon's metadata from this
	 * one place and copy the three together: UMarkSplineComponent::GeneratePolygonStamps and
	 * FRoadLaneAttributePolygonValue::BuildPolygons. A mode on each of them instead would let one asset stamp
	 * two different ways depending on who placed it.
	 *
	 * Overlay by default: a polygon profile is drawn to be laid ON a road (the canvas starts a new polygon on
	 * the Marking zone type), not to be a piece of it. Set Surface on one that really is ground -- a raised
	 * platform, an island.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Polygon)
	ERoadSurfaceMode SurfaceMode = ERoadSurfaceMode::Overlay;

	// Linear chord tolerance (cm): a curve segment is subdivided while its midpoint
	// deviates from the chord by more than this distance.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Polygon, meta = (ClampMin = "0.001", UIMin = "0.001"))
	double ChordTolerance = 2.0;

	FColor GetEditorColor() const
	{
#if WITH_EDITORONLY_DATA
		// FRoadZoneTypeDetails::EditorColor is editor-only data; game-target builds fall back to white
		// (the color is only consumed by editor-module drawing anyway).
		const FRoadZoneTypeDetails* Details = RoadZone.IsValid() ? RoadZone.Get<FRoadZone>().ZoneType.GetDetails() : nullptr;
		return Details ? Details->EditorColor.ToFColor(true) : FColor::White;
#else
		return FColor::White;
#endif
	}

	/** Adaptively samples the closed boundary (Curve) into 2D points [cm], one per distinct vertex (no closing
	 *  duplicate; consumers wrap the seam). >= 3 points => a valid polygon. Runtime mirror of the editor
	 *  GeomUtils::ConvertInterpCurveToPolyline used by the polygon lane attribute. */
	TArray<FVector2D> SampleBoundary2D() const;

	/** Adaptively samples each hole with the SAME ChordTolerance as the boundary (a hole must not be coarser than
	 *  the surface it is cut out of), same wrap convention as SampleBoundary2D (no closing duplicate). Rings that
	 *  come out with fewer than 3 distinct points are DROPPED here, so every returned entry is usable and no
	 *  consumer has to know about the degenerate case. */
	TArray<TArray<FVector2D>> SampleHoles2D() const;
};

namespace MetaRoad
{
	/** The ONE sampler SampleBoundary2D / SampleHoles2D run — exported so the polygon lane attribute's editor
	 *  draw can outline an arbitrary ring through the same code its stamps are built from. A second sampler
	 *  would let the schematic outline and the baked shape disagree. */
	METAROAD_API TArray<FVector2D> SampleClosedCurve2D(const FInterpCurveVector2D& Curve, double ChordTolerance);
}


/**
 * URoadPolygonProfile — a set of 2D closed regions, each an outer contour with optional holes (a reusable
 * marking/island shape asset). Runtime asset; its asset editor + thumbnail live in MetaRoadEditor.
 */
UCLASS(BlueprintType, Blueprintable)
class METAROAD_API URoadPolygonProfile : public UObject
{
	GENERATED_BODY()

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Polygon)
	TArray<FRoadCurvePolygon> Polygons;
};
