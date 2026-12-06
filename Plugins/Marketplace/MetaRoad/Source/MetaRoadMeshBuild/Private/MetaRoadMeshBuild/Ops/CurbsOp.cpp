/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadLayerOps.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "MetaRoadMeshBuild/RoadLanePolylineArrangement.h"
#include "MetaRoadMeshBuild/Utils/OpUtils.h"
#include "MetaRoadMeshBuild/Utils/CurveUtils.h"
#include "MetaRoadMeshBuild/Utils/MeshUtils.h"
#include "DynamicMesh/MeshNormals.h"
#include "Assets/RoadCurbProfile.h"
#include "RoadFeature.h"           // FRoadFeatureLine / FRoadFeatureCurb (feature curb pass)
#include "RoadFeatureSweep.h"
#include "MetaRoadMeshBuild/ArrangementMatch.h" // ProjectOnPolyline (welded-curb Seg/T recovery)
#include "Algo/Reverse.h"

#define LOCTEXT_NAMESPACE "FCurbsOp"

using namespace MetaRoad;

struct FCurbRoadPosition : public FRoadPosition
{
	int SectionIndex = 0; // For dynamic mesh GroupID
	double CurbsHeight;

};


struct FRoadLanePolylineCurb : public TRoadLanePolyline<FCurbRoadPosition, FRoadLanePolylineCurb>
{
	URoadCurbProfile* Profile = nullptr;
	UMaterialInterface* OverrideMaterial = nullptr;

	virtual bool CanAppend(const FRoadLanePolylineCurb& Other, EAppendMode AppendMode, double Tolerance) const override
	{

		if (Profile != Other.Profile)
		{
			return false;
		}

		if (OverrideMaterial != Other.OverrideMaterial)
		{
			return false;
		}

		return TRoadLanePolyline<FCurbRoadPosition, FRoadLanePolylineCurb>::CanAppend(Other, AppendMode, Tolerance);
	}
};

using FRoadCurbArrangement = TRoadLanePolylineArrangement<FRoadLanePolylineCurb>;


