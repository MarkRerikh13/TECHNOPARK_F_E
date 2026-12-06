/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Math/InterpCurve.h"
#include "RoadCurbCut.generated.h"

/**
 * FRoadCurbCut — the geometry of ONE curb cut (a ramp where the sidewalk drops to road level), independent of
 * where it is authored.
 *
 * Two hosts use the same maths through a single NORMALIZED lateral coordinate, `Progress`:
 *   - a road LANE (FRoadLaneAttributeCurbCutValue): Progress = LaneAlpha / Alpha, i.e. the cut reaches
 *     `Alpha` of the lane width;
 *   - a closed RING fill (looped road zone / sidewalk spline): Progress = DistanceFromRing / Depth.
 * Progress 0 = at the curb (full cut), 1 = at the far edge of the cut (no cut), > 1 = outside the cut.
 *
 * The cut profile along S is a 4-point curve of cut STRENGTH (0 = untouched, 1 = fully lowered):
 *
 *     1.0        ______________
 *               /              \
 *     0.0  ____/                \____
 *          | F |     Width      | F |
 *
 * with Width/Falloff lerped from the (A) pair at Progress 0 to the (B) pair at Progress 1, so the cut can taper
 * as it goes inward. `bIsCross` pins the profile to the (A) pair at full strength across the whole extent — a
 * pedestrian-crossing style cut rather than a driveway ramp.
 *
 * Pure data + pure maths, in the RUNTIME module, so the editor attribute value AND the runtime sidewalk-spline
 * per-node settings can both drive it. The attribute keeps its own (identical) UPROPERTY block for
 * serialization compatibility with existing content and converts through FRoadLaneAttributeCurbCutValue::ToCurbCut().
 */
USTRUCT(BlueprintType)
struct METAROAD_API FRoadCurbCut
{
	GENERATED_BODY()

	/** Cross-walk style: full-strength cut of constant (A) width across the whole extent. Disables the B pair. */
	UPROPERTY(EditAnywhere, Category = CurbCut)
	bool bIsCross = false;

	/** Width of the fully-lowered part at the curb [cm]. */
	UPROPERTY(EditAnywhere, Category = CurbCut, meta = (UIMin = 10, ClampMin = 10, UIMax = 10000, ClampMax = 1000))
	double WidthA = 200;

	/** Ramp length added on each side of WidthA, at the curb [cm]. */
	UPROPERTY(EditAnywhere, Category = CurbCut, meta = (UIMin = 10, ClampMin = 10, UIMax = 1000, ClampMax = 1000))
	double FalloffA = 50;

	/** Width of the fully-lowered part at the far edge of the cut [cm]. */
	UPROPERTY(EditAnywhere, Category = CurbCut, meta = (UIMin = 10, ClampMin = 10, UIMax = 10000, ClampMax = 1000, EditCondition = "!bIsCross"))
	double WidthB = 200;

	/** Ramp length at the far edge of the cut [cm]. */
	UPROPERTY(EditAnywhere, Category = CurbCut, meta = (UIMin = 10, ClampMin = 10, UIMax = 1000, ClampMax = 1000, EditCondition = "!bIsCross"))
	double FalloffB = 0;

	/** How far the cut reaches INWARD from the ring [cm]. The ring-host counterpart of the lane host's `Alpha`. */
	UPROPERTY(EditAnywhere, Category = CurbCut, meta = (UIMin = 10, ClampMin = 10, UIMax = 2000, ClampMax = 10000))
	double Depth = 200;

	/** Subdivisions per profile span — the topology density of the ramp. */
	UPROPERTY(EditAnywhere, Category = CurbCut, meta = (UIMin = 1, ClampMin = 1, UIMax = 10, ClampMax = 10))
	int MeshDensity = 4;

	/** Smooth (CIM_CurveAuto) instead of straight ramps. */
	UPROPERTY(EditAnywhere, Category = CurbCut)
	bool bSmooth = false;

	/** Widest S span the cut can touch (the larger end, falloffs and the border samples included) [cm]. */
	double GetSpan() const;

	/**
	 * Cut-strength profile against ABSOLUTE S, at the normalized lateral `Progress`.
	 * Empty curve (evaluates to 0 = no cut) once Progress leaves [0,1] on a non-cross cut.
	 */
	FInterpCurve<double> GetCurveByProgress(double SCenter, double Progress) const;

