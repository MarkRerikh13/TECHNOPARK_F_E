/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadVertexMaskField.h"

#include "RoadRegionUtils.h"                            // GatherCapEdges, FCapRef, MakeEdgeKey
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/Polygon/RoadPolygonCommon.h"    // AlignedUVScale -- the verbatim rule SetUVLayers uses
#include "MetaRoadModule.h" // LogMetaRoad

/**
 * Why a mask looks the way it does, in numbers instead of in a screenshot.
 *
 * Every question this pass raises is "which SOURCE seeded here" and "how wide is the band actually", and
 * neither can be read off the road: five sources write one number, and a fade that reaches only half as far as
 * the panel says looks exactly like a fade the author set too low. This prints the seed count per source, the
 * resulting mask distribution, and the radius the field was ACTUALLY asked for.
 */
static TAutoConsoleVariable<int32> CVarVertexMaskStats(
	TEXT("meta.road.LogVertexMaskStats"),
	0,
	TEXT("Log the drive surface's vertex-colour masks: seeds per source, the fade radius actually used, how\n")
	TEXT("far the field reached, and the spread of the finished mask. Read it when a mask looks too weak or\n")
	TEXT("too wide -- a seed count of 0 for a source names a rule that never fired, and a reach far below the\n")
	TEXT("radius means the band ran out of MESH rather than out of radius. Resets on editor restart."),
	ECVF_Default);

/**
 * Show the SEEDS instead of the finished mask.
 *
 * The pass has two halves that fail in ways a screenshot cannot tell apart: the seeds may be in the wrong
 * PLACES or of the wrong STRENGTH (a measurement problem, and no radius fixes it), or the fade may not spread
 * the way the radius says (a propagation problem, and no measurement fixes it). With this on, the mask IS the
 * raw seed field -- hard-edged, no falloff -- so the two are separated by flipping one cvar.
 */
static TAutoConsoleVariable<int32> CVarVertexMaskShowSeeds(
	TEXT("meta.road.VertexMaskShowSeeds"),
	0,
	TEXT("Write the raw seed strengths into the drive surface's vertex colour instead of the faded mask, so\n")
	TEXT("the seed field can be looked at directly. A junction that comes out pale HERE has weak seeds and\n")
	TEXT("needs a different measurement; one that is solid here but pale without this needs the fade looked at.\n")
	TEXT("Rebuild the road after changing it. Resets on editor restart."),
	ECVF_Default);

namespace
{
using namespace MetaRoad;

/** One polygon's UV0 frame, cached once so the per-vertex pass does no lookups. */
struct FPolyUV
{
	const FProceduralPolygon_RoadLane* Lane = nullptr; // null for a fill
	int32  SplineIndex = INDEX_NONE;                   // which road this lane belongs to
	double AlignedUV0 = 0.0;                           // tiles per cm along S, this spline's own
	bool   bInvertUV0 = false;
	bool   bPlanar    = false;
};

/**
 * How far apart two tiling coordinates are, MOD ONE TILE: 0 when they land on the same phase, 1 at half a
 * tile.
 *
 * This is what makes a lane boundary's U wrap of 1 -> 0 measure ZERO -- a tiling texture is continuous there
 * and masking it would draw a grey stripe down every lane line -- and an INTEGER V step at a chain joint,
 * which is exactly what AlignedUVScale exists to produce, measure zero too.
 */
double TilePhase(double D)
{
	const double F = D - FMath::FloorToDouble(D);
	return 1.0 - FMath::Abs(2.0 * F - 1.0);
}

/** Max-combine into a seed array, so accumulation order cannot matter. */
void SeedMax(TArray<float>& Arr, int32 VID, float Value)
{
	if (Arr.IsValidIndex(VID) && Value > Arr[VID])
	{
		Arr[VID] = Value;
	}
}

} // namespace