static bool MakeCurb(const FRoadLanePolylineCurb& Polyline, const URoadCurbProfile* Profile, FDynamicMesh3& DynamicMesh, int MaterialID, double UV0Scale)
{
	check(Profile);

	if (Profile->CurbCurve.GetRichCurveConst()->GetNumKeys() < 2)
	{
		return false;
	}

	MeshUtils::EnableDefaultAttributes(DynamicMesh, true, false, true, true, 1);

	auto* MaterialIDOverlay = DynamicMesh.Attributes()->GetMaterialID();
	auto* UV0Overlay = DynamicMesh.Attributes()->GetUVLayer(0);

	const float MaxSquareDistanceFromCurve = 0.01f;
	const float Tolerance = 0.01f;
	const int ReparamSteps = 200;

	TArray<float> Values;
	TArray<float> Times;
	if (!CurveUtils::CurveToPolyline(*Profile->CurbCurve.GetRichCurveConst(), 0.0, Profile->Width, MaxSquareDistanceFromCurve, Tolerance, ReparamSteps, Values, Times))
	{
		return false;
	}
	const int StepSize = Values.Num();
	
	TArray<float> AccumulatedValue;
	AccumulatedValue.SetNum(StepSize);
	for (int i = 1; i < StepSize; ++i)
	{
		AccumulatedValue[i] = AccumulatedValue[i - 1] + FMath::Sqrt(FMath::Square(Values[i] - Values[i - 1]) + FMath::Square(Times[i] - Times[i - 1]));
	}

	float MinValue, MaxValue;
	Profile->CurbCurve.GetRichCurveConst()->GetValueRange(MinValue, MaxValue);

	float MinTime, MaxTime;
	Profile->CurbCurve.GetRichCurveConst()->GetTimeRange(MinTime, MaxTime);

	float AccumulatedLength = 0;
	TArray<FVector2D> UV;
	UV.Reserve(Polyline.Num() * StepSize);
	for (int Step = 0; Step < Polyline.Num(); ++Step)
	{
		auto& RefPoint = Polyline[Step];

		FVector UpVector;
		FVector RightVector;
		FVector ForwardVector;
		double SinA;
		GetThreeVectors(Polyline.Vertices, Step, RightVector, UpVector, ForwardVector, SinA);

		for (int i = 0; i < StepSize; ++i)
		{
			FVector3d Vertex = RefPoint.Location - RightVector * (Times[i] - (MaxTime - MinTime) * 0.5) / SinA + UpVector * (Values[i] - MaxValue + RefPoint.CurbsHeight);
			DynamicMesh.AppendVertex(Vertex);

			UV.Add(FVector2D(AccumulatedLength, (AccumulatedValue.Last() - AccumulatedValue[i])) * UV0Scale);
		}

		if (Step != Polyline.Num() - 1)
		{
			AccumulatedLength += (Polyline[Step].Location - Polyline[Step + 1].Location).Length();
		}
	}

	for (int Step = 0; Step < Polyline.Num() - 1; ++Step)
	{
		for (int i = 0; i < StepSize - 1; ++i)
		{
			const FIndex3i T1 = {
				(Step + 0) * StepSize + 0 + i,
				(Step + 1) * StepSize + 0 + i,
				(Step + 0) * StepSize + 1 + i,
			};
			const FIndex3i T2 = {
				(Step + 1) * StepSize + 0 + i,
				(Step + 1) * StepSize + 1 + i,
				(Step + 0) * StepSize + 1 + i,
			};

			const int TID1 = DynamicMesh.AppendTriangle(T1);
			const int TID2 = DynamicMesh.AppendTriangle(T2);

			const FVector2D& UV1A = UV[T1.A];
			const FVector2D& UV1B = UV[T1.B];
			const FVector2D& UV1C = UV[T1.C];

			const FVector2D& UV2A = UV[T2.A];
			const FVector2D& UV2B = UV[T2.B];
			const FVector2D& UV2C = UV[T2.C];

			const int MinU1 = (int)(FMath::Min3(UV1A.X, UV1B.X, UV1C.X));
			const int MinU2 = (int)(FMath::Min3(UV2A.X, UV2B.X, UV2C.X));

			UV0Overlay->SetTriangle(TID1, FIndex3i{
				UV0Overlay->AppendElement(FVector2f(UV1A.X - MinU1, UV1A.Y)),
				UV0Overlay->AppendElement(FVector2f(UV1B.X - MinU1, UV1B.Y)),
				UV0Overlay->AppendElement(FVector2f(UV1C.X - MinU1, UV1C.Y)),
			});

			UV0Overlay->SetTriangle(TID2, FIndex3i{
				UV0Overlay->AppendElement(FVector2f(UV2A.X - MinU2, UV2A.Y)),
				UV0Overlay->AppendElement(FVector2f(UV2B.X - MinU2, UV2B.Y)),
				UV0Overlay->AppendElement(FVector2f(UV2C.X - MinU2, UV2C.Y)),
			});

			MaterialIDOverlay->SetValue(TID1, MaterialID);
			MaterialIDOverlay->SetValue(TID2, MaterialID);

			DynamicMesh.SetTriangleGroup(TID1, Polyline[Step].SectionIndex);
			DynamicMesh.SetTriangleGroup(TID2, Polyline[Step].SectionIndex);
		}
	}

	return true;
}

/**
 * Fill one curb vertex from a point on the producer's authored line: Location's XY+Z comes from the caller (an exact
 * arrangement vertex), orientation and per-node sidewalk height are interpolated from the authored segment [Seg,Seg+1]
 * at T, then Z is raised to the sidewalk surface. Shared by the magnetized and welded curb paths so both -- and the
 * drape fallback -- raise Z identically and stay consistent. (Location.Z arrives as the resolved GROUND Z; the sidewalk
 * HeightOffset is added here.)
 */
static void SetCurbVertexFromLine(FCurbRoadPosition& Pos, const FVector& Location, const FRoadFeatureLine& Line, int32 Seg, double T)
{
	const FRoadPosition& A = Line.Vertices[Seg];
	const FRoadPosition& B = Line.Vertices[Seg + 1];
	const double HA = Line.VertexHeights.IsValidIndex(Seg)     ? Line.VertexHeights[Seg]     : 0.0;
	const double HB = Line.VertexHeights.IsValidIndex(Seg + 1) ? Line.VertexHeights[Seg + 1] : 0.0;

	Pos.Quat    = FQuat::Slerp(A.Quat, B.Quat, T);
	Pos.SOffset = FMath::Lerp(A.SOffset, B.SOffset, T);
	Pos.ROffset = FMath::Lerp(A.ROffset, B.ROffset, T);
	Pos.Location = Location;
	Pos.Location.Z += FMath::Lerp(HA, HB, T); // raise to the sidewalk surface
	Pos.SectionIndex = 0; // one group; FCurbsOp runs no SplitBySections
	Pos.CurbsHeight = 0.5;
}

