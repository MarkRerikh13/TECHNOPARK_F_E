/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadDensityParams.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

using namespace MetaRoad;

FRoadDensityParams FRoadDensityParams::FromSettings(const FRoadTriangulationParams& Params)
{
	FRoadDensityParams P;
	// The mode and a positive length are ANDed here and nowhere else, so no caller has to decide what a
	// non-None mode with a zero length means -- or decide it differently from the next caller.
	if (Params.SurfaceDensityMode == ESurfaceDensityMode::None || Params.TargetEdgeLength <= 0.0)
	{
		return P; // inactive
	}

	P.Mode = Params.SurfaceDensityMode;
	P.bLaneCutsAreEdges = Params.bLaneCutsAreEdges;
	// Clamped up because below a few centimetres the vertex count stops being bounded by anything the user can
	// reason about; the UPROPERTY clamps too, but a value can also arrive from a preset or an older asset.
	P.UserTargetEdgeLength = FMath::Max(Params.TargetEdgeLength, 10.0);

	if (P.Mode == ESurfaceDensityMode::Aligned)
	{
		// THE ALIGNED GRID IS DELIBERATELY FINER THAN THE USER'S NUMBER, and this factor is the whole reason
		// the two modes can share one refiner without a mode flag inside it.
		//
		// The refiner subdivides any triangle whose circumradius exceeds RTarget = L/sqrt(3) = 0.5774*L. A
		// square cell of side h split by its diagonal gives two right triangles of circumradius h/sqrt(2). At
		// h == L that is 0.7071*L -- OVER the threshold, and both halves propose the SAME point (the cell
		// centre), which also clears the packing radius. Every cell would gain a vertex: the alignment gone and
		// twice the vertices.
		//
		// Requiring h/sqrt(2) <= L/sqrt(3) gives h <= L*sqrt(2/3) = 0.8165*L; the 0.95 leaves margin. Then:
		//   * no repair round fires inside the grid  (R = 0.549*L < RTarget);
		//   * the seed lattice self-culls inside the grid too -- the farthest a lattice node can sit from a
		//     cell corner is h/sqrt(2) = 0.549*L, inside RPack = 0.5774*L, so test (a) rejects it. That holds
		//     whatever the lattice's own pitch is, so the refiner's 0.95*L seed changes nothing here: the same
		//     nodes are proposed slightly closer together and the same test refuses all of them;
		//   * the refiner needs NO knowledge of the mode and keeps its 30-degree guarantee everywhere;
		//   * and wherever the rows under-deliver, the resulting cell DOES exceed RTarget, so the refiner
		//     repairs it locally. A mode-flag exemption would have thrown that property away.
		//
		// Cost: 1/0.776^2 ~= 1.66x the vertices of a naive h == L grid -- cheaper than the 2x the failure it
		// prevents would have cost. The dial stays honest: longest edge = the cell diagonal = 1.097*L, against
		// the refiner's own e_max = 2*RTarget = 1.155*L.
		P.H = P.UserTargetEdgeLength * FMath::Sqrt(2.0 / 3.0) * 0.95;
	}
	else
	{
		P.H = P.UserTargetEdgeLength;
	}

	ResolveGrading(P, Params);
	return P;
}

void FRoadDensityParams::ResolveGrading(FRoadDensityParams& P, const FRoadTriangulationParams& Params)
{
	// DEFAULT: no ramp at all, and EdgeH set to the coarse size rather than left at zero. Every consumer then
	// computes h(P) the same way whether grading is on or off -- an ungraded build is the special case
	// h == const, not a second code path that can drift from the first.
	P.EdgeH = P.UserTargetEdgeLength;
	P.GradingSlope = 0.0;

	// ALIGNED IS GRADED TOO, and the reason it could not be until the rows were is worth keeping.
	//
	// A row cell has circumradius 0.5*sqrt(pitch^2 + lat^2) <= 0.5485*L, sized to pass under the refiner's
	// RTarget = 0.5774*L with the same 5% margin everything else here keeps. Make RTarget LOCAL while leaving
	// the rows uniform and it is 0.5774*EdgeH at the kerb, so the refiner starts subdividing INSIDE the rows as
	// soon as L/EdgeH > 1.053 -- i.e. at any ratio anyone would ask for, and the rows come apart precisely
	// where the mode is supposed to look tidiest.
	//
	// With the rows graded the inequality is restored term for term: both sides now read h(P), the cell is
	// 0.5485*h(P) against 0.5774*h(P), and the margin is the one it always was. See LaneAlignedRows for how the
	// station grid stays anchored while its spacing varies.
	if (!Params.bEdgeDensity)
	{
		return; // off -- and therefore bit-identical to before grading existed
	}

	// Clamped from both ends. Below 10 cm for the same reason UserTargetEdgeLength is; above the coarse size
	// because "coarse at the kerb, fine in the middle" is not a thing this feature offers, and a value that
	// arrived from a preset or an older asset must not invert the ramp.
	P.EdgeH = FMath::Clamp(Params.EdgeTargetEdgeLength, 10.0, P.UserTargetEdgeLength);

	const double Drop = P.UserTargetEdgeLength - P.EdgeH;
	if (Drop <= 0.0)
	{
		return; // asked for grading, but the two ends are the same size
	}

	// WHY THE SLOPE IS THE QUALITY KNOB, and why it is clamped rather than trusted.
	//
	// The shipped guarantee is sin(thetaMin) = e_min/2R with R <= RTarget and e_min >= RPack and
	// RPack == RTarget, i.e. thetaMin >= 30 degrees. Grading breaks it: a triangle can take its short edge from
	// the fine zone and its circumradius from the coarse one.
	//
	// Defining the size by DISTANCE is what makes it repairable, because dist() is 1-Lipschitz and so
	// h(P) = clamp(EdgeH + K*dist, EdgeH, L) is K-Lipschitz BY CONSTRUCTION -- no smoothing pass, no iteration.
	// A corner sits R <= h(c)/sqrt(3) from the circumcentre, so h(c) <= h(p) + K*h(c)/sqrt(3), giving
	// h(p) >= h(c)*(1 - K/sqrt(3)) and
	//
	//     sin(thetaMin) >= (1 - K/sqrt(3)) / 2
	//
	//     K = 0     -> 30.0 deg   (exactly the ungraded guarantee -- the formula degrades continuously)
	//     K = 0.2   -> 26.2 deg
	//     K = 0.3   -> 24.4 deg
	//     K = 0.5   -> 20.8 deg   (MaxGradingSlope)
	//     K = inf   -> no bound at all, which is why a STEP is not on offer however tempting it looks
	//
	// THERE IS NO "AUTO" HERE, deliberately. The first version read 0 as "pick a slope for me", which is the
	// same magic-value mistake the bEdgeDensity flag exists to undo: a sentinel inside a measurement, invisible
	// in the UI, and silently four times gentler than the floor allows. The property carries a real default and
	// a real clamp instead.
	//
	// The Min() below is now a BACKSTOP, not a decision. UTriangulateRoadToolProperties::PostEditChangeProperty
	// raises the blend distance to the floor as it is typed, so an over-steep request cannot reach here from
	// the panel at all -- only from an older asset, a preset written before that constraint existed, or a
	// caller that filled FRoadTriangulationParams itself. It stays because those paths are real, and because a
	// quality floor asserted in one place only is a floor until someone adds a second writer.
	const double Falloff = FMath::Max(Params.EdgeDensityFalloff, 1.0);
	P.GradingSlope = FMath::Min(Drop / Falloff, MaxGradingSlope);
}
