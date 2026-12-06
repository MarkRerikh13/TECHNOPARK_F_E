/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "DecalReport.h"

#include "DecalClaimTable.h"
#include "DecalColorField.h"
#include "DecalCutSelection.h"
#include "DecalKeys.h"
#include "DecalOverlapStats.h"
#include "HAL/IConsoleManager.h" // meta.road.LogDecalSteps, meta.road.LogDecalLane
#include "MetaRoadModule.h" // LogMetaRoad
#include "MetaRoadMeshBuild/Ops/RoadLaneGeometry.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

/**
 * `meta.road.LogDecalSteps 1`: for every colour step the probe finds near a lane end, print the vertex, whose cap
 * rings pass through it, and what each of that decal's triangles there asked for against what was written -- and
 * every end corner whose decals do not add up to one, with each decal's written value. The summary lines say how
 * many; this says which, for the case somebody can see and the counts cannot name.
 */
static TAutoConsoleVariable<int32> CVarLogDecalSteps(
	TEXT("meta.road.LogDecalSteps"), 0,
	TEXT("1 = log every decal colour step near a lane end, with its triangles' wants and the written value, every end corner off the sum, and every uncompensated cut seam segment; 2 = every step, mid-decal crossings included."),
	ECVF_Default);

/** LANE DUMP. One lane's whole colour field, corner by corner: the thing to read when a picture says a lane looks
 *  wrong and every summary says it is fine. */
static TAutoConsoleVariable<FString> CVarLogDecalLane(
	TEXT("meta.road.LogDecalLane"), TEXT(""),
	TEXT("A lane name, e.g. RoadSpline5/L1: log every drawn corner of it with its place, S, Alpha0, the value written, the value its triangle wanted, and the cut fade there."),
	ECVF_Default);

namespace MetaRoad
{
namespace
{
	/** Up to eight sites of one exception, ": (x y z, size cm, whose), ..." */
	FString DescribeSites(const TArray<FDecalCutReport::FCutSite>& Sites, const FDecalClaimTable& Table)
	{
		FString Text;
		for (int32 I = 0; I < FMath::Min(Sites.Num(), 8); ++I)
		{
			const FDecalCutReport::FCutSite& Site = Sites[I];
			Text += FString::Printf(TEXT("%s(%.0f %.0f %.0f, %.0f cm, %s)"), I == 0 ? TEXT(": ") : TEXT(", "),
				Site.Centre.X, Site.Centre.Y, Site.Centre.Z, Site.SizeCm, *Table.Describe(Site.Slot));
		}
		return Text;
	}