/**
 * Sweep positions for a WELDED curb run, along its OWN exact arrangement VID chain (FeatureLineWeldedPaths) -- the
 * curb-typed twin of BuildMarkFromWeldedPath, so a welded curb hugs the mesh edges exactly (through every crossing
 * vertex) instead of draping a chord between its authored vertices. Position is the resolved arrangement vertex;
 * orientation and per-node sidewalk height are recovered by projecting each chain vertex back onto the producer's
 * authored line (ProjectOnPolyline gives Seg/T), then filled EXACTLY as the magnetized path does.
 */
static bool BuildCurbFromWeldedPath(const FRoadTriangulationData& Data, TConstArrayView<int32> VIDs,
	const FRoadFeatureLine& Line, TArray<FCurbRoadPosition>& OutVertices)
{
	if (VIDs.Num() < 2)
	{
		return false;
	}

	// The authored line, projected to 2D, is the parametrization the welded chain (incl. crossing vertices) maps back onto.
	TArray<FVector2d> Approx;
	Approx.Reserve(Line.Vertices.Num());
	for (const FRoadPosition& V : Line.Vertices)
	{
		Approx.Add(FVector2d(V.Location.X, V.Location.Y));
	}

	OutVertices.SetNumZeroed(VIDs.Num());
	for (int32 i = 0; i < VIDs.Num(); ++i)
	{
		const FVector Location = Data.Vertices3d[VIDs[i]].Vertex; // exact arrangement vertex (resolved ground Z)
		int32 Seg = 0;
		double T = 0.0;
		MetaRoad::ArrangementMatch::ProjectOnPolyline(Approx, FVector2d(Location.X, Location.Y), Seg, T);
		SetCurbVertexFromLine(OutVertices[i], Location, Line, Seg, T);
	}

	return true;
}

static TArray<FCurbRoadPosition> MakePolylineCurb(TConstArrayView<FArrangementVertex3d> Vertexes, const TArray<int>& VerticesIDs, const FProceduralPolygon* PolyFilter)
{
	TArray<FRoadPosition> Tmp = RoadPolygonUtils::MakePolyline(Vertexes, VerticesIDs, PolyFilter);
	TArray<FCurbRoadPosition> Ret;
	Ret.SetNumZeroed(Tmp.Num());
	for (int i = 0; i < Tmp.Num(); ++i)
	{
		*static_cast<FRoadPosition*>(&Ret[i]) = Tmp[i];
	}

	if (PolyFilter && PolyFilter->GetType() == ERoadPolygonType::RoadLane)
	{
		auto* LanePoly = static_cast<const FProceduralPolygon_RoadLane*>(PolyFilter);
		for (auto& It : Ret)
		{
			It.SectionIndex = LanePoly->GetSectionIndex();
			It.CurbsHeight = 0.5;// LanePoly->GetRoadZone().Get<FRoadZoneSidewalk>().DefaultHeight + 0.5; // Add 0.5cm so that the curb is slightly higher than the sidewalk
		}
	}
	else
	{
		// Every other polyline source (today: the looped road zone's ring) gets the SAME 0.5 cm lift. It used to
		// keep the 0.0 left by SetNumZeroed, so an island curb sat half a centimetre below every lane curb it
		// stitches to -- hidden by the arrangement's 1 cm merge tolerance, but 0.5 cm IS the whole remaining curb
		// at the shallow end of a curb cut.
		for (auto& It : Ret)
		{
			It.CurbsHeight = 0.5;
		}
	}
	return Ret;
}