MetaRoad::FRoadVertexMaskField::FRoadVertexMaskField(const FRoadTriangulationData& InData,
                                                       const TArray<const FProceduralPolygon*>& SurfacePolys,
                                                       const TArray<int>& IslandTIDs,
                                                       const FSeedParams& SeedParams)
	: Data(InData)
{
	const int32 NumV = Data.Vertices3d.Num();
	const int32 NumT = Data.Triangles.Num();
	if (NumV == 0)
	{
		return;
	}

	SEdge.Init(0.0f, NumV);
	SFrame.Init(0.0f, NumV);
	SPlanar.Init(0.0f, NumV);
	SWidth.Init(0.0f, NumV);
	SCap.Init(0.0f, NumV);
	SIsland.Init(0.0f, NumV);

	// ---------- A1. Domain ----------
	// Exactly the triangle set FDriveSurfaceOp paints, so the field cannot leak out through a sidewalk vertex
	// or across a hole in the surface.
	TBitArray<> bDomain(false, NumT);
	for (const FProceduralPolygon* Poly : SurfacePolys)
	{
		for (const int32 TID : Poly->TrianglesIDs)
		{
			if (bDomain.IsValidIndex(TID)) { bDomain[TID] = true; }
		}
	}
	for (const int32 TID : IslandTIDs)
	{
		if (bDomain.IsValidIndex(TID)) { bDomain[TID] = true; }
	}

	// ---------- A1b. JunctionInterior seeds ----------
	//
	// SEEDED HERE, FROM THE TRIANGLES, and that is the whole reason this source exists apart from PlanarFill.
	// The per-vertex loop below can only see a vertex's covering POLYGONS, and the eye is the gap BETWEEN
	// polygons: it misses the eye twice over -- a vertex no polygon covers is skipped outright, and one the
	// surrounding lanes do cover offers only LANE frames, which are never planar. Measured on TM_Junction, it
	// is the second case that dominates: 27 island triangles, every vertex of them also owned by a lane, and
	// not one of them seeded.
	//
	// The whole footprint, rim included, so the fade starts AT the boundary and the eye has no step around it.
	for (const int32 TID : IslandTIDs)
	{
		if (!Data.Triangles.IsValidIndex(TID))
		{
			continue;
		}
		const FIndex3i& T = Data.Triangles[TID];
		for (int32 K = 0; K < 3; ++K)
		{
			if (SIsland.IsValidIndex(T[K])) { SIsland[T[K]] = 1.0f; }
		}
	}

	// ---------- A2. CSR adjacency over the domain ----------
	// Two passes, no sort and no dedup: a duplicate edge simply relaxes twice to the same answer, and removing
	// it would cost more than the relaxation does.
	{
		// Counted PER EDGE, with the same both-endpoints-valid test the fill below uses, so the two passes agree
		// exactly. Counting per CORNER instead (+2 each) is right only while every triangle is well formed --
		// and then a dropped edge leaves an uninitialised slot in AdjTo.
		auto IsValidVID = [NumV](int32 V) { return V >= 0 && V < NumV; };

		TArray<int32> Deg;
		Deg.Init(0, NumV);
		for (int32 TID = 0; TID < NumT; ++TID)
		{
			if (!bDomain[TID]) { continue; }
			const FIndex3i& T = Data.Triangles[TID];
			for (int32 c = 0; c < 3; ++c)
			{
				const int32 A = T[c];
				const int32 B = T[(c + 1) % 3];
				if (IsValidVID(A) && IsValidVID(B)) { ++Deg[A]; ++Deg[B]; }
			}
		}

		AdjStart.SetNumUninitialized(NumV + 1);
		int32 Running = 0;
		for (int32 VID = 0; VID < NumV; ++VID)
		{
			AdjStart[VID] = Running;
			Running += Deg[VID];
		}
		AdjStart[NumV] = Running;

		AdjTo.SetNumUninitialized(Running);
		TArray<int32> Cur = AdjStart;
		for (int32 TID = 0; TID < NumT; ++TID)
		{
			if (!bDomain[TID]) { continue; }
			const FIndex3i& T = Data.Triangles[TID];
			for (int32 c = 0; c < 3; ++c)
			{
				const int32 A = T[c];
				const int32 B = T[(c + 1) % 3];
				if (!IsValidVID(A) || !IsValidVID(B)) { continue; } // the SAME test the count pass used
				AdjTo[Cur[A]++] = B;
				AdjTo[Cur[B]++] = A;
			}
		}
		checkf(Cur[NumV - 1] == AdjStart[NumV], TEXT("RoadVertexMaskField: CSR count and fill disagree"));
	}

	// ---------- A3. Per-polygon UV frame ----------
	TArray<FPolyUV> Frames;
	TMap<const FProceduralPolygon*, int32> PolySlot;
	Frames.Reserve(SurfacePolys.Num());
	PolySlot.Reserve(SurfacePolys.Num());
	for (const FProceduralPolygon* Poly : SurfacePolys)
	{
		FPolyUV F;
		F.bPlanar = Poly->HasPlanarUVMapping();
		F.SplineIndex = Poly->GetSplineIndexOrNone();

		// RTTI is off in this module; GetType() is the codebase's own idiom for this (FDriveSurfaceOp's own
		// group-id block downcasts the same way).
		if (Poly->GetType() == ERoadPolygonType::RoadLane)
		{
			const FProceduralPolygon_RoadLane* Lane = static_cast<const FProceduralPolygon_RoadLane*>(Poly);
			F.Lane = Lane;

			// The VERBATIM expression FProceduralPolygon_RoadLane::SetUVLayers uses -- including the length,
			// which is the arc length on a ring and the bounds extent otherwise (MetaRoad::UVAlignmentLength).
			// Anything else here and the field would measure a disagreement the mapping does not have (or miss
			// one it does), which on a closed road is precisely the seam this pass is asked about.
			F.AlignedUV0 = MetaRoad::AlignedUVScale(
				MetaRoad::UVAlignmentLength(Lane->GetRoadSpline(), Lane->GetSplineBounds()),
				Data.Params.UV0ScaleFactor);

			if (const FRoadZoneDriving* Driving = Poly->GetRoadZone().GetPtr<FRoadZoneDriving>())
			{
				F.bInvertUV0 = Driving->bInvertUV0;
			}
		}

		PolySlot.Add(Poly, Frames.Num());
		Frames.Add(F);
	}

	// ---------- A3b. Coverage signature, for the SeamLines extent ----------
	//
	// Which ROADS cover each vertex, folded into one number so two vertices can be compared in a word. Splines
	// rather than polygons deliberately: two adjacent lanes of one road are different POLYGONS everywhere along
	// their shared boundary, so a polygon-set comparison would call every lane line a seam.
	//
	// Zero means "no driving surface here", and it is a SENTINEL rather than a set: the neighbour test below
	// skips it. Without that skip the road's own outer edge reads as a coverage change -- its neighbours off
	// the surface carry zero -- and the whole outline seeds again, which is the exact behaviour that was
	// deliberately switched off (see RoadEdge / FSourceStrengths).
	TArray<uint32> CoverSig;
	if (SeedParams.SeamExtent == ERoadSeamMaskExtent::SeamLines)
	{
		CoverSig.Init(0u, NumV);
		TArray<int32, TInlineAllocator<4>> Splines;
		for (int32 VID = 0; VID < NumV; ++VID)
		{
			Splines.Reset();
			for (const TPair<const FProceduralPolygon*, FRoadVertexInfo>& It : Data.Vertices3d[VID].Infos)
			{
				if (const int32* Slot = PolySlot.Find(It.Key))
				{
					const int32 S = Frames[*Slot].SplineIndex;
					if (S != INDEX_NONE) { Splines.AddUnique(S); }
				}
			}
			if (Splines.IsEmpty())
			{
				continue; // stays 0 -- the sentinel
			}
			// Sorted so the fold is order-independent: Infos is a TMap and its iteration order is not part of
			// the contract, and two vertices covered by the same roads must hash the same.
			Splines.Sort();
			uint32 H = 0x9E3779B9u;
			for (const int32 S : Splines) { H = HashCombine(H, GetTypeHash(S)); }
			CoverSig[VID] = H | 1u; // never 0, so a real set is never mistaken for the sentinel
		}
	}

	// ---------- A4. Per-vertex seed strengths ----------
	// Guarded so a band authored inverted (Min above Max) degenerates to a single width rather than seeding
	// everything, and a zero falloff to a hard step rather than a division by zero.
	const double WidthMin = SeedParams.LaneWidthMin;
	const double WidthMax = FMath::Max(SeedParams.LaneWidthMax, WidthMin);
	const double WidthFalloff = FMath::Max(1.0, SeedParams.LaneWidthFalloff);

	// In SeamLines the frame measure only seeds where the covering ROAD SET changes -- the outline of an
	// overlap rather than its area.
	auto IsCoverageBoundary = [this, &CoverSig](int32 VID)
	{
		const uint32 Mine = CoverSig[VID];
		for (int32 k = AdjStart[VID]; k < AdjStart[VID + 1]; ++k)
		{
			const uint32 Theirs = CoverSig[AdjTo[k]];
			if (Theirs != 0u && Theirs != Mine)
			{
				return true;
			}
		}
		return false;
	};

	TArray<int32, TInlineAllocator<4>> Cover; // 4, not 2: a junction-eye corner is touched by three or more
	for (int32 VID = 0; VID < NumV; ++VID)
	{
		Cover.Reset();
		for (const TPair<const FProceduralPolygon*, FRoadVertexInfo>& It : Data.Vertices3d[VID].Infos)
		{
			if (const int32* Slot = PolySlot.Find(It.Key))
			{
				Cover.Add(*Slot);
			}
		}
		if (Cover.Num() == 0)
		{
			continue; // a vertex belonging only to sidewalks / feature lines is not on this surface
		}

		// RoadEdge -- the outer contour of the region this field is defined over.
		//
		// Narrower than the rule this replaces by exactly the !IsPolyline() half of
		// RegionUtils::IsSurfacePolygon: a driving-zoned OPEN feature line no longer seeds. Deliberate --
		// it aligns the colour rule with the shared region rule the edge profile and the density already use.
		if (Data.IsBoundaryVertex(VID))
		{
			SEdge[VID] = 1.0f;
		}

		for (const int32 Slot : Cover)
		{
			const FPolyUV& F = Frames[Slot];

			// PlanarFill -- the WHOLE footprint, not just its rim: inside one of these UV0 is an unrelated
			// world-planar map, so there is no rut direction anywhere in it to fade towards.
			if (F.bPlanar)
			{
				SPlanar[VID] = 1.0f;
			}

			// LaneWidth -- how far this lane's width falls OUTSIDE the band the rut texture is authored for.
			//
			// Symmetric on purpose: UV0's U is the lateral position divided by the width, so a wide lane
			// stretches the texture exactly as a narrow one squashes it. Inside the band nothing is seeded, so
			// an ordinary road contributes nothing here at all.
			if (F.Lane)
			{
				const FRoadVertexInfo& Info = Data.Vertices3d[VID].Infos[F.Lane];
				const double W = F.Lane->GetLaneWidthAt(Info.Pos.SOffset);

				const double Outside = (W < WidthMin) ? (WidthMin - W)
				                     : (W > WidthMax) ? (W - WidthMax)
				                     : 0.0;
				if (Outside > 0.0)
				{
					SeedMax(SWidth, VID, static_cast<float>(FMath::Clamp(Outside / WidthFalloff, 0.0, 1.0)));
				}
			}
		}

		// UVFrame -- MEASURED disagreement between every pair of lanes meeting at this vertex.
		//
		// Skipped entirely below two covers, which is every interior vertex, so this costs nothing off a seam.
		if (Cover.Num() >= 2
			&& (SeedParams.SeamExtent == ERoadSeamMaskExtent::OverlapArea || IsCoverageBoundary(VID)))
		{
			for (int32 i = 0; i < Cover.Num(); ++i)
			{
				const FPolyUV& Fp = Frames[Cover[i]];
				if (!Fp.Lane) { continue; }
				const FRoadVertexInfo& Ip = Data.Vertices3d[VID].Infos[Fp.Lane];

				for (int32 j = i + 1; j < Cover.Num(); ++j)
				{
					const FPolyUV& Fq = Frames[Cover[j]];
					if (!Fq.Lane) { continue; }
					const FRoadVertexInfo& Iq = Data.Vertices3d[VID].Infos[Fq.Lane];

					// UV0's U for this vertex, in each polygon's own frame. Alpha0 IS UV0's U and already
					// carries bInvertUV0.
					//
					// THE ALONG-THE-ROAD PHASE IS DELIBERATELY NOT MEASURED, and that is the correction that
					// stopped this masking ordinary joints. V is SOffset x scale, so at an end-to-start joint
					// between two splines it restarts -- but a rut, a tram track or wheel-path wear is
					// longitudinally near-INVARIANT, so sliding it along the road is not readable. (A patch is
					// the opposite: its position IS its content, which is why the patch mask keys on spline
					// ends instead and this one does not.) Measuring it here painted a seam across every
					// junction where a ramp starts at some arbitrary S on the road it leaves.
					//
					// What IS readable is the frame differing in a way stripes show: a different DIRECTION, a
					// different rate along or across, or a mirror. Those are the four below.
					const double Up = Ip.Alpha0;
					const double Uq = Iq.Alpha0;

					// Direction, as an AXIS rather than a vector: the two carriageways of one road carry
					// opposite forwards and their ruts still line up, so the measure must read 0 at 180 deg as
					// well as at 0. |sin| between the two forwards does exactly that, and it is steeper near 0
					// than 1-|cos| -- 0.5 at 30 deg, where crossing ruts are already plainly visible.
					const FVector FwdP = Ip.Pos.Quat.GetForwardVector();
					const FVector FwdQ = Iq.Pos.Quat.GetForwardVector();
					const double Dot = FMath::Clamp(FVector::DotProduct(FwdP, FwdQ), -1.0, 1.0);
					const double DDir = FMath::Sqrt(FMath::Max(0.0, 1.0 - Dot * Dot));

					// THE TWO RATE TERMS ONLY COUNT BETWEEN DIFFERENT SPLINES, and that gate is what stops this
					// source hazing every road it touches.
					//
					// Inside ONE spline a rate mismatch is authored, not accidental: a 3.5 m lane beside a 2 m
					// shoulder parametrises U over different distances by design, and there is no joint there to
					// hide -- the two are the same road. Measuring it seeded a weak value along EVERY internal
					// lane boundary (measured on a real junction: 3395 frame seeds against only 2425 vertices
					// that any two splines share, i.e. about a thousand of them were same-spline), which reads
					// as a grey line down every lane and dilutes the mask where it is actually needed.
					//
					// Across two splines the same mismatch IS a joint artefact: two roads meeting with different
					// lane widths, or with different covered lengths quantised to different tile counts by
					// AlignedUVScale, run the same rut at different texel sizes over a shared edge.
					const bool bCrossSpline =
						Fp.SplineIndex != Fq.SplineIndex || Fp.SplineIndex == INDEX_NONE;

					// Rate ALONG the road. Unlike a phase it cannot false-positive on a joint that merely
					// restarts the count.
					const double SMax = FMath::Max(Fp.AlignedUV0, Fq.AlignedUV0);
					const double SMin = FMath::Min(Fp.AlignedUV0, Fq.AlignedUV0);
					const double DRate = (bCrossSpline && SMax > UE_DOUBLE_SMALL_NUMBER) ? (1.0 - SMin / SMax) : 0.0;

					// Texel-size mismatch: two lanes of different width parametrise U over different distances,
					// so the texture runs at different rates across the seam even where the phase agrees.
					const double Wp = Fp.Lane->GetLaneWidthAt(Ip.Pos.SOffset);
					const double Wq = Fq.Lane->GetLaneWidthAt(Iq.Pos.SOffset);
					const double WMax = FMath::Max(Wp, Wq);
					const double WMin = FMath::Min(Wp, Wq);
					const double DGrad = (bCrossSpline && WMax > UE_DOUBLE_SMALL_NUMBER) ? (1.0 - WMin / WMax) : 0.0;

					// An explicit mirror. Alpha0 already carries the flag, so the two VALUES can agree at the
					// seam while the gradients run opposite ways -- which is a mirrored texture, not a match.
					const double DInv = (Fp.bInvertUV0 != Fq.bInvertUV0) ? 1.0 : 0.0;

					// THE LATERAL TERM IS WEIGHTED BY CO-DIRECTIONALITY, and without that it is NOISE.
					//
					// Alpha0 is a fraction across a lane's OWN width. Comparing two of them says something only
					// while the two lanes run along each other -- at a crossing the two fractions are unrelated
					// numbers, so TilePhase of their difference is essentially random per vertex. That produced
					// exactly what it sounds like: a scatter of full-strength vertices through an otherwise
					// mid-strength junction, i.e. black speckle in a dark-red field, and a mask too noisy for a
					// gradient to read at all.
					//
					// |dot| is the same co-directionality DDir is built from, so as the lanes turn away from
					// each other this term fades out exactly as DDir takes over -- no threshold, and the two
					// never both go quiet.
					const double DU = TilePhase(Up - Uq) * FMath::Abs(Dot);

					const double Terms[Term_Count] = { DU, DDir, DRate, DGrad, DInv };
					int32 Winner = 0;
					for (int32 t = 1; t < Term_Count; ++t)
					{
						if (Terms[t] > Terms[Winner]) { Winner = t; }
					}
					const double D = Terms[Winner];

					if (D > 0.0)
					{
						++FrameTermWins[Winner];
					}
					SeedMax(SFrame, VID, static_cast<float>(FMath::Clamp(D, 0.0, 1.0)));
				}
			}
		}
	}

	// ---------- A5. SplineCap ----------
	// A real start or end of a road spline. A closed lane's loop seam is excluded: AlignedUVScale deliberately
	// makes V close across it, so there is no discontinuity to mask -- see RegionUtils::FCapRef::bIsLoopSeam.
	{
		const TMap<uint64, RegionUtils::FCapRef> CapEdges = RegionUtils::GatherCapEdges(Data);
		for (const TPair<uint64, RegionUtils::FCapRef>& It : CapEdges)
		{
			if (!It.Value.bIsSplineEnd || It.Value.bIsLoopSeam)
			{
				continue;
			}
			// Unpack MakeEdgeKey: (Hi << 32) | Lo.
			const int32 Lo = static_cast<int32>(It.Key & 0xFFFFFFFFull);
			const int32 Hi = static_cast<int32>(It.Key >> 32);
			SeedMax(SCap, Lo, 1.0f);
			SeedMax(SCap, Hi, 1.0f);
		}
	}

	// ---------- Diagnostics ----------
	// Reported here rather than per mask, because the seeds are shared by both and this is where they are made.
	// The HISTOGRAM is the number that matters: a mask can be weak because the band is narrow (a radius
	// problem) or because the seeds themselves are weak (a MEASUREMENT problem), and those need opposite fixes.
	if (CVarVertexMaskStats.GetValueOnAnyThread() != 0)
	{
		for (int32 VID = 0; VID < NumV; ++VID)
		{
			if (SFrame[VID] > 0.0f)
			{
				const int32 B = FMath::Clamp(static_cast<int32>(SFrame[VID] * 10.0f), 0, 9);
				++FrameStrengthBuckets[B];
			}
		}

		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad vertex mask seeds: uvframe won by U %d, dir %d, rate %d, grad %d, invert %d"),
			FrameTermWins[Term_U], FrameTermWins[Term_Dir], FrameTermWins[Term_Rate],
			FrameTermWins[Term_Grad], FrameTermWins[Term_Inv]);

		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad vertex mask seeds: uvframe strength 0.0-0.1:%d 0.1-0.2:%d 0.2-0.3:%d 0.3-0.4:%d ")
			TEXT("0.4-0.5:%d 0.5-0.6:%d 0.6-0.7:%d 0.7-0.8:%d 0.8-0.9:%d 0.9-1.0:%d"),
			FrameStrengthBuckets[0], FrameStrengthBuckets[1], FrameStrengthBuckets[2], FrameStrengthBuckets[3],
			FrameStrengthBuckets[4], FrameStrengthBuckets[5], FrameStrengthBuckets[6], FrameStrengthBuckets[7],
			FrameStrengthBuckets[8], FrameStrengthBuckets[9]);
	}
}