	/**
	 * MESH SCALE. The colour lives on vertices, so no transition can be thinner than one triangle: where the decal
	 * triangles are longer than the cut fade's radius, the strength swings from nothing to everything across a
	 * single edge whatever formula produces it -- the step is then a property of the mesh, not of the decal rule.
	 * This is the line that says which.
	 */
	FString DescribeDecalMeshScale(const FRoadTriangulationData& Data, const FDecalClaimTable& Table, double FadeRadiusCm)
	{
		const double FadeReach = FMath::Max(1.0, FadeRadiusCm);
		double LongestEdge = 0.0, SumEdge = 0.0;
		int32 EdgeSamples = 0, EdgesOverFade = 0;
		for (const TPair<int32, TArray<int32, TInlineAllocator<4>>>& It : Table.Kept)
		{
			if (!Data.Triangles.IsValidIndex(It.Key) || It.Value.IsEmpty())
			{
				continue;
			}
			const FIndex3i& T = Data.Triangles[It.Key];
			for (int32 K = 0; K < 3; ++K)
			{
				const double Len = (Data.Vertices3d[T[(K + 1) % 3]].Vertex - Data.Vertices3d[T[K]].Vertex).Length();
				LongestEdge = FMath::Max(LongestEdge, Len);
				SumEdge += Len;
				++EdgeSamples;
				EdgesOverFade += (Len > FadeReach) ? 1 : 0;
			}
		}
		return FString::Printf(
			TEXT("MetaRoad build: decal mesh scale -- cut fade %.0f cm; decal edges: mean %.0f, longest %.0f, ")
			TEXT("%d of %d longer than the fade (%.0f%%)"),
			FadeReach, EdgeSamples > 0 ? SumEdge / EdgeSamples : 0.0, LongestEdge,
			EdgesOverFade, EdgeSamples, EdgeSamples > 0 ? 100.0 * EdgesOverFade / EdgeSamples : 0.0);
	}
}

FString DescribeDecalCut(
	const FRoadTriangulationData& Data,
	const FDecalOverlapStats& Before,
	const FDecalClaimTable& Table,
	const FDecalCutReport& Cut,
	const FDecalCutReportSettings& Settings)
{
	const FVector WorstAt = Data.Triangles.IsValidIndex(Before.WorstTID)
		? LaneGeom::TriangleCentroid(Data, Before.WorstTID) : FVector::ZeroVector;
	FString Line = DescribeDecalOverlap(Before, WorstAt);
	if (!Settings.bLimit)
	{
		return Line;
	}

	// The predicted saving and the applied one are computed by different code over the same data, so printing
	// both turns "the cap works" into something a reader can check at a glance.
	Line += FString::Printf(
		TEXT("; cap %d ACTIVE, dropped %d claim(s), %d faded vertex-lane pair(s), ")
		TEXT("%d/%d lane(s) INTACT; %d cut lane(s) left in %d run(s), shortest %.0f cm; ")
		TEXT("HARD edges: %d at cuts, %d at lane borders, %d withheld on purpose"),
		Settings.Cap, Cut.DroppedClaims, Cut.SeamFadedVertices,
		Cut.IntactLanes, Cut.TotalLanes,
		Cut.CutLanes, Cut.SurvivingRuns, Cut.ShortestRunCm,
		Cut.HardEdgesAtCut, Cut.HardEdgesAtOwnBorder, Cut.HardEdgesWithheld);

	// THE CEILING. The same histogram after the cut: what the cap and its exceptions left on each triangle. The
	// exceptions may stack once on the cap and never on one another, so the worst here is cap + 1 at most; printed
	// on every build, pinned by MetaRoad.Decal.ShortCutsRestored [D2].
	{
		const FVector WorstAfterAt = Data.Triangles.IsValidIndex(Cut.AfterCut.WorstTID)
			? LaneGeom::TriangleCentroid(Data, Cut.AfterCut.WorstTID) : FVector::ZeroVector;
		FString Histogram;
		for (int32 Index = 0; Index < Cut.AfterCut.Buckets.Num(); ++Index)
		{
			if (Cut.AfterCut.Buckets[Index] > 0)
			{
				Histogram += FString::Printf(TEXT("%s%d x%d"), Histogram.IsEmpty() ? TEXT("") : TEXT(", "), Cut.AfterCut.Buckets[Index], Index + 1);
			}
		}
		Line += FString::Printf(TEXT("; AFTER the cut: %s; worst %d at %.0f %.0f %.0f; %d triangle(s) over the cap, %d above cap+1"),
			*Histogram, Cut.AfterCut.WorstCover, WorstAfterAt.X, WorstAfterAt.Y, WorstAfterAt.Z,
			Cut.AfterCut.TrianglesOverCap(Settings.Cap), Cut.AfterCut.TrianglesOverCap(Settings.Cap + 1));
	}

	// The seam by kind -- see AccumulateSeamFade. At a cap of 2 nearly everything is compensated; the other three
	// kinds are the cap-1 picture, and their being zero here is what says the cap-1 rule left a cap-2 road alone.
	Line += FString::Printf(
		TEXT("; SEAM %d segment(s): %d compensated (faded), %d chord(s) without a kept triangle across (unfaded), %d beside a parallel survivor (own vertices faded), %d continued by a survivor (unfaded), %d rut ending(s) (faded, uncompensated)")
		TEXT("; BESIDE: %d seam vertex(es) faded beside a parallel survivor by the width the lane is missing (mean fade %.2f); %d ring vertex(es) spared an uncompensated fade"),
		Cut.SeamSegments, Cut.SeamSegmentsCompensated, Cut.SeamSegmentsUnjudged, Cut.SeamSegmentsAlongLane,
		Cut.SeamSegmentsContinued, Cut.SeamSegmentsEnding,
		Cut.ParallelSeamVertices, Cut.ParallelSeamMeanFade(),
		Cut.RingVerticesSpared);

	if (Settings.bRestoreShortCuts)
	{
		// The cap's sanctioned exception, spelled out: what was given back, whose, where, and the overdraw it costs.
		Line += FString::Printf(TEXT("; %d claim(s) in %d region(s) shorter than %.0f cm kept OVER the cap (%d region(s) left cut as hidden under a coincident survivor, %d claim(s) held at the cap+1 ceiling across all rules)"),
			Cut.RestoredClaims, Cut.RestoredRegions, Settings.MinCutLengthCm, Cut.RestoreSkippedHidden, Cut.HeldAtCeiling);
		Line += DescribeSites(Cut.RestoredSites, Table);
	}
	if (Settings.bTails)
	{
		// The other sanctioned exception: the tails that keep every rut leaving its joint.
		Line += FString::Printf(TEXT("; %d claim(s) in %d tail(s) of up to %.0f cm kept OVER the cap at joints"),
			Cut.TailClaims, Cut.TailRegions, Settings.TailLengthCm);
		Line += DescribeSites(Cut.TailSites, Table);
	}
	if (Settings.bWholeWidth)
	{
		// The opposite of an exception: strips of lanes cut away beyond what the cap asked, for being narrower
		// than the lane less half a track. Where, and whose, so that a missing rut can be read as this rule's
		// doing and not as a hole in the cut.
		Line += FString::Printf(TEXT("; WHOLE WIDTH: %d claim(s) of %d lane(s) cut away as strips lacking more than %.0f cm of the lane's width"),
			Cut.WholeWidthClaims, Cut.WholeWidthLanes, 0.5 * Settings.TrackWidthCm);
		Line += DescribeSites(Cut.WholeWidthSites, Table);
	}
	return Line;
}

FString DescribeDecalCutSites(
	const FRoadTriangulationData& Data,
	const FDecalClaimTable& Table,
	const FDecalCutReport& Cut,
	const FDecalRutCoincidenceRule& Rule)
{
	FString Sites;
	const int32 Shown = FMath::Min(Cut.CutSites.Num(), 8);
	for (int32 I = 0; I < Shown; ++I)
	{
		const FDecalCutReport::FCutSite& Site = Cut.CutSites[I];

		// VISIBILITY. A cut rut is missed only where no survivor draws the same rut: under a coincident survivor
		// that survivor takes the whole share (the fade re-normalises) and the ground reads exactly as before. So:
		// the fraction of the region under a survivor whose rut coincides with the victim's at all three corners,
		// see FDecalRutCoincidenceRule.
		int32 Hidden = 0;
		for (const int32 TID : Site.TIDs)
		{
			const TArray<int32, TInlineAllocator<4>>* Survivors = Table.KeptAt(TID);
			if (!Survivors || !Data.Triangles.IsValidIndex(TID) || !Table.Polys.IsValidIndex(Site.Slot))
			{
				continue;
			}
			const FIndex3i& T = Data.Triangles[TID];
			bool bCovered = false;
			for (const int32 Other : *Survivors)
			{
				if (Other == Site.Slot || !Table.Polys.IsValidIndex(Other))
				{
					continue;
				}
				bool bAllCorners = true;
				for (int32 K = 0; K < 3 && bAllCorners; ++K)
				{
					bAllCorners = DecalRutCoincidence(Data, Table.Polys[Site.Slot], Table.Polys[Other], T[K], Rule).Get(0.0f) >= FDecalRutCoincidenceRule::CoincidentFloor;
				}
				bCovered |= bAllCorners;
			}
			Hidden += bCovered ? 1 : 0;
		}

		Sites += FString::Printf(TEXT("%s(%.0f %.0f %.0f, %.0f cm, %s cut, %d of %d tri under a coincident survivor)"),
			(I > 0) ? TEXT(", ") : TEXT(""), Site.Centre.X, Site.Centre.Y, Site.Centre.Z, Site.SizeCm,
			*Table.Describe(Site.Slot), Hidden, Site.TIDs.Num());
	}
	return FString::Printf(TEXT("MetaRoad build: decal cut sites -- %d region(s)%s: %s"),
		Cut.CutSites.Num(), (Cut.CutSites.Num() > Shown) ? TEXT(", biggest 8") : TEXT(""), *Sites);
}

void DumpDecalSeams(const FDecalClaimTable& Table, const FDecalCutReport& Cut)
{
	if (CVarLogDecalSteps.GetValueOnAnyThread() <= 0)
	{
		return;
	}
	for (const FDecalCutReport::FSeamReport& R : Cut.UncompensatedSegments)
	{
		UE_LOG(LogMetaRoad, Log,
			TEXT("MRSEAM (%.0f %.0f %.0f) %s under %s: edge %.1f deg to the lane, lanes %.1f deg apart, continued %.2f, weight %.2f, crossing %.2f%s"),
			R.Mid.X, R.Mid.Y, R.Mid.Z, *Table.Describe(R.Victim),
			R.Survivor != INDEX_NONE ? *Table.Describe(R.Survivor) : TEXT("nobody"),
			R.EdgeAngleDeg, R.LaneAngleDeg, R.Continued, R.Weight, R.Crossing,
			R.Weight * R.Crossing < 0.5f ? TEXT(" TIP") : TEXT(""));
	}
}

FDecalMaskReport ProbeDecalMask(
	const FRoadTriangulationData& Data,
	const FDecalClaimTable& Table,
	const FDecalCutPlan& Plan,
	const FDecalColorField& Field,
	double FadeRadiusCm)
{
	FDecalMaskReport Report;
	const bool bLogSteps = CVarLogDecalSteps.GetValueOnAnyThread() > 0;
	const FString LaneDumpName = CVarLogDecalLane.GetValueOnAnyThread();
	// (slot,VID) -> the rival whose rut lands on this decal most there, and how much. Filled by the paint
	// probe below, read by it and by the step dump.
	TMap<FDecalLaneVertexKey, TPair<int32, float>> BestRival;

	TSet<int32> EndVerts;
	for (const TPair<const FProceduralPolygon*, int32>& It : Table.SlotOf)
	{
		if (It.Key->GetType() == ERoadPolygonType::RoadLane)
		{
			const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(It.Key);
			EndVerts.Append(LaneGeom::CapRing(*Lane, true));
			EndVerts.Append(LaneGeom::CapRing(*Lane, false));
		}
	}

	double WorstAll = 0.0, WorstEnds = 0.0, WorstCuts = 0.0, WorstEndings = 0.0;
	int32 BadAll = 0, BadEnds = 0, SamplesEnds = 0, BadCuts = 0, SamplesCuts = 0, SamplesEndings = 0;
	for (const TPair<int32, TArray<int32, TInlineAllocator<4>>>& It : Table.Kept)
	{
		if (!Data.Triangles.IsValidIndex(It.Key) || It.Value.IsEmpty())
		{
			continue;
		}
		const FIndex3i& T = Data.Triangles[It.Key];
		for (int32 K = 0; K < 3; ++K)
		{
			if (!LaneDumpName.IsEmpty())
			{
				for (const int32 Slot : It.Value)
				{
					// A name, or a prefix of several ("RoadSpline" is every lane of the road).
					const FString SlotName = Table.Polys.IsValidIndex(Slot) ? Table.Describe(Slot) : FString();
					if (!SlotName.StartsWith(LaneDumpName))
					{
						continue;
					}
					const FProceduralPolygon* Poly = Table.Polys[Slot];
					const FRoadVertexInfo* Info = Data.Vertices3d[T[K]].Infos.Find(Poly);
					const auto* Lane = Poly->GetType() == ERoadPolygonType::RoadLane ? static_cast<const FProceduralPolygon_RoadLane*>(Poly) : nullptr;
					const FVector& P = Data.Vertices3d[T[K]].Vertex;
					UE_LOG(LogMetaRoad, Log, TEXT("MRLANE %s (%.0f %.0f) TID %d VID %d S %.0f a %.2f written %.2f want %.2f fade %.2f"),
						*SlotName, P.X, P.Y, It.Key, T[K],
						(Info && Lane) ? Lane->ResolveFrameSOffset(Info->Pos.SOffset) : -1.0, Info ? Info->Alpha0 : -1.0,
						1.0f - Field.Resolve(Poly, It.Key, T[K]), 1.0f - Field.Weakest(Poly, It.Key, T[K]), Field.SeamFadeAt(Poly, T[K]));
				}
			}

			// CUT CORNERS. Measured apart, not skipped: a fading rival weighs only what it still draws, so the sum
			// across a compensated seam holds, and this is where that shows [D10].
			bool bOnCut = false;
			bool bTakenUp = false;
			double Sum = 0.0;
			for (const int32 Slot : It.Value)
			{
				const FDecalLaneVertexKey Key(Slot, T[K]);
				if (Plan.SeamFade.Contains(Key))
				{
					bOnCut = true;
					bTakenUp |= !Plan.UncompensatedFade.Contains(Key);
				}
				Sum += 1.0 - Field.Resolve(Table.Polys[Slot], It.Key, T[K]);
			}
			const double Dev = FMath::Abs(Sum - 1.0);
			if (bOnCut && !bTakenUp)
			{
				// UNCOMPENSATED. The rut is ending in a stranger's territory and the sum here is meant to
				// fall, see FDecalCutPlan::UncompensatedFade. Counted apart, so that the compensated seams'
				// number stays a verdict.
				++SamplesEndings;
				WorstEndings = FMath::Max(WorstEndings, Dev);
				continue;
			}
			if (bOnCut)
			{
				++SamplesCuts;
				WorstCuts = FMath::Max(WorstCuts, Dev);
				BadCuts += (Dev > 0.05) ? 1 : 0;
				continue;
			}
			WorstAll = FMath::Max(WorstAll, Dev);
			BadAll += (Dev > 0.05) ? 1 : 0;
			if (EndVerts.Contains(T[K]))
			{
				++SamplesEnds;
				WorstEnds = FMath::Max(WorstEnds, Dev);
				BadEnds += (Dev > 0.05) ? 1 : 0;
				if (bLogSteps && Dev > 0.05)
				{
					FString Who;
					for (const int32 Slot : It.Value)
					{
						Who += FString::Printf(TEXT(" %s=%.2f"), *Table.Describe(Slot),
							1.0f - Field.Resolve(Table.Polys[Slot], It.Key, T[K]));
					}
					const FVector& P = Data.Vertices3d[T[K]].Vertex;
					UE_LOG(LogMetaRoad, Log, TEXT("MRENDSUM (%.0f %.0f %.0f) TID %d sum %.2f:%s"),
						P.X, P.Y, P.Z, It.Key, Sum, *Who);
				}
			}
		}
	}
	Report.WorstAtEnds = WorstEnds;
	Report.EndCornersOff = BadEnds;
	Report.EndCorners = SamplesEnds;
	Report.WorstAtCuts = WorstCuts;
	Report.CutCornersOff = BadCuts;
	Report.CutCorners = SamplesCuts;
	Report.UncompensatedSeamCorners = SamplesEndings;

	double WorstSpread = 0.0, WorstSpreadEnds = 0.0;
	int32 SteppyAll = 0, SteppyEnds = 0;
	TArray<TPair<double, FDecalLaneVertexKey>> Steps; // (spread, (slot,VID) key) -- where and whose, not just how many
	for (const TPair<FDecalLaneVertexKey, TPair<float, float>>& It : Field.Spread())
	{
		const double Spread = It.Value.Value - It.Value.Key;
		const int32 VID = It.Key.VID;
		WorstSpread = FMath::Max(WorstSpread, Spread);
		SteppyAll += (Spread > 0.25) ? 1 : 0;
		if (Spread > 0.25)
		{
			Steps.Add({ Spread, It.Key });
		}
		if (EndVerts.Contains(VID))
		{
			WorstSpreadEnds = FMath::Max(WorstSpreadEnds, Spread);
			SteppyEnds += (Spread > 0.25) ? 1 : 0;
		}
	}

	Report.Steps = Steps.Num();

	// THE PAINT. A vertex's written value serves every triangle around it, and the ground painted wrong is the
	// area of the triangles that asked for something else: per (decal, vertex), the area-weighted RMS distance
	// between what each triangle asked for and what was written. A step onto a sliver scores nothing here and a
	// full count in the steps above; a step between two lane-wide triangles scores in both. Weighted by area
	// whichever way the field averaged, so the two weightings are compared on the ground they paint [D9].
	{
		TMap<FDecalLaneVertexKey, TPair<double, double>> AreaError; // (slot,VID) -> (sum area x (want - written)^2, sum area)
		for (const TPair<const FProceduralPolygon*, int32>& It : Table.SlotOf)
		{
			for (const int32 TID : It.Key->TrianglesIDs)
			{
				if (!Table.IsKept(TID, It.Value))
				{
					continue;
				}
				const FIndex3i& T = Data.Triangles[TID];
				const double Area = FMath::Max(1.0, LaneGeom::TriangleArea(Data, TID));
				for (int32 K = 0; K < 3; ++K)
				{
					const double Want = Field.Weakest(It.Key, TID, T[K]);
					const double Written = Field.Resolve(It.Key, TID, T[K]);
					const FDecalLaneVertexKey Key(It.Value, T[K]);
					TPair<double, double>& Acc = AreaError.FindOrAdd(Key);
					Acc.Key += Area * FMath::Square(Want - Written);
					Acc.Value += Area;

					// Who is dividing this decal here -- the pair is what turns a position into a diagnosis.
					if (const TArray<int32, TInlineAllocator<4>>* Here = Table.KeptAt(TID))
					{
						for (const int32 Other : *Here)
						{
							if (Other == It.Value || !Table.Polys.IsValidIndex(Other))
							{
								continue;
							}
							const float C = Field.Coincidence(It.Key, Table.Polys[Other], T[K]);
							TPair<int32, float>& Best = BestRival.FindOrAdd(Key, { INDEX_NONE, -1.0f });
							if (C > Best.Value)
							{
								Best = { Other, C };
							}
						}
					}
				}
			}
		}
		Report.WorstAreaDeviation = 0.0;
		Report.VerticesOverAreaDeviation = 0;
		TArray<TPair<double, FDecalLaneVertexKey>> Painted; // (rms, key), the visible ones
		for (const TPair<FDecalLaneVertexKey, TPair<double, double>>& It : AreaError)
		{
			const double Rms = It.Value.Value > 0.0 ? FMath::Sqrt(It.Value.Key / It.Value.Value) : 0.0;
			Report.WorstAreaDeviation = FMath::Max(Report.WorstAreaDeviation, Rms);
			if (Rms > 0.1)
			{
				++Report.VerticesOverAreaDeviation;
				Painted.Add({ Rms, It.Key });
			}
		}

		// The worst of them by name: which decal, against which.
		Painted.Sort([](const TPair<double, FDecalLaneVertexKey>& A, const TPair<double, FDecalLaneVertexKey>& B) { return A.Key > B.Key; });
		FString Where;
		const int32 Shown = FMath::Min(Painted.Num(), 8);
		for (int32 I = 0; I < Shown; ++I)
		{
			const int32 Slot = Painted[I].Value.Slot;
			const int32 VID = Painted[I].Value.VID;
			const FVector& P = Data.Vertices3d[VID].Vertex;
			const TPair<int32, float>* Rival = BestRival.Find(Painted[I].Value);
			Where += FString::Printf(TEXT("%s(%.0f %.0f %.0f, %.2f, %s vs %s c=%.2f)"),
				(I > 0) ? TEXT(", ") : TEXT(""), P.X, P.Y, P.Z, Painted[I].Key,
				*Table.Describe(Slot), Rival ? *Table.Describe(Rival->Key) : TEXT("nobody"), Rival ? Rival->Value : 0.0f);
		}
		UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad build: decal paint -- %d vertex(es) painted off by more than 0.10 (area-weighted RMS)%s%s%s"),
			Painted.Num(), Painted.Num() > Shown ? TEXT(", worst 8") : TEXT(""), Painted.IsEmpty() ? TEXT("") : TEXT(": "), *Where);
	}