FCurbsOp::FCurbsOp(TSharedPtr<const FRoadTriangulationData> InBaseData)
	: BaseData(MoveTemp(InBaseData))
{
	// Runs on the game thread during op setup (see RoadComputeFactoryRegistry "RoadCurbs" factory).
	// FRoadZone::CurbProfile is a TSoftObjectPtr; resolve it here so CalculateResult (worker
	// thread) can read it via .Get() -- LoadSynchronous is unsafe off the game thread. BaseData is the
	// same shared instance the compute reads, so the assets become resident before the build runs.
	if (!BaseData)
	{
		return;
	}
	for (const auto& Poly : BaseData->Polygons)
	{
		if (!Poly)
		{
			continue;
		}
		// Any zone, not just sidewalks -- the curb config is a base FRoadZone concern. Preloading unconditionally
		// costs at most one already-resident soft-pointer resolve per polygon; the alternative (mirroring the
		// sweep's flag tests here) is a second copy of that predicate which would go stale on its own.
		if (const FRoadZone* Zone = Poly->GetRoadZone().GetPtr<FRoadZone>())
		{
			Zone->CurbProfile.LoadSynchronous(); // const; makes the curb profile asset resident
		}
	}
	// Feature curb lines carry their own soft URoadCurbProfile refs (worker-gathered unresolved) -- make resident.
	for (const FRoadFeatureLine& Line : BaseData->Inputs.FeatureLines)
	{
		if (const FRoadFeatureCurb* CF = Line.Feature.GetPtr<FRoadFeatureCurb>())
		{
			CF->CurbProfile.LoadSynchronous();
		}
	}
}