void MetaRoad::FRoadVertexMaskField::GatherSeeds(ERoadMaskSource Sources, const FSourceStrengths& Strengths,
                                                  TArray<float>& OutStrength) const
{
	const int32 NumV = Num();
	OutStrength.Init(0.0f, NumV);
	if (NumV == 0)
	{
		return;
	}

	auto Fold = [&](ERoadMaskSource Bit, const TArray<float>& Src, float Scale)
	{
		if (!EnumHasAnyFlags(Sources, Bit) || Src.Num() != NumV || Scale <= 0.0f)
		{
			return;
		}
		for (int32 VID = 0; VID < NumV; ++VID)
		{
			OutStrength[VID] = FMath::Max(OutStrength[VID], Src[VID] * Scale);
		}
	};

	// Only the two art-call sources are scaled -- see FSourceStrengths for why the other three are not.
	Fold(ERoadMaskSource::RoadEdge,   SEdge,   FMath::Clamp(Strengths.RoadEdge,   0.0f, 1.0f));

	// UVFrame is REMAPPED rather than scaled: it is the one source whose value is a measurement, and the
	// floor/full pair is what turns "how much do these two frames disagree" into "how much to hide it".
	// Applied HERE rather than at seed time so the constructor's histogram keeps reporting the raw
	// measurement -- that is the number that says whether the rule is finding seams at all, and remapping it
	// before logging would hide exactly the bimodality this pair exists to answer.
	if (EnumHasAnyFlags(Sources, ERoadMaskSource::UVFrame) && SFrame.Num() == NumV)
	{
		const float Lo = FMath::Clamp(Strengths.SeamIgnoreBelow, 0.0f, 1.0f);
		// Kept strictly above Lo so the ramp never divides by zero; a Full at or below Floor degenerates to a
		// hard threshold at Floor, which is the honest reading of asking for a zero-width ramp.
		const float Hi = FMath::Max(Strengths.SeamFullAbove, Lo + UE_SMALL_NUMBER);
		for (int32 VID = 0; VID < NumV; ++VID)
		{
			const float Remapped = FMath::Clamp((SFrame[VID] - Lo) / (Hi - Lo), 0.0f, 1.0f);
			OutStrength[VID] = FMath::Max(OutStrength[VID], Remapped);
		}
	}
	Fold(ERoadMaskSource::PlanarFill, SPlanar, FMath::Clamp(Strengths.PlanarFill, 0.0f, 1.0f));
	Fold(ERoadMaskSource::LaneWidth,  SWidth,  1.0f);
	Fold(ERoadMaskSource::SplineCap,  SCap,    1.0f);
	Fold(ERoadMaskSource::JunctionInterior, SIsland, FMath::Clamp(Strengths.JunctionInterior, 0.0f, 1.0f));
}