	// THE STEPS. Where the hard edges are, worst first: a count says how many, only a position says whether they
	// are the ones somebody is looking at, and a step of half a decal's strength between two neighbouring
	// triangles is a line across a rut. Binned by distance to the nearest lane end, because the track-width rule
	// leaves its steps within a triangle or two of a joint, where the ruts still coincide, and a step far from
	// any lane end is one the rule did not reach [D7].
	if (!Steps.IsEmpty())
	{
		Steps.Sort([](const TPair<double, FDecalLaneVertexKey>& A, const TPair<double, FDecalLaneVertexKey>& B) { return A.Key > B.Key; });
		FString Where;
		const int32 Shown = FMath::Min(Steps.Num(), 8);
		for (int32 I = 0; I < Shown; ++I)
		{
			const FVector& P = Data.Vertices3d[Steps[I].Value.VID].Vertex;
			Where += FString::Printf(TEXT("%s(%.0f %.0f %.0f, %.2f)"),
				(I > 0) ? TEXT(", ") : TEXT(""), P.X, P.Y, P.Z, Steps[I].Key);
		}

		int32 NearJoint = 0, MidJoint = 0, FarJoint = 0;
		for (const TPair<double, FDecalLaneVertexKey>& Step : Steps)
		{
			const int32 StepSlot = Step.Value.Slot;
			const int32 StepVID = Step.Value.VID;
			const FVector& P = Data.Vertices3d[StepVID].Vertex;
			double Nearest = TNumericLimits<double>::Max();
			for (const int32 EndVID : EndVerts)
			{
				Nearest = FMath::Min(Nearest, (Data.Vertices3d[EndVID].Vertex - P).Length());
			}
			if (Nearest <= 400.0)       { ++NearJoint; }
			else if (Nearest <= 1200.0) { ++MidJoint; }
			else                        { ++FarJoint; }

			// THE DUMP: whose caps pass through this vertex, and every triangle of this decal at it -- what it
			// asked for, what was written, how big it is, who else covers it, and which side of an end the
			// averaging put it on.
			// 1 = the steps near an end, 2 = every step, mid-decal crossings included.
			if (bLogSteps && (Nearest <= 1200.0 || CVarLogDecalSteps.GetValueOnAnyThread() >= 2) && Table.Polys.IsValidIndex(StepSlot))
			{
				FString Caps;
				for (const TPair<const FProceduralPolygon*, int32>& Owner : Table.SlotOf)
				{
					if (Owner.Key->GetType() != ERoadPolygonType::RoadLane)
					{
						continue;
					}
					const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(Owner.Key);
					if (LaneGeom::CapRing(*Lane, true).Contains(StepVID))  { Caps += FString::Printf(TEXT(" %s.begin"), *Table.Describe(Owner.Value)); }
					if (LaneGeom::CapRing(*Lane, false).Contains(StepVID)) { Caps += FString::Printf(TEXT(" %s.end"), *Table.Describe(Owner.Value)); }
				}
				FString Tris;
				const FProceduralPolygon* StepPoly = Table.Polys[StepSlot];
				for (const int32 TID : StepPoly->TrianglesIDs)
				{
					if (!Table.IsKept(TID, StepSlot))
					{
						continue;
					}
					const FIndex3i& T = Data.Triangles[TID];
					if (T.A != StepVID && T.B != StepVID && T.C != StepVID)
					{
						continue;
					}
					FString Cover;
					if (const TArray<int32, TInlineAllocator<4>>* Here = Table.KeptAt(TID))
					{
						for (const int32 Other : *Here)
						{
							if (Other != StepSlot) { Cover += TEXT(" ") + Table.Describe(Other); }
						}
					}
					const double Area = LaneGeom::TriangleArea(Data, TID);
					Tris += FString::Printf(TEXT(" [TID %d want %.2f written %.2f, %.0f cm2%s, with:%s]"),
						TID, 1.0f - Field.Weakest(StepPoly, TID, StepVID), 1.0f - Field.Resolve(StepPoly, TID, StepVID),
						Area, Field.BeforeSomeonesEnd(StepSlot, TID, StepVID) ? TEXT(", NEAR SIDE of an end") : TEXT(""),
						Cover.IsEmpty() ? TEXT(" nobody") : *Cover);
				}
				// The rival with the most coincidence here, and the angle between the two lanes' directions: a
				// crossing at a wide angle has ruts that meet at points, a merge has ruts that run together.
				FString RivalText = TEXT(" nobody");
				if (const TPair<int32, float>* Rival = BestRival.Find(Step.Value))
				{
					FString Angle;
					FVector TA, TB;
					if (Table.Polys.IsValidIndex(Rival->Key)
						&& LaneGeom::LaneDirectionAtVertex(Data, StepPoly, StepVID, TA)
						&& LaneGeom::LaneDirectionAtVertex(Data, Table.Polys[Rival->Key], StepVID, TB))
					{
						Angle = FString::Printf(TEXT(", %.1f deg between the lanes"), LaneGeom::AngleBetweenLinesDeg(TA, TB));
					}
					RivalText = FString::Printf(TEXT(" %s c=%.2f%s"), *Table.Describe(Rival->Key), Rival->Value, *Angle);
				}
				UE_LOG(LogMetaRoad, Log, TEXT("MRSTEP (%.0f %.0f %.0f) %s spread %.2f, %.0f cm from an end; vs%s; caps here:%s; triangles:%s"),
					P.X, P.Y, P.Z, *Table.Describe(StepSlot), Step.Key, Nearest, *RivalText,
					Caps.IsEmpty() ? TEXT(" none") : *Caps, *Tris);
			}
		}

		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad build: decal steps -- %d over 0.25; from the nearest lane end: ")
			TEXT("%d within 4 m, %d within 12 m, %d further%s: %s"),
			Steps.Num(), NearJoint, MidJoint, FarJoint,
			(Steps.Num() > Shown) ? TEXT("; worst 8") : TEXT(""), *Where);
	}

	// THE DIMMING. The colour takes the strongest of the overlap share, the lane-width mask and the cut fade. On
	// screen they are indistinguishable -- all three just make a decal darker -- so this line says which one is
	// responsible at each corner [D10].
	{
		int32 ByShare = 0, ByWidth = 0, ByFade = 0, Untouched = 0;
		double WorstShare = 0.0, WorstWidth = 0.0, WorstFade = 0.0;
		for (const TPair<const FProceduralPolygon*, int32>& It : Table.SlotOf)
		{
			for (const int32 TID : It.Key->TrianglesIDs)
			{
				if (!Table.IsKept(TID, It.Value))
				{
					continue;
				}
				const FIndex3i& T = Data.Triangles[TID];
				for (int32 K = 0; K < 3; ++K)
				{
					// Every term is asked of FDecalColorField, never re-derived here nor read out of the plan:
					// with bDimAtCuts off the fade is not applied, and a probe that still reported it would call
					// a full-strength decal dimmed [D10].
					const float ShareTerm = 1.0f - Field.Share(It.Key, TID, T[K]);
					const float WidthTerm = Field.WidthMask(It.Key, T[K]);
					const float FadeTerm = Field.SeamFadeAt(It.Key, T[K]);

					WorstShare = FMath::Max<double>(WorstShare, ShareTerm);
					WorstWidth = FMath::Max<double>(WorstWidth, WidthTerm);
					WorstFade  = FMath::Max<double>(WorstFade,  FadeTerm);

					const float Top = FMath::Max3(ShareTerm, WidthTerm, FadeTerm);
					if (Top < 0.01f)          { ++Untouched; }
					else if (Top == ShareTerm) { ++ByShare; }
					else if (Top == WidthTerm) { ++ByWidth; }
					else                       { ++ByFade; }
				}
			}
		}
		UE_LOG(LogMetaRoad, Log,
			TEXT("MetaRoad build: decal dimming -- %d corner(s) at full strength; dimmed by OVERLAP %d (worst %.2f), ")
			TEXT("by LANE WIDTH %d (worst %.2f), by CUT %d (worst %.2f)"),
			Untouched, ByShare, WorstShare, ByWidth, WorstWidth, ByFade, WorstFade);
	}

	UE_LOG(LogMetaRoad, Log, TEXT("%s"), *DescribeDecalMeshScale(Data, Table, FadeRadiusCm));

	UE_LOG(LogMetaRoad, Log,
		TEXT("MetaRoad build: decal partition -- worst |sum-1| %.3f, %d corner(s) off by >0.05; ")
		TEXT("at lane ENDS: worst %.3f, %d of %d off; at CUT seams: worst %.3f, %d of %d off, ")
		TEXT("%d more at uncompensated rut endings (sum meant to fall, worst %.3f). ")
		TEXT("Per-decal STEP across a vertex: worst %.3f, %d over 0.25 (at ends: worst %.3f, %d). ")
		TEXT("Written value off what its triangles asked for, area-weighted RMS: worst %.3f, %d vertex(es) over 0.10"),
		WorstAll, BadAll, WorstEnds, BadEnds, SamplesEnds, WorstCuts, BadCuts, SamplesCuts, SamplesEndings, WorstEndings,
		WorstSpread, SteppyAll, WorstSpreadEnds, SteppyEnds,
		Report.WorstAreaDeviation, Report.VerticesOverAreaDeviation);
	return Report;
}

} // namespace MetaRoad
