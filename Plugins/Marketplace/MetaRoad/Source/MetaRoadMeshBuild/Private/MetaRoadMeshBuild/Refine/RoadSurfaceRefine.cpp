/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadSurfaceRefine.h"
#include "RoadDensityParams.h"
#include "RoadSizingField.h"

#include "CompGeom/Delaunay2.h"
#include "HAL/IConsoleManager.h"

#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "Util/ProgressCancel.h"
#include "MetaRoadMeshBuild/Utils/OpUtils.h"

using namespace MetaRoad;
using namespace UE::Geometry;

namespace
{
	/** sqrt(3) once, so nobody writes H / 1.732 by hand. */
	const double Sqrt3 = FMath::Sqrt(3.0);
}

static TAutoConsoleVariable<float> CVarRefineSeedFactor(
	TEXT("meta.road.RefineSeedFactor"),
	0.95f,
	TEXT("Seed-lattice pitch as a fraction of TargetEdgeLength, for the Refined/Aligned surface refiner.\n")
	TEXT("SHIPPING VALUE 0.95 -- it is the margin that keeps the lattice off the refiner's own size criterion.\n")
	TEXT("Set it to 1.0 to reproduce the degenerate case: a lattice of side L has circumradius L/sqrt(3),\n")
	TEXT("equal to RTarget bit for bit, so ~2/3 of the lattice is refined on rounding noise alone and the\n")
	TEXT("acceptances propagate along the lattice directions as diagonal stripes of double density.\n")
	TEXT("Clamped to [0.2, 1.0]. Resets on editor restart."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRefineRadiusEpsilon(
	TEXT("meta.road.RefineRadiusEpsilon"),
	0.0f,
	TEXT("Relative slack on the refiner's size criterion: a triangle is refined when R > RTarget*(1+eps).\n")
	TEXT("0 (the shipping value) is the exact predicate. DIAGNOSTIC ONLY -- e.g. 1e-9 answers 'is this pass\n")
	TEXT("tripping over an exact threshold?' in one build, since the rounding it would mask is ~4e-15\n")
	TEXT("relative. It is not a fix: the same degeneracy also decides the packing test, which this does not\n")
	TEXT("touch. Clamped to [0, 1e-3]. Resets on editor restart."),
	ECVF_Default);

FRoadSurfaceRefineParams FRoadSurfaceRefineParams::From(const FRoadDensityParams& Density)
{
	FRoadSurfaceRefineParams P;
	if (!Density.IsActive())
	{
		return P;
	}

	// FROM THE USER'S LENGTH, **NOT** FROM Density.H -- and this is the whole point, not a detail.
	//
	// In Aligned mode Density.H is the ROW PITCH, deliberately shrunk to 0.776*L so that a grid cell satisfies
	// the criterion below. Deriving the criterion from the same shrunken number defeats it, because the factor
	// CANCELS: a cell of side h has circumradius h/sqrt(2), the threshold would be h/sqrt(3), and their ratio
	// is sqrt(1.5) ~= 1.2247 for EVERY h. Scaling H moves both sides of the inequality at once, so no factor
	// can ever satisfy it -- every cell gets subdivided, the alignment is undone, and the refiner ends up
	// adding about twice as many vertices as the rows did. That shipped once; the log said
	// "rows 4441, refine 8523" and the mesh was aligned nowhere.
	//
	// The two must be derived from DIFFERENT numbers: rows from the pitch, quality from the user's L. Then
	// (at L = 100, h = 77.6) the cell's 54.9 sits under RTarget = 57.7 and under RPack, so neither the repair
	// rounds nor the seed lattice find anything to do inside the grid -- while both still work everywhere the
	// rows did not reach.
	//
	// In Refined mode Density.H == UserTargetEdgeLength, so this changes nothing at all.
	const double L = Density.UserTargetEdgeLength;

	// AND THE SEED LATTICE IS FINER THAN THE CRITERION IT WILL BE JUDGED BY -- the same idiom as Aligned's
	// 0.776, for the same reason, and it was missing here for exactly as long as it took someone to look at a
	// closed fill in Refined mode.
	//
	// A triangular lattice of side h has Delaunay triangles of circumradius h/sqrt(3). At h == L that is
	// L/sqrt(3) == RTarget -- the criterion below is met with ZERO margin, so "Radius <= RTarget" is settled by
	// the ~1e-15 disagreement between two ways of computing the same number. That disagreement is not noise
	// either, it is STRUCTURED by the lattice indices (a row's Y is J*Dy, so its rounding is a function of J).
	// Measured over a 120x120 lattice, replicating Circumcircle() below: 64-71 % of the triangles land on the
	// wrong side, by at most 4.3e-15 relative, for every L tried.
	//
	// And it does not stop at a scatter of extra vertices, because EVERY distance in that configuration is
	// also exactly RPack:
	//   * a lattice triangle's circumcentre is RTarget == RPack from its three corners, so test (a) is a coin
	//     flip as well;
	//   * two neighbouring triangles' circumcentres are 2 * inradius = h/sqrt(3) == RPack apart, so accepted
	//     centres cull each other in a pattern rather than uniformly;
	//   * the three sub-triangles an accepted centre creates have circumradius h/sqrt(3) AGAIN, and their
	//     circumcentres COINCIDE with the neighbouring lattice triangles' -- so an acceptance propagates
	//     across edges, one lattice step per repair round.
	// What that draws is diagonal stripes of double density running the full width of a fill, along the three
	// lattice directions. Which is the bug this factor exists to remove.
	//
	// Requiring h/sqrt(3) <= L/sqrt(3) gives h <= L, so the constraint is h == L itself and any factor below 1
	// satisfies it; 0.95 takes the same 5 % margin Aligned does, which is 1e13 times the rounding it has to
	// clear. Then the lattice triangles sit at 0.5485*L against RTarget = 0.5774*L, no repair round fires
	// inside the lattice at all, and the rounds are left with what they are for: the fringe where the lattice
	// meets a conditioned boundary, and everything the lattice could not reach.
	//
	// Cost: 1/0.95^2 = 1.108, about 11 % more seed vertices than a naive h == L lattice -- and less than the
	// stripes were adding, unpredictably and in the wrong places. The dial stays honest: the longest edge
	// inside the lattice is 0.95*L, against the refiner's own e_max = 2*RTarget = 1.155*L.
	//
	// A tolerance in the predicate -- Radius <= RTarget*(1+eps) -- would silence the same symptom for no extra
	// vertices, and is available as meta.road.RefineRadiusEpsilon to prove that it is the same bug. It is not
	// the fix: it weakens a geometric predicate to work around a degenerate INPUT, and it leaves the packing
	// coin flip above untouched. Keeping the input off the threshold is the version that also explains itself.
	//
	// GRADING CHANGES WHAT THIS FACTOR MULTIPLIES, NOT WHY IT EXISTS. The lattice is nested rather than
	// uniform now (see SeedLattice), but each of its levels still has to clear the criterion at ITS OWN
	// position, so the 0.95 applies to the LOCAL target size and the argument above transfers verbatim with
	// L replaced by h(P). That is the property that let Aligned and Refined share one refiner, and it is the
	// same property that lets a graded build share it too.
	P.SeedFactor = FMath::Clamp(double(CVarRefineSeedFactor.GetValueOnAnyThread()), 0.2, 1.0);

	// The size LAW is not copied here -- the pass reads every size from the FRoadSizingField it is handed, whose
	// ends and slope come from FRoadDensityParams directly. A FineH and a GradingSlope used to be mirrored into
	// this struct beside CoarseH and read by nothing, with FineH additionally re-clamped so the mirror could
	// disagree with the field it shadowed.
	P.CoarseH = L;
	P.RadiusTolerance = 1.0 + FMath::Clamp(double(CVarRefineRadiusEpsilon.GetValueOnAnyThread()), 0.0, 1e-3);
	return P;
}

namespace
{

/** Circumcentre and circumradius. False on a degenerate (zero-area) triangle. */
bool Circumcircle(const FVector2d& A, const FVector2d& B, const FVector2d& C, FVector2d& OutCentre, double& OutRadius)
{
	const FVector2d AB = B - A;
	const FVector2d AC = C - A;
	const double D = 2.0 * (AB.X * AC.Y - AB.Y * AC.X);
	if (FMath::Abs(D) < UE_DOUBLE_SMALL_NUMBER)
	{
		return false;
	}
	const double ABSq = AB.SquaredLength();
	const double ACSq = AC.SquaredLength();
	OutCentre = A + FVector2d((AC.Y * ABSq - AB.Y * ACSq) / D, (AB.X * ACSq - AC.X * ABSq) / D);
	OutRadius = (OutCentre - A).Length();
	return true;
}

/** Strictly inside, by the sign of the three edge cross-products. Exactly on an edge counts as outside. */
bool IsInsideTriangle(const FVector2d& P, const FVector2d& A, const FVector2d& B, const FVector2d& C)
{
	auto Side = [](const FVector2d& U, const FVector2d& V, const FVector2d& W)
	{
		return (V.X - U.X) * (W.Y - U.Y) - (V.Y - U.Y) * (W.X - U.X);
	};
	const double S0 = Side(A, B, P);
	const double S1 = Side(B, C, P);
	const double S2 = Side(C, A, P);
	return (S0 > 0.0 && S1 > 0.0 && S2 > 0.0) || (S0 < 0.0 && S1 < 0.0 && S2 < 0.0);
}

FIndex3i SortedTriple(const FIndex3i& T)
{
	int32 V[3] = { T.A, T.B, T.C };
	if (V[0] > V[1]) { Swap(V[0], V[1]); }
	if (V[1] > V[2]) { Swap(V[1], V[2]); }
	if (V[0] > V[1]) { Swap(V[0], V[1]); }
	return FIndex3i(V[0], V[1], V[2]);
}

/**
 * The refiner's quality radii AT ONE POINT -- the one place the ratios live, so they cannot drift apart.
 *
 * They used to be three fields on the params struct because they were three constants. They are ratios of the
 * local target size now, and the ratios themselves are exactly what they always were:
 *   RTarget = h/sqrt(3)  -- the circumradius of an equilateral triangle of side h;
 *   RPack   = RTarget    -- and THAT EQUALITY IS THE QUALITY ARGUMENT (sin(theta_min) >= 1/2 at a point);
 *   DSeg    = RPack/2    -- (h/2)*tan(30), so a point that close to a segment of length h makes a 30 degree
 *                           corner with it.
 */
struct FLocalSize
{
	/** DSeg as a fraction of RPack. Named because it is a DERIVATION, not a fudge -- and because it is spelled
	 *  in two places (here and the repair round's own admission rule), which is exactly how a ratio drifts. */
	static constexpr double DSegPerRPack = 0.5;

	double H = 0.0;
	double RTarget = 0.0;
	double RPack = 0.0;
	double DSeg = 0.0;

	FRoadPointAdmission Admission() const { return FRoadPointAdmission{ RPack, DSeg }; }

	static FLocalSize FromH(double H)
	{
		FLocalSize S;
		S.H = H;
		S.RTarget = H / Sqrt3;
		S.RPack = S.RTarget;
		S.DSeg = S.RPack * DSegPerRPack;
		return S;
	}
};

/** One insertion candidate: where to put it, how bad its triangle was, and which triangle proposed it. */
struct FCandidate
{
	FVector2d P = FVector2d::Zero();
	double Radius = 0.0;

	/** The size criterion AT the circumcentre. Carried rather than re-queried: it ranks the candidate and it
	 *  supplies the admission radii when the point is finally offered. */
	double RTarget = 0.0;

	FIndex3i SortKey = FIndex3i(0, 0, 0); // source triangle VIDs, sorted -- breaks Radius ties deterministically
	FIndex3i Tri = FIndex3i(0, 0, 0);
};

/** The refinement as one object, so the contours and the edge list are gathered once for every round. */
class FRefiner
{
public:
	FRefiner(FRoadTriangulationData& InData, FRoadSurfacePointSink& InSink, const FRoadSurfaceRefineParams& InParams,
	         const FRoadSizingField& InSizing)
		: Data(InData), Sink(InSink), Params(InParams), Sizing(InSizing), Graph(InData.GetGraph())
	{}

	FRoadSurfaceRefineStats Run(FProgressCancel* Progress)
	{
		FRoadSurfaceRefineStats Stats;

		// Same contour rule as BuildStages::FindBoundaries -- an exact-value CenterLine test, because GIDs
		// OR-combine and a bare reference line must not bound anything. Computed here rather than reused: the
		// real stage has not run yet, and it recomputes them over the final graph afterwards. Isolated vertices
		// never change a contour, so one call covers every round.
		OpUtils::FindBoundaries(Graph, {}, Contours, [](int GID) { return GID != GUIFlags::CenterLine; });
		if (Contours.IsEmpty())
		{
			return Stats; // nothing enclosed -> nothing to refine; the real stage will report the failure
		}

		for (int32 EID : Graph.EdgeIndices())
		{
			EdgeIds.Add(EID);
		}

		const int32 Before = Sink.NumInserted();

		SeedLattice();
		Stats.SeedInserted = Sink.NumInserted() - Before;

		for (int32 Round = 0; Round < Params.MaxRounds && !Sink.IsFull(); ++Round)
		{
			if (IsCancelled(Progress))
			{
				break;
			}
			const int32 Added = RepairRound(Progress);
			if (Added == 0)
			{
				break; // converged, or nothing further can be placed
			}
			Stats.RepairInserted += Added;
			++Stats.Rounds;
		}

		// Reached the cap with every round still placing points, rather than exiting on an empty one. The two
		// look identical in a count of rounds, and only one of them means "finished".
		Stats.bRoundsExhausted = (Stats.Rounds == Params.MaxRounds);

		return Stats;
	}

private:
	static bool IsCancelled(FProgressCancel* Progress)
	{
		return Progress && Progress->Cancelled();
	}

	/**
	 * Step 0 -- the world-anchored triangular lattice.
	 *
	 * Triangular because its Delaunay is equilateral out of the box, where a square lattice gives 45 degree
	 * corners and an arbitrary diagonal. Anchoring every level to its own absolute k*Pitch grid is what lets two
	 * crossing roads propose identical nodes instead of two conflicting sets, so the result does not depend on
	 * polygon order.
	 *
	 * The pitch is 0.95 of the local target size, not the size itself: AT the size the lattice sits exactly on
	 * the criterion of the repair rounds and they subdivide most of it on rounding alone -- see
	 * FRoadSurfaceRefineParams::From.
	 *
	 * Enumerated once over the scope, not once per polygon bounding box: a diagonal ramp's box can be many
	 * times its own area, and every node of every box would otherwise pay a containment search.
	 *
	 * In Aligned mode this phase is expected to place almost nothing inside the lanes: the rows already sit
	 * closer together than RPack, so the sink rejects every node landing there. That is by design, not luck --
	 * see FRoadDensityParams::FromSettings.
	 */
	void SeedLattice()
	{
		// Measured from the GRAPH, not from Data.Bounds. Data.Bounds is built as Contain(+-BoxExtent), i.e. a box
		// centred on the world origin rather than on the road -- harmless for the two things that use it (a cell
		// size hint for the point hash, and a ray start Z), fatal for a lattice, which would be laid out
		// somewhere else entirely. The graph's own extent is also exactly the area worth seeding.
		FVector2d Min(TNumericLimits<double>::Max(), TNumericLimits<double>::Max());
		FVector2d Max(-TNumericLimits<double>::Max(), -TNumericLimits<double>::Max());
		for (int32 VID : Graph.VertexIndices())
		{
			const FVector2d V = Graph.GetVertex(VID);
			Min = FVector2d(FMath::Min(Min.X, V.X), FMath::Min(Min.Y, V.Y));
			Max = FVector2d(FMath::Max(Max.X, V.X), FMath::Max(Max.Y, V.Y));
		}
		if (Min.X > Max.X)
		{
			return; // empty graph
		}

		// THE LEVELS ARE NESTED, AND THAT IS THE WHOLE TRICK.
		//
		// A lattice cannot be graded, but it can be refined by halving, and here the halving is EXACT: a
		// triangular lattice of pitch 2h is a strict SUBSET of the one of pitch h. A coarse node (I,J) sits at
		// y = J*h*sqrt(3), i.e. fine row 2J, which is even and therefore unshifted; and at
		// x = (2I + (J&1))*h, an integer multiple of h. So every coarse node is also a fine node.
		//
		// That is what makes a level BOUNDARY invisible: the two sides share a phase, so the transition is just
		// a change of density along one lattice direction, not a butt joint between two unrelated grids. Two
		// grids of unrelated phase is a rejected idea in this codebase precisely because the seam it leaves
		// runs the length of the road.
		//
		// COST, stated rather than hidden: the enumeration is over the FINEST level plus a geometric tail
		// (1 + 1/4 + 1/16 + ... ~= 1.33x), so a graded build walks roughly as many candidate positions as a
		// uniformly fine one would, and pays one size query each -- it just INSERTS a fraction of them. The
		// saving is in the vertex count and everything downstream of it, not in this loop.
		const double CoarseH = Sizing.CoarseH();
		const double FineH = Sizing.FineH();
		if (CoarseH <= 0.0 || FineH <= 0.0)
		{
			return;
		}

		// LEVELS ARE ANCHORED AT THE COARSE END: size_k = CoarseH / 2^k.
		//
		// Anchoring at the FINE end instead is the obvious way round and it is wrong on cost. Quantising upward
		// from EdgeH leaves the coarse end sitting anywhere in [size, 2*size), so the middle of a carriageway --
		// the biggest AREA on the road -- can come out twice as fine as the user asked for, which is four times
		// the vertices exactly where they buy nothing. Anchoring downward from CoarseH makes the coarse end
		// EXACT and pushes the slack to the fine end, where "at least as fine as asked" is the correct
		// direction to err and the area is a thin band anyway.
		//
		// The level set comes from the FIELD, not from a copy of the arithmetic here: the Aligned row producer
		// quantises its station grid to the same ladder, and two independent derivations of "which sizes are
		// available" would disagree by up to 2x wherever rows meet seeded ground.
		const int32 NumLevels = Sizing.NumLevels();

		// COARSE FIRST. The order matters for what survives: a coarse node covers more area, so letting it
		// claim its ground before the fine levels arrive keeps the packing test from culling it in favour of a
		// point that will be redundant. When the field is uniform this collapses to the single level the pass
		// has always had, in the order it has always had -- which is what keeps "grading off" bit-identical.
		for (int32 Level = 0; Level < NumLevels && !Sink.IsFull(); ++Level)
		{
			SeedLevel(Level, Min, Max);
		}
	}

	/**
	 * One level of the nested lattice: the world-anchored triangular grid of the given pitch, offered only
	 * where this level is the COARSEST one fine enough.
	 *
	 * Anchoring every level to the absolute k*Pitch grid is what preserves the property the single-pitch
	 * version had: two crossing roads propose identical nodes, so the result does not depend on polygon order.
	 * The size law is a function of geometry alone, so the acceptance band inherits that independence.
	 */
	void SeedLevel(int32 Level, const FVector2d& Min, const FVector2d& Max)
	{
		const double LevelH = Sizing.LevelSize(Level);

		// THE ADMISSION RADII COME FROM THE LEVEL'S SIZE, NOT FROM h(P), and that is the whole correctness of
		// this phase rather than a detail.
		//
		// A level-k node sits on a lattice of pitch 0.95*LevelH, but h(P) at that node runs anywhere in
		// [LevelH, 2*LevelH). Take RPack from h(P) and it reaches 1.155*LevelH at the top of the band --
		// LARGER than the 0.95*LevelH spacing of the very lattice being laid down, so the lattice starts
		// culling ITSELF, irregularly and by position. That is the seed-lattice failure all over again: a
		// producer standing on its own threshold, deciding by arithmetic that was never meant to be a
		// comparison. It cost a 4.5 degree worst angle where the bound promised 25.3.
		//
		// Derived from LevelH, the margin is the one the uniform pass always had: spacing 0.95*LevelH against
		// RPack 0.577*LevelH, a ratio of 1.645. The size CRITERION in the repair rounds still reads the
		// continuous h(P) -- it is not lattice-bound and has no such coupling.
		const FRoadPointAdmission Rule = FLocalSize::FromH(LevelH).Admission();

		const double Pitch = Params.SeedFactor * LevelH;
		const double Dy = Pitch * Sqrt3 * 0.5;
		const int64 J0 = int64(FMath::CeilToDouble(Min.Y / Dy));
		const int64 J1 = int64(FMath::FloorToDouble(Max.Y / Dy));

		for (int64 J = J0; J <= J1 && !Sink.IsFull(); ++J)
		{
			const double Y = double(J) * Dy;
			// Odd rows offset by half a step -- that is what turns a rectangular grid into a triangular one.
			const double XShift = (J & 1) ? Pitch * 0.5 : 0.0;
			const int64 I0 = int64(FMath::CeilToDouble((Min.X - XShift) / Pitch));
			const int64 I1 = int64(FMath::FloorToDouble((Max.X - XShift) / Pitch));

			for (int64 I = I0; I <= I1 && !Sink.IsFull(); ++I)
			{
				const FVector2d P(double(I) * Pitch + XShift, Y);

				// One predicate, in the field, used by both producers. The levels partition the achievable
				// sizes exactly, so every position belongs to exactly one level and no position is offered
				// twice -- a "nearest level" rule would double-offer at the midpoints and lean on the packing
				// test to sort it out, which is how a deterministic pass acquires an order-dependent result.
				if (Sizing.LevelAt(P) != Level)
				{
					continue;
				}

				Sink.TryInsert(P, Rule, INDEX_NONE);
			}
		}
	}

	/**
	 * One repair round: triangulate, then try the circumcentre of every filled triangle bigger than the target,
	 * worst first.
	 *
	 * "Filled" is resolved through the SAME outer contours the final pipeline uses, so a junction's central
	 * "eye" -- enclosed by roads but claimed by no polygon -- is refined like anything else. Leaving it out
	 * would make it WORSE than before the feature: its ring is conditioned to H, so the fan spanning it would
	 * simply gain more, thinner spokes.
	 */
	int32 RepairRound(FProgressCancel* Progress)
	{
		// The vertex array is indexed BY VID, so it has to be dense -- a hole would feed FDynamicGraph2d's
		// InvalidVertex (DBL_MAX, 0) into the triangulation and wreck every round from there on. Nothing in this
		// pipeline ever frees a vertex, and MakeDelaunay2 asserts the same thing later; assert it here too, where
		// the assumption is actually made.
		checkSlow(Graph.MaxVertexID() == Graph.VertexCount());

		TArray<FVector2d> Vertices;
		Vertices.Reserve(Graph.MaxVertexID());
		for (int32 VID = 0; VID < Graph.MaxVertexID(); ++VID)
		{
			Vertices.Add(Graph.GetVertex(VID));
		}

		TArray<FIndex2i> Edges;
		Edges.Reserve(EdgeIds.Num());
		for (int32 EID : EdgeIds)
		{
			const FIndex2i EV = Graph.GetEdgeV(EID);
			Edges.Emplace(EV.A, EV.B);
		}

		FDelaunay2 Delaunay;
		Delaunay.bAutomaticallyFixEdgesToDuplicateVertices = false;
		if (!Delaunay.Triangulate(Vertices))
		{
			return 0;
		}
		Delaunay.bValidateEdges = false;
		Delaunay.ConstrainEdges(Vertices, Edges);

		TArray<FIndex3i> Filled;
		const TArray<FIndex2i> Merged = OpUtils::MergeBoundaries(Contours);
		Delaunay.GetFilledTriangles(Filled, Merged, FDelaunay2::EFillMode::NonZeroWinding);
		if (Filled.IsEmpty())
		{
			return 0;
		}

		// The criterion is evaluated AT THE CIRCUMCENTRE, which is the point that would be inserted -- not at a
		// corner and not at the centroid. That is the same place the Lipschitz bound measures from, so the
		// angle guarantee in the header is the one this loop actually enforces.
		//
		// RadiusTolerance is 1.0 unless meta.road.RefineRadiusEpsilon says otherwise, so this is the exact
		// comparison as shipped. Nothing here may be allowed to land ON the threshold: at zero margin the
		// decision is made by the last bit of Radius, and the seed lattice used to do exactly that -- see
		// FRoadSurfaceRefineParams::From.
		TArray<FCandidate> Candidates;
		for (const FIndex3i& T : Filled)
		{
			FVector2d Centre;
			double Radius = 0.0;
			if (!Circumcircle(Vertices[T.A], Vertices[T.B], Vertices[T.C], Centre, Radius))
			{
				continue; // degenerate
			}
			const double RTarget = FLocalSize::FromH(Sizing.At(Centre)).RTarget;
			if (Radius <= RTarget * Params.RadiusTolerance)
			{
				continue; // already small enough for where it is
			}
			Candidates.Add({ Centre, Radius, RTarget, SortedTriple(T), T });
		}
		if (Candidates.IsEmpty())
		{
			return 0;
		}

		// Worst first, ties broken by the source triangle's sorted VIDs -- a TOTAL order, so the result does
		// not depend on the order FDelaunay2 happened to emit its triangles in.
		//
		// "Worst" means something different once the target varies: a small triangle deep in a fine zone can be
		// further over ITS OWN target than a big one in a coarse zone, and the big one would otherwise starve
		// it every round. So the graded ranking is the RATIO.
		//
		// The ungraded ranking stays the raw radius, deliberately, and not out of nostalgia: dividing by a
		// constant is monotone but NOT injective in floating point, so ranking by the ratio can merge two
		// candidates the current build separates, hand them to the SortKey tie-break instead, and change the
		// insertion order. Insertion order decides which of two near neighbours the packing test culls, so that
		// is a real output change -- and it would land exactly on the "grading off is bit-identical" test that
		// this whole feature is verified against.
		const bool bGraded = Sizing.IsGraded();
		Candidates.Sort([bGraded](const FCandidate& A, const FCandidate& B)
		{
			if (bGraded)
			{
				const double OverA = A.Radius / A.RTarget;
				const double OverB = B.Radius / B.RTarget;
				if (OverA != OverB) { return OverA > OverB; }
			}
			else if (A.Radius != B.Radius)
			{
				return A.Radius > B.Radius;
			}
			if (A.SortKey.A != B.SortKey.A) { return A.SortKey.A < B.SortKey.A; }
			if (A.SortKey.B != B.SortKey.B) { return A.SortKey.B < B.SortKey.B; }
			return A.SortKey.C < B.SortKey.C;
		});

		int32 Accepted = 0;
		for (const FCandidate& Cand : Candidates)
		{
			if (Sink.IsFull() || IsCancelled(Progress))
			{
				break;
			}
			// A circumcentre OUTSIDE its own triangle can only be reached by leaving that triangle, so it gets
			// no fallback owner: it is accepted only if some polygon actually contains it. Inside its own
			// triangle it may inherit a corner's polygon, which is what covers the unclaimed "eye".
			const bool bInside = IsInsideTriangle(Cand.P,
				Vertices[Cand.Tri.A], Vertices[Cand.Tri.B], Vertices[Cand.Tri.C]);
			// Admission at the candidate's OWN position, rebuilt from the RTarget already measured there --
			// RPack == RTarget and DSeg == RPack/2, the same two ratios as everywhere else.
			// RTarget IS RPack here (see FLocalSize), so this is the same pair FromH would build -- spelled from
			// the radius the candidate already carries rather than round-tripping through its size.
			const FRoadPointAdmission Rule{ Cand.RTarget, Cand.RTarget * FLocalSize::DSegPerRPack };
			if (Sink.TryInsert(Cand.P, Rule, bInside ? FindCornerOwner(Cand.Tri) : INDEX_NONE) != INDEX_NONE)
			{
				++Accepted;
			}
		}
		return Accepted;
	}

	/** Any surface polygon already covering one of the triangle's corners -- the owner an "eye" point inherits. */
	int32 FindCornerOwner(const FIndex3i& T) const
	{
		const int32 Corners[3] = { T.A, T.B, T.C };
		for (int32 VID : Corners)
		{
			// A corner some producer inserted during THIS pass has no Info yet -- it gets one at the claim
			// stage. Its owner is whatever the sink recorded when it was placed.
			if (const int32* Own = Sink.FindInsertedOwner(VID))
			{
				return *Own;
			}
			if (!Data.Vertices3d.IsValidIndex(VID))
			{
				continue;
			}
			for (const TPair<const FProceduralPolygon*, FRoadVertexInfo>& It : Data.Vertices3d[VID].Infos)
			{
				const int32 Index = Sink.Polygons().IndexOf(It.Key);
				if (Index != INDEX_NONE)
				{
					return Index;
				}
			}
		}
		return INDEX_NONE;
	}

	FRoadTriangulationData& Data;
	FRoadSurfacePointSink& Sink;
	const FRoadSurfaceRefineParams& Params;
	const FRoadSizingField& Sizing;
	const FDynamicGraph2d& Graph;

	TArray<TArray<FIndex2i>> Contours;
	TArray<int32> EdgeIds;
};

} // namespace

FRoadSurfaceRefineStats MetaRoad::SurfaceRefine::Run(FRoadTriangulationData& Data, FRoadSurfacePointSink& Sink,
                                                     const FRoadSurfaceRefineParams& Params,
                                                     const FRoadSizingField& Sizing, FProgressCancel* Progress)
{
	if (!Params.IsActive() || !Data.HasArrangement())
	{
		return FRoadSurfaceRefineStats();
	}

	FRefiner Refiner(Data, Sink, Params, Sizing);
	return Refiner.Run(Progress);
}