void MetaRoad::FRoadVertexMaskField::ComputeMask(ERoadMaskSource Sources, double FadeDistance,
                                                  const FSourceStrengths& Strengths, TArray<double>& OutMask) const
{
	const int32 NumV = Num();
	OutMask.Init(0.0, NumV);
	if (NumV == 0)
	{
		return;
	}

	const double R = FMath::Max(1.0, FadeDistance);

	TArray<float> Strength;
	GatherSeeds(Sources, Strengths, Strength);

	if (CVarVertexMaskShowSeeds.GetValueOnAnyThread() != 0)
	{
		// The seed field, unfaded. Deliberately BEFORE the Dijkstra rather than after it with R = 1, so what is
		// shown is the measurement itself and not a one-centimetre version of the propagation.
		for (int32 VID = 0; VID < NumV; ++VID)
		{
			OutMask[VID] = Strength[VID];
		}
		return;
	}

	// DISTANCE SETS THE WIDTH, STRENGTH SETS THE DEPTH -- and keeping those two apart is the whole point of
	// this loop.
	//
	// A seed of strength s used to start at a VIRTUAL distance R*(1-s), which folded the two together: the
	// mask then read SmoothStep(s - x/R), so it hit zero at x = s*R and a half-strength seam produced a band
	// HALF the radius asked for. A user who typed 600 got 258 cm wherever the measured disagreement was 0.43,
	// with nothing to say why. What is wanted is a band that is always R wide and merely shallower where the
	// disagreement is smaller: Mask = s * SmoothStep(1 - x/R).
	//
	// That is a MAXIMUM-VALUE search rather than a shortest-path one, because two seeds of different strength
	// can reach one vertex and the stronger-but-further one may legitimately win. It is still Dijkstra: the
	// value along a path is non-increasing (SmoothStep falls with distance, the carried strength is constant),
	// so popping the largest value first is optimal, exactly as popping the smallest distance is in the usual
	// form. Each entry therefore carries the distance FROM ITS OWN SEED plus that seed's strength.
	TArray<double> Dist; // geodesic distance to the seed that currently owns this vertex
	Dist.Init(R, NumV);

	auto ValueAt = [R](double D, float S)
	{
		return static_cast<double>(S) * FMath::SmoothStep(0.0, 1.0, 1.0 - D / R);
	};

	// Ties broken on ascending VID, so the pop order -- and hence the result -- is a function of geometry
	// alone rather than of the heap's internal ordering.
	struct FNode { double Value; double D; float S; int32 VID; };
	auto Pred = [](const FNode& A, const FNode& B)
	{
		return A.Value != B.Value ? A.Value > B.Value : A.VID < B.VID; // MAX-heap on value
	};

	TArray<FNode> Heap;
	for (int32 VID = 0; VID < NumV; ++VID)
	{
		if (Strength[VID] <= 0.0f)
		{
			continue;
		}
		OutMask[VID] = Strength[VID]; // at the seed itself, x = 0 and SmoothStep(1) = 1
		Dist[VID] = 0.0;
		Heap.HeapPush(FNode{ static_cast<double>(Strength[VID]), 0.0, Strength[VID], VID }, Pred);
	}

	while (Heap.Num() > 0)
	{
		FNode Top;
		Heap.HeapPop(Top, Pred, EAllowShrinking::No);
		if (Top.Value < OutMask[Top.VID] - UE_DOUBLE_SMALL_NUMBER)
		{
			continue; // a stale entry -- this vertex was improved after it was pushed
		}

		const FVector& PosV = Data.Vertices3d[Top.VID].Vertex;
		for (int32 k = AdjStart[Top.VID]; k < AdjStart[Top.VID + 1]; ++k)
		{
			const int32 W = AdjTo[k];
			// 3D, so a slope counts: a band measured across a ramp is the band a user sees on it.
			const double ND = Top.D + FVector::Dist(PosV, Data.Vertices3d[W].Vertex);
			if (ND >= R)
			{
				continue; // past the fade, and the value can only fall further along this path
			}
			const double NV = ValueAt(ND, Top.S);
			if (NV > OutMask[W])
			{
				OutMask[W] = NV;
				Dist[W] = ND;
				Heap.HeapPush(FNode{ NV, ND, Top.S, W }, Pred);
			}
		}
	}

	if (CVarVertexMaskStats.GetValueOnAnyThread() != 0)
	{
		// REACH is the discriminator, and it is why this logs a distance rather than only the mask spread: a
		// band narrower than the panel says has two completely different causes. Reach close to R means the
		// radius simply is what it is. Reach far BELOW R means the field ran out of surface -- it stopped at a
		// hole, at the end of the domain, or (the common one) at the far side of a road narrower than the
		// radius, where every vertex is already within R of a seed and the gradient has nowhere to develop.
		int32 SeedCount = 0, Saturated = 0, Untouched = 0;
		double MaxReach = 0.0, MaskSum = 0.0;
		for (int32 VID = 0; VID < NumV; ++VID)
		{
			if (Strength[VID] > 0.0f) { ++SeedCount; }
			if (OutMask[VID] >= 0.999) { ++Saturated; }
			if (OutMask[VID] <= 0.001) { ++Untouched; }
			else { MaxReach = FMath::Max(MaxReach, Dist[VID]); }
			MaskSum += OutMask[VID];
		}

		auto CountSeeds = [this, NumV](ERoadMaskSource Bit, const TArray<float>& Src)
		{
			int32 N = 0;
			if (Src.Num() == NumV) { for (float S : Src) { N += (S > 0.0f) ? 1 : 0; } }
			return N;
		};

		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad vertex mask: radius %.0f cm, reached %.0f cm; %d/%d vertices seeded, %d fully masked, ")
			TEXT("%d untouched, mean %.3f | seeds by source: edge %d, uvframe %d, planar %d, width %d, cap %d, ")
			TEXT("island %d (edge x%.2f, planar x%.2f, island x%.2f)"),
			R, MaxReach, SeedCount, NumV, Saturated, Untouched, (NumV > 0 ? MaskSum / NumV : 0.0),
			EnumHasAnyFlags(Sources, ERoadMaskSource::RoadEdge)   ? CountSeeds(ERoadMaskSource::RoadEdge,   SEdge)   : -1,
			EnumHasAnyFlags(Sources, ERoadMaskSource::UVFrame)    ? CountSeeds(ERoadMaskSource::UVFrame,    SFrame)  : -1,
			EnumHasAnyFlags(Sources, ERoadMaskSource::PlanarFill) ? CountSeeds(ERoadMaskSource::PlanarFill, SPlanar) : -1,
			EnumHasAnyFlags(Sources, ERoadMaskSource::LaneWidth)  ? CountSeeds(ERoadMaskSource::LaneWidth,  SWidth)  : -1,
			EnumHasAnyFlags(Sources, ERoadMaskSource::SplineCap)  ? CountSeeds(ERoadMaskSource::SplineCap,  SCap)    : -1,
			EnumHasAnyFlags(Sources, ERoadMaskSource::JunctionInterior)
				? CountSeeds(ERoadMaskSource::JunctionInterior, SIsland) : -1,
			Strengths.RoadEdge, Strengths.PlanarFill, Strengths.JunctionInterior);
	}
}
