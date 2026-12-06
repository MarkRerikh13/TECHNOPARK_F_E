/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/ArrangementMatch.h"
#include "MetaRoadModule.h"
#include "MetaRoadSettings.h"
#include "Attributes/RoadLaneAttributePolygonCustomization.h"
#include "Attributes/RoadLaneAttributeSidewalkHeight.h"
#if METAROAD_PRO
#include "Attributes/RoadLaneAttributePolygon.h"
#endif
#include "MetaRoadMeshBuild/Utils/OpUtils.h"
#include "MetaRoadMeshBuild/Utils/CurveUtils.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "Algo/MaxElement.h"
#include "Algo/MinElement.h"
#include "Misc/Optional.h"
#include "MetaRoadMeshBuild/Utils/GeomUtils.h"
#include "MetaRoadMeshBuild/PolylineRecovery.h" // FindPolyline (the phase-1 PID-chain recovery)

#define LOCTEXT_NAMESPACE "FProceduralPolygon"

using namespace MetaRoad;
#include "MetaRoadMeshBuild/Polygon/RoadPolygonCommon.h"

// SOFT-border zone, else 0. (RoadLane has its own variant with a ZeroLaneIndex CenterLine guard + a soft/hard split.)
int MetaRoad::SelectSurfaceGID(const TInstancedStruct<FRoadZone>& RoadZone)
{
	if (RoadZone.GetPtr<FRoadZoneDriving>() != nullptr)
	{
		return GUIFlags::DrivingSurface;
	}
	if (RoadZone.GetPtr<FRoadZoneSidewalk>() != nullptr)
	{
		return GUIFlags::SidewalksSoft;
	}
	return 0;
}

// The zone-type MaterialPriority (project settings) with the per-zone bOverridePriority applied -- the shared integer
// part of GetMaterialPriority for the road family and Simple polygons (each then adds its own spline / object-index
// tie-breakers).
int MetaRoad::ComputeZoneProfilePriority(const TInstancedStruct<FRoadZone>& RoadZone)
{
	int ProfilePriority = 0;
	if (auto* Zone = RoadZone.GetPtr<FRoadZone>())
	{
		if (const FRoadZoneTypeDetails* Found = GetDefault<UMetaRoadSettings>()->RoadZoneTypes.Find(Zone->ZoneType.GetName()))
		{
			ProfilePriority = Found->MaterialPriority;
			if (Zone->bOverridePriority)
			{
				ProfilePriority = Zone->OverridePriority;
			}
		}
	}
	return ProfilePriority;
}

// Texture density [UV per cm] for one polygon: the per-ZONE override wins, then the per-zone-TYPE override from the
// project settings, else the road-wide DefaultUVDensity. Same two-level idiom as ComputeZoneProfilePriority above,
// with the per-zone level added on top.
//
// An unset zone falling through to the default is NOT an edge case: FProceduralPolygon_RoadLane::GetRoadZone()
// returns an EMPTY instanced struct for the ZeroLaneIndex centre-lane polygon, which is built for every section,
// and FProceduralPolygon_FeatureLine's is invalid on purpose.
double MetaRoad::ResolveUVDensity(const TInstancedStruct<FRoadZone>& RoadZone, double DefaultDensity)
{
	if (const FRoadZone* Zone = RoadZone.GetPtr<FRoadZone>())
	{
		if (Zone->bOverrideUVDensity)
		{
			return Zone->OverrideUVDensity;
		}
		return ResolveUVDensity(Zone->ZoneType, DefaultDensity);
	}
	return DefaultDensity;
}

// The lower two levels of the same rule, without the per-zone one on top.
double MetaRoad::ResolveUVDensity(const FRoadZoneType& ZoneType, double DefaultDensity)
{
	if (const FRoadZoneTypeDetails* Details = ZoneType.GetDetails())
	{
		if (Details->bOverrideUVDensity)
		{
			return Details->UVDensity;
		}
	}
	return DefaultDensity;
}

void MetaRoad::WritePlanarDensityUVLayers(FDynamicMesh3& Mesh, int TID, const FDensityUVFrame& UV,
                                          const FVector& A, const FVector& B, const FVector& C)
{
	const FVector2f UV_A = UV(A);
	const FVector2f UV_B = UV(B);
	const FVector2f UV_C = UV(C);

	for (int32 Layer = 0; Layer < 3; ++Layer)
	{
		if (auto* UVLayer = Mesh.Attributes()->GetUVLayer(Layer))
		{
			UVLayer->SetTriangle(TID, FIndex3i{
				UVLayer->AppendElement(UV_A),
				UVLayer->AppendElement(UV_B),
				UVLayer->AppendElement(UV_C)
				});
		}
	}
}


double MetaRoad::AlignedUVScale(double SplineLength, double Scale)
{
	// FMath::RoundToInt(double) returns int64, hence the explicit Max<int64>: a Max<int32> here would
	// narrow before clamping.
	return (SplineLength > UE_KINDA_SMALL_NUMBER)
		? double(FMath::Max<int64>(1, FMath::RoundToInt(SplineLength * Scale))) / SplineLength
		: Scale;
}