	/**
	 * S positions the host must sample so the ramp has topology: a border sample, then MeshDensity samples per
	 * profile span, then the profile's end + a border sample. Appends; emits nothing outside the cut.
	 * `SPeriod > 0` wraps the emitted values into [0, SPeriod) — a closed ring's seam.
	 */
	void GetAdditionalOffsets(double SCenter, double Progress, TArray<double>& OutS, double SPeriod = 0.0) const;

	/**
	 * The lowered height at (S, Progress): `(1 - Strength(S) * HeightMul) * InHeight`, where HeightMul fades the
	 * cut out laterally (full at Progress 0, none at Progress 1; constant for a cross cut).
	 * `SPeriod > 0` measures S - SCenter along the shortest arc of a closed ring, so a cut may straddle the seam.
	 */
	double ApplyHeight(double SCenter, double S, double Progress, double InHeight, double SPeriod = 0.0) const;
};

/**
 * One curb cut placed on a closed boundary ring, at `ArcOffset` centimetres along it. The transport form used by
 * FRoadPolygonData (sidewalk-spline fills) — the producer resolves per-node authoring into these.
 */
USTRUCT(BlueprintType)
struct METAROAD_API FRoadCurbCutPlacement
{
	GENERATED_BODY()

	/** Centre of the cut, as arc length along the owning ring [cm]. */
	UPROPERTY()
	double ArcOffset = 0.0;

	UPROPERTY()
	FRoadCurbCut Cut;
};

/**
 * Ring geometry shared by every closed-ring curb-cut host that has no spline frame of its own (sidewalk-spline
 * fills and their curbs). The looped ROAD zone does NOT use these: its ring is the reference line, so it reads
 * (S, distance-from-ring) straight out of the spline frame instead.
 *
 * All rings here are CLOSED and carry NO closing duplicate — vertex i connects to (i+1) % Num.
 */
namespace MetaRoad::CurbCutRing
{
	/** Cumulative arc length at each vertex (Out[0] == 0), plus the wrap step; Out has Points.Num() + 1 entries,
	 *  so Out.Last() is the ring's total length. */
	METAROAD_API void BuildArcLengths(const TArray<FVector>& Points, TArray<double>& OutArcs);

	/** +1 when the ring is counter-clockwise in XY (interior on the LEFT of travel), -1 when clockwise. */
	METAROAD_API double InwardSign(const TArray<FVector>& Points);

	/** Nearest point on the ring: its arc length and the planar distance to it. */
	METAROAD_API void ProjectOnRing(const TArray<FVector>& Points, const TArray<double>& Arcs,
		const FVector2D& Query, double& OutArc, double& OutDistance);

	/** Ring point at `Arc`, pushed `InwardDistance` cm toward the interior (0 = on the ring). */
	METAROAD_API FVector2D SampleInward(const TArray<FVector>& Points, const TArray<double>& Arcs,
		double Arc, double InwardDistance, double InInwardSign);

	/**
	 * Split ring segments so that a vertex exists at every arc in `TargetArcs`. Arcs closer than
	 * `MinSpacing` to an existing vertex are skipped (they would make a degenerate segment).
	 *
	 * Returns the OLD -> NEW index map (one entry per input vertex) so the caller can rebase every index that
	 * refers into the ring — FMagneticRing::NodeStart and FRoadPolygonData::MagneticSpans both do.
	 */
	METAROAD_API void InsertExtraSamples(TArray<FVector>& Points, const TArray<double>& TargetArcs,
		TArray<int32>& OutOldToNew, double MinSpacing = 1.0);

	/**
	 * The stretch of ring a single cut can reach: an OPEN chain from the last vertex before
	 * `ArcCentre - HalfSpan` to the first one after `ArcCentre + HalfSpan`, wrapping across the seam when it has
	 * to. `OutArcs` are ABSOLUTE and strictly increasing — a chain that wrapped carries arcs past the ring length,
	 * which is exactly what the cut's own wrap-aware evaluation expects.
	 *
	 * Exists so a cut can be evaluated against a SMALL polyline instead of the whole ring: the build applies every
	 * cut to every vertex of the scope, and projecting onto a thousand-vertex ring per vertex per cut is not
	 * affordable.
	 */
	METAROAD_API void ExtractWindow(const TArray<FVector>& Points, const TArray<double>& Arcs,
		double ArcCentre, double HalfSpan, TArray<FVector2D>& OutChain, TArray<double>& OutArcs);

	/** Nearest point on an OPEN chain (no wrap): its absolute arc and the planar distance to it. */
	METAROAD_API void ProjectOnChain(const TArray<FVector2D>& Chain, const TArray<double>& Arcs,
		const FVector2D& Query, double& OutArc, double& OutDistance);
}