void FCurbsOp::CalculateResult(FProgressCancel* Progress)
{
	ResultInfo.Result = EGeometryResultType::InProgress;

	if (!BaseData || BaseData->ResultInfo.HasFailed())
	{
		ResultInfo.SetFailed(LOCTEXT("CalculateResultFail_Input", "FCurbsOp: input data is failed"));
		return;
	}

	FRoadCurbArrangement Arrangement;

	// Cancellation. This op took a FProgressCancel* and never once looked at it -- and on a large scope the
	// curb sweep is the longest layer there is, so Cancel, or any property edit that restarts the build,
	// waited for the whole thing to finish regardless.
	auto IsCancelled = [Progress]() { return Progress && Progress->Cancelled(); };

	// Add road lanes mark attributes to Arrangement
	for (const auto& Poly : BaseData->Polygons)
	{
		if (IsCancelled()) { ResultInfo.Result = EGeometryResultType::Cancelled; return; }
		// ANY zone subtype, not just sidewalks: the curb flags and profile are base FRoadZone fields now. What
		// still differs is the ANCHOR, and it comes for free from the boundary polyline -- MakePolylineCurb reads
		// FRoadVertexInfo::HeightOffset, which is the sidewalk lift on a sidewalk and 0 everywhere else, so a
		// driving lane's curb top lands flush with the carriageway and the profile falls below it.
		// An empty zone (the ZeroLaneIndex centre-line polygon, a feature-line polygon) has no curb flags set and
		// falls through, as does every polygon type the switch below does not name.
		if (auto* Zone = Poly->GetRoadZone().GetPtr<FRoadZone>())
		{
			auto AddToArrangement = [this, &Poly, Zone, &Arrangement](const TArray<int>& VIDs, bool bReverse)
			{
				FRoadLanePolylineCurb Polyline;
				Polyline.Vertices = MakePolylineCurb(BaseData->Vertices3d.View(), VIDs, Poly.Get());
				if (bReverse)
				{
					Algo::Reverse(Polyline.Vertices);
				}
				Polyline.Profile = Zone->CurbProfile.Get();
				Polyline.OverrideMaterial = Zone->bOverrideCurbMaterial ? Zone->OverrideCurbMaterial : nullptr;
				if (Polyline.Vertices.Num() > 1)
				{
					const double ArrangementTolerance = 1.0;
					Arrangement.Insert(MoveTemp(Polyline), ArrangementTolerance);
				}
			};

			if (Poly->GetType() == ERoadPolygonType::RoadLane)
			{
				auto *LanePoly = static_cast<FProceduralPolygon_RoadLane*>(Poly.Get());
				const bool bIsRight = LanePoly->GetLaneIndex() >= 0;
				if (Zone->bBeginCurb && !LanePoly->IsLoop())
				{
					AddToArrangement(LanePoly->BeginCapVertices, bIsRight);
				}
				if (Zone->bEndCurb && !LanePoly->IsLoop())
				{
					AddToArrangement(LanePoly->EndCapVertices, !bIsRight);
				}
				if (Zone->bInsideCurb)
				{
					AddToArrangement(LanePoly->InsideLineVertices, !bIsRight);
				}
				if (Zone->bOutsideCurb)
				{
					AddToArrangement(LanePoly->OutsideLineVertices, bIsRight);
				}
			}
			else if (Poly->GetType() == ERoadPolygonType::SplineLoop)
			{
				auto* LoopPoly = static_cast<FProceduralPolygon_RoadLoop*>(Poly.Get());
				if (Zone->bInsideCurb || Zone->bOutsideCurb)
				{
					AddToArrangement(LoopPoly->LineVertices, true);
				}
			}
		}
	}

	// ---- Feature curb lines (from sidewalk splines) ---------------------------------------------------------
	// OPEN runs go into the SAME arrangement as the lane curbs above, so a sidewalk curb and the road-lane curb it
	// links to STITCH into one seamless mesh (the producer opens the ring at linked nodes; CanAppend gates merging
	// on profile + material + coincident endpoints). CLOSED rings (standalone islands, no link) have no free end to
	// stitch -> swept on their own after the shared sweep.
	TArray<FRoadLanePolylineCurb> ClosedFeatureCurbs;
	for (int32 LineIdx = 0; LineIdx < BaseData->Inputs.FeatureLines.Num(); ++LineIdx)
	{
		if (IsCancelled()) { ResultInfo.Result = EGeometryResultType::Cancelled; return; }

		const FRoadFeatureLine& Line = BaseData->Inputs.FeatureLines[LineIdx];
		const FRoadFeatureCurb* CF = Line.Feature.GetPtr<FRoadFeatureCurb>();
		if (!CF || Line.Vertices.Num() < 2)
		{
			continue;
		}
		URoadCurbProfile* Profile = CF->CurbProfile.Get(); // resident: the FCurbsOp ctor loaded it on the game thread
		if (!Profile)
		{
			continue;
		}

		FRoadLanePolylineCurb Poly;
		Poly.Profile = Profile;
		Poly.OverrideMaterial = CF->bOverrideMaterial ? CF->OverrideMaterial : nullptr;

		// Where the curb centerline comes from, MODE-BLIND (same policy as FMarksOp): a mesh-hugging line (Weld OR
		// Magnetize) published its EXACT arrangement chain into FeatureLineWeldedPaths -- walk it so the curb hugs the
		// mesh edges through every crossing vertex (and, for a magnetized run, coincides with the sidewalk fill's
		// boundary edge). No chain (Drape, or a weld/magnetize that failed to resolve) -> drape own vertices below.
		bool bBuiltFromVIDs = false;
		if (const TConstArrayView<int32> Chain = FeatureSweep::GetPublishedChain(*BaseData, LineIdx); !Chain.IsEmpty())
		{
			bBuiltFromVIDs = BuildCurbFromWeldedPath(*BaseData, Chain, Line, Poly.Vertices);
		}

		if (!bBuiltFromVIDs)
		{
			// Fallback (no published chain): sweep the producer's own Vertices -- for a magnetized run that failed to
			// match, those are the target sampled analytically, missing only the vertices triangulation would add. RAISE to
			// the sidewalk surface (ground + height) so endpoints COINCIDE in 3D with lane curbs (baked at surface Z
			// via MakePolyline); else the ~HeightOffset gap fails the arrangement's 1cm stitch check. CurbsHeight is
			// then the small extra above the surface, like lane curbs (identical geometry; sidewalk up = +Z).
			Poly.Vertices.SetNumZeroed(Line.Vertices.Num());
			for (int i = 0; i < Line.Vertices.Num(); ++i)
			{
				*static_cast<FRoadPosition*>(&Poly.Vertices[i]) = Line.Vertices[i];
				Poly.Vertices[i].SectionIndex = 0; // one group; FCurbsOp runs no SplitBySections
				const double H = Line.VertexHeights.IsValidIndex(i) ? Line.VertexHeights[i] : 0.0;
				Poly.Vertices[i].Location.Z += H;
				Poly.Vertices[i].CurbsHeight = 0.5;
			}
		}

		// Orientation: bFlip is the author override (no reverse = outward for the producer's CCW winding).
		if (CF->bFlip)
		{
			Algo::Reverse(Poly.Vertices);
		}

		// Clip the curb to the road: only the runs whose stations lie ON the generated surface are swept, so a curb
		// overhanging the mesh is not drawn. A ring that survives WHOLE is still closed and has no free end to
		// stitch, so it is swept on its own; anything else is an open arc and goes into the shared arrangement,
		// where it stitches with the lane curbs and its neighbours.
		FeatureSweep::ForEachOnMeshRun(*BaseData, Poly.Vertices,
			[&](TArray<FCurbRoadPosition>& Run, bool bWholeLine)
			{
				FRoadLanePolylineCurb Sub;
				Sub.Profile = Poly.Profile;
				Sub.OverrideMaterial = Poly.OverrideMaterial;
				Sub.Vertices = MoveTemp(Run);

				if (bWholeLine && Line.bClosed)
				{
					ClosedFeatureCurbs.Add(MoveTemp(Sub));
				}
				else
				{
					Arrangement.Insert(MoveTemp(Sub), 1.0);
				}
			});
	}

	MeshUtils::EnableDefaultAttributes(*ResultMesh, true, true, true, true, 1);

	OpUtils::FMaterialSlotMap MaterialSlotMap{};

	// A run whose zone ticked a curb edge but named no profile builds NOTHING, and used to do it in total
	// silence -- the flag is on, the Details look right, and no curb appears. Counted here and reported once
	// below rather than per run, since one unset profile is one zone and would otherwise warn per merged
	// polyline. It became reachable when the curb moved onto FRoadZone: a sidewalk always inherited a default
	// profile from its constructor, so the null branch could only be hit by clearing the field on purpose.
	int32 NumRunsWithoutProfile = 0;

	// The expensive pass: one swept profile per merged polyline. Checked per polyline rather than per
	// cross-section -- a single curb run is short, the number of runs is what grows with the scope.
	for (const auto& It : Arrangement.Polylines)
	{
		if (IsCancelled()) { ResultInfo.Result = EGeometryResultType::Cancelled; return; }

		if (!It.Profile)
		{
			++NumRunsWithoutProfile;
		}
		else
		{
			TObjectPtr<UMaterialInterface> Material = OverrideMaterial ? OverrideMaterial : It.Profile->DefaultMaterial;
			if (It.OverrideMaterial)
			{
				Material = It.OverrideMaterial;
			}

			const int MaterialID = MaterialSlotMap.AddMaterial(Material);

			FDynamicMesh3 DynamicMesh;
			if (!MakeCurb(It, It.Profile,  DynamicMesh, MaterialID, UV0Scale))
			{
				ResultInfo.AddWarning({ 0, LOCTEXT("CalculateResultWarning_MarkStruct", "Mark: Can't build curb mesh") });
			}

			if (DynamicMesh.VertexCount() > 0 && DynamicMesh.TriangleCount() > 0)
			{
				MeshUtils::AppendMesh(*ResultMesh, DynamicMesh);
			}

		}
	}

	if (NumRunsWithoutProfile > 0)
	{
		ResultInfo.AddWarning({ 0, FText::Format(
			LOCTEXT("CalculateResultWarning_NoCurbProfile",
				"{0} curb run(s) build nothing: a curb edge is enabled on a Road Zone that names no Curb Profile."),
			NumRunsWithoutProfile) });
	}

	// Standalone closed feature rings (no free end to stitch with the shared arrangement) -- swept on their own.
	for (const FRoadLanePolylineCurb& It : ClosedFeatureCurbs)
	{
		if (IsCancelled()) { ResultInfo.Result = EGeometryResultType::Cancelled; return; }

		if (!It.Profile)
		{
			// Feature rings come from a Sidewalk spline, whose producer already requires a resolvable profile
			// per run (GenerateFeatureLines) -- nothing reaches here without one, so no counter.
			continue;
		}
		TObjectPtr<UMaterialInterface> Material = OverrideMaterial ? OverrideMaterial : It.Profile->DefaultMaterial;
		if (It.OverrideMaterial)
		{
			Material = It.OverrideMaterial;
		}
		const int MaterialID = MaterialSlotMap.AddMaterial(Material);
		FDynamicMesh3 DynamicMesh;
		if (MakeCurb(It, It.Profile, DynamicMesh, MaterialID, UV0Scale)
			&& DynamicMesh.VertexCount() > 0 && DynamicMesh.TriangleCount() > 0)
		{
			MeshUtils::AppendMesh(*ResultMesh, DynamicMesh);
		}
	}

	// Resolve materials slot name
	ResultMaterialSlots = MaterialSlotMap.GetSlots();

	// ========================== Compute Normals ==========================
	MeshUtils::RecomputeNormals(*ResultMesh);

	ResultInfo.SetSuccess();
}



#undef LOCTEXT_NAMESPACE