double MetaRoad::UVAlignmentLength(const URoadSplineEditorComponent& Spline, const UE::Geometry::FAxisAlignedBox2d& SplineBounds)
{
	// The degenerate arc length falls through to the bounds rather than being clamped: AlignedUVScale already
	// answers a too-short length by handing the scale back untouched, and a ring whose curve reports no length
	// is not a case this should invent a number for.
	if (Spline.IsClosedLoop())
	{
		const double ArcLength = Spline.SplineCurves.GetSplineLength();
		if (ArcLength > UE_KINDA_SMALL_NUMBER)
		{
			return ArcLength;
		}
	}
	return SplineBounds.Max.X - SplineBounds.Min.X;
}

double MetaRoad::UnwrapSOffsetIntoWindow(double RawS, double S0, double S1, double ArcLength)
{
	if (ArcLength <= UE_DOUBLE_SMALL_NUMBER)
	{
		return RawS;
	}

	double Best = RawS;
	double BestMiss = TNumericLimits<double>::Max();
	for (const double Candidate : { RawS, RawS + ArcLength, RawS - ArcLength })
	{
		const double Miss = FMath::Max(0.0, FMath::Max(S0 - Candidate, Candidate - S1));
		if (Miss < BestMiss)
		{
			BestMiss = Miss;
			Best = Candidate;
		}
	}
	return Best;
}


TArray<FRoadPosition> RoadPolygonUtils::MakePolyline(TConstArrayView<FArrangementVertex3d> Vertexes, const TArray<int>& VerticesIDs, const FProceduralPolygon* PolyFilter)
{
	TArray<FRoadPosition> Vertices;
	Vertices.Reserve(VerticesIDs.Num());

	for (auto VID : VerticesIDs)
	{
		auto* Info = Vertexes[VID].Infos.Find(PolyFilter);
		check(Info);

		FRoadPosition Pos = Info->Pos;
		// HeightScale is the ring hosts' cut channel (1.0 everywhere else) — applied here AND in FSidewalksOp so
		// a curb and the surface under it can never disagree about how deep the cut is.
		Pos.Location = Vertexes[VID].Vertex + Vertexes[VID].Normal * (Info->HeightOffset * Vertexes[VID].HeightScale);

		// Set normal from FRoadPosition to Quat
		auto Diff = FQuat::FindBetweenNormals(Pos.Quat.GetUpVector(), Vertexes[VID].Normal);
		Pos.Quat = Diff * Pos.Quat;

		Vertices.Add(Pos);
	}

	return Vertices;
}

void MetaRoad::GatherCentreLineRingOffsets(const URoadSplineEditorComponent& Spline, double RingLength, TArray<TArray<double>>& OutRuns)
{
	if (RingLength <= UE_DOUBLE_SMALL_NUMBER)
	{
		return;
	}

	for (const FRoadLaneSection& Section : Spline.RoadLayout.Sections)
	{
		for (const auto& [Desc, Attribute] : Section.Attributes)
		{
			if (!Attribute.IsChildOf<FRoadLaneAttributePolygonCustomizationValue>())
			{
				continue;
			}
			for (const auto& Key : Attribute.Keys)
			{
				auto* Value = Key.GetValuePtr<FRoadLaneAttributePolygonCustomizationValue>();
				if (!Value)
				{
					continue;
				}

				// Asked UNWRAPPED (period 0) so the sequence stays monotonic and the seam split below is ours to
				// make: the wrapped form is what cannot be inserted as one run.
				// Centre-line keys are SECTION-relative; the ring spans the whole spline.
				TArray<double> Raw;
				Value->GetAdditionalRingOffsets(Section.SOffset + Key.SOffset, 0.0, Raw);

				// At most three runs: the part inside the ring, and the parts that fell off either end and come
				// back at the other. Each stays monotonic, which is all the insert needs.
				TArray<double> Below, Inside, Above;
				for (double S : Raw)
				{
					if (S < 0.0)
					{
						Below.Add(S + RingLength);
					}
					else if (S > RingLength)
					{
						Above.Add(S - RingLength);
					}
					else
					{
						Inside.Add(S);
					}
				}

				for (TArray<double>* Run : { &Inside, &Below, &Above })
				{
					if (Run->Num() >= 2)
					{
						OutRuns.Add(MoveTemp(*Run));
					}
				}
			}
		}
	}
}

void MetaRoad::InsertCentreLineRingCuts(const URoadSplineEditorComponent& Spline, int SectionIndex, double S0, double S1,
	const TArray<TArray<double>>& Runs, TArray<FRoadPosition>& InOutPoints)
{
	for (const TArray<double>& Run : Runs)
	{
		TArray<FRoadPosition> Points;
		Points.Reserve(Run.Num());
		for (double S : Run)
		{
			if (S < S0 || S > S1)
			{
				continue; // outside this caller's range -- a lane samples one section, the ring the whole spline
			}
			Points.Add(Spline.GetRoadPosition(SectionIndex, MetaRoad::ZeroLaneIndex, 0.0, S, ESplineCoordinateSpace::World));
		}

		// A run clipped down to a single point would make InsertPolyline APPEND rather than replace, leaving a
		// stray vertex mid-polyline for NormalizePolyline to sort in. Nothing is lost by dropping it: one sample
		// of a cut profile shapes nothing.
		if (Points.Num() >= 2)
		{
			GeomUtils::InsertPolyline(InOutPoints, Points);
		}
	}
}

#undef LOCTEXT_NAMESPACE
