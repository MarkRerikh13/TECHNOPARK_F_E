/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadJointWalk.h"

#include "MetaRoadActor.h"
#include "MetaRoadModule.h"
#include "Components/RoadSplineComponent.h"
#include "Attributes/RoadLaneAttributeCrossSection.h"      // the external-end cross-section snapshot
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h"       // a connected road's own settings, game thread
#include "MetaRoadMeshBuild/Polygon/RoadPolygonCommon.h"   // AlignedUVScale -- the same rule SetUVLayers applies
#include "MetaRoadMeshBuild/Refine/RoadDensityParams.h"    // FromSettings -- how the NEIGHBOUR resolves its own H
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "MetaRoadMeshBuild/ToolPropertySets.h"
#include "RoadSnapshot.h" // CheckSeamInputs -- the cascade's gate

using namespace MetaRoad;

namespace
{
	/**
	 * The triangulation settings ONE road builds with, resolved the way that road's own build resolves them.
	 *
	 * THE CDO IS THE FALLBACK, NOT A LITERAL, and that is the same rule FillParamsFromBuildSettings follows:
	 * it resolves through ResolveSet<T>, which returns GetDefault<T>() when the actor carries no settings
	 * holder. Hard-coding the numbers instead would agree with it only in a project that never touched those
	 * defaults, and disagree silently everywhere else.
	 *
	 * bCreateIfMissing = false -- a build must never author settings onto somebody else's actor, and this is
	 * called on the NEIGHBOUR more often than on ourselves.
	 *
	 * ONE COPY. It was written three times in this file before, once without the CDO fallback, and the
	 * comment above each copy asserted that they must not drift.
	 */
	const UTriangulateRoadToolProperties* ResolveRoadProps(const AActor* Owner)
	{
		if (AMetaRoad* Actor = Cast<AMetaRoad>(const_cast<AActor*>(Owner)))
		{
			if (UMetaRoadBuildSettings* Settings = UMetaRoadBuildSettings::GetForActor(Actor, /*bCreateIfMissing*/ false))
			{
				if (const UTriangulateRoadToolProperties* Found = Settings->Find<UTriangulateRoadToolProperties>())
				{
					return Found;
				}
			}
		}
		return GetDefault<UTriangulateRoadToolProperties>();
	}

	const UTriangulateRoadToolProperties* ResolveRoadProps(const URoadSplineComponent& Spline)
	{
		return ResolveRoadProps(Spline.GetOwner());
	}

	/**
	 * The station a road connection sits at on ITS OWN spline. One rule, two readers (the seam participants
	 * and the V-origin feeder search), and it used to be spelled out at both.
	 */
	double StationOfFarEnd(const URoadConnection& Road, const URoadSplineComponent& Owner)
	{
		return Road.IsSuccessorConnection() ? Owner.GetSplineLength() : 0.0;
	}
	/** How many roads back a chain is followed before the walk gives up. A texture that has run this far is
	 *  no longer recognisably the same texture; the cap is what makes a malformed graph cheap rather than
	 *  fatal. */
	constexpr int32 MaxVOriginChainDepth = 64;

	/** A lane endpoint counts as being at a road's START within this many centimetres. */
	constexpr double VOriginStartTolerance = 1.0;

	/** Two feeder candidates count as EQUALLY collinear within this much of a dot product -- about a
	 *  thousandth of a degree at the angles that matter, and far above the noise a symmetric fork produces. */
	constexpr double VOriginCollinearityEpsilon = 1.0e-9;

	/** Along-the-road UV rate of ONE road, per layer, computed the way that road's OWN build will. */
	struct FRoadUVRates
	{
		double V[3] = { 0.0, 0.0, 0.0 };
	};

	FRoadUVRates GetRoadUVRates(const URoadSplineComponent& Spline)
	{
		// THE CDO IS THE FALLBACK, NOT A LITERAL, and that is the same rule the build itself follows:
		// FillParamsFromBuildSettings resolves through ResolveSet<T>, which returns GetDefault<T>() when the
		// actor has no holder. Hard-coding 0.0025 / 0.001 / 0.003 here would agree with it only in a project
		// that never touched those defaults -- and disagree silently everywhere else, which would show up as a
		// texture that jumps at a joint by a fraction nobody can trace to a setting.
		const UTriangulateRoadToolProperties* Props = ResolveRoadProps(Spline);

		const double Scale0 = Props->UV0Scale;
		const double Scale1 = Props->UV1Scale;
		const double Density = Props->DefaultUVDensity;

		// THE LENGTH IS THE SPLINE'S ARC LENGTH, where the build uses the lane polygon's own S bounds. They
		// agree for a lane that spans its road, which is the ordinary case; where they do not (a lane clipped
		// by an overlap) the residual is a fraction of a percent of the rate, i.e. a fraction of a tile over
		// a whole road. Reaching the polygon bounds from here would mean running the arrangement first, which
		// is the "A waits for B" this whole design refuses.
		const double Length = Spline.GetSplineLength();
		const bool bRing = Spline.IsClosedLoop();

		FRoadUVRates Out;
		Out.V[0] = MetaRoad::AlignedUVScale(Length, Scale0);
		Out.V[1] = MetaRoad::AlignedUVScale(Length, Scale1);
		// UV2 follows the rule already written at its own call site: tile snapping only buys a seamless wrap
		// on a CLOSED spline, so on an open one it is not applied.
		Out.V[2] = bRing ? MetaRoad::AlignedUVScale(Length, Density) : Density;
		return Out;
	}

	/**
	 * The surface density ONE road builds at, resolved the way that road's own build resolves it.
	 *
	 * Exists for one comparison: the seam mechanism carries a frame and a texture origin but derives NO
	 * positions -- the two scopes are expected to land their contour vertices in the same places because they
	 * subdivide the same authored edge. MetaRoad::BoundaryConditioner subdivides it to each actor's OWN
	 * target, so two actors with different Triangle Size produce different vertex sets on the shared edge.
	 *
	 * Measured (MetaRoad.Seam, 100 vs 37): rows of 9 and 21 vertices. On a FLAT cross section that is
	 * harmless -- both polylines describe the same straight edge, gap and step 0.000000 cm. Bend the row with
	 * anything (surface noise, a gutter, ground snap, crossfall) and the coarse side chords the curve
	 * differently: 0.218827 cm of height disagreement at a 10 cm noise amplitude. That is the whole cost, and
	 * it is a setting the user can see, so it is a warning rather than a silent correction.
	 *
	 * SIX FIELDS, NOT TWO, and the four that were missing are the ones that failed SILENTLY. Comparing only
	 * Mode and TriangleSize left bEdgeDensity, EdgeTriangleSize, EdgeSizeBlendDistance and VertexSnapTolerance
	 * unwatched -- every one of them changes how BoundaryConditioner subdivides the shared edge, so a graded
	 * neighbour produced exactly the same torn row as a coarse one with nothing said. The first two feed
	 * FRoadDensityParams's grading (RoadDensityParams.cpp), the third its slope, and the fourth the MergeTol
	 * that decides whether a computed split point is placed or skipped (RoadBoundaryConditioner.cpp).
	 *
	 * bLaneCutsAreEdges is deliberately NOT here: it reclassifies mid-road lane cuts, not the end cap two
	 * scopes share, so it cannot move the row this comparison is about.
	 *
	 * THE SECOND READER of these same six settings is BuildParamsFromSettings.cpp, which copies them into
	 * FRoadTriangulationParams under DIFFERENT names (TriangleSize -> TargetEdgeLength, EdgeSizeBlendDistance
	 * -> EdgeDensityFalloff, VertexSnapTolerance -> VertexSnapTol). That rename is deliberate and recorded
	 * there, so the two readers stay separate; the cost is that a seventh input to the subdivision has to be
	 * added in both places, and forgetting this one fails silently.
	 */
	struct FRoadSurfaceDensity
	{
		ESurfaceDensityMode Mode = ESurfaceDensityMode::None;
		double TriangleSize = 0.0;
		bool bEdgeDensity = false;
		double EdgeTriangleSize = 0.0;
		double EdgeSizeBlendDistance = 0.0;
		double VertexSnapTolerance = 0.0;

		/**
		 * Would these two scopes subdivide one shared edge the same way?
		 *
		 * ONE predicate, because the warning and (once it exists) the harmonising channel must never disagree
		 * about what "different" means -- a channel that stays silent where the warning fires, or the reverse,
		 * is worse than either alone. Tolerances mirror the settings' own precision: Triangle Size and the two
		 * grading lengths are centimetres the user types, the snap tolerance is clamped at 0.001 cm.
		 */
		bool SubdividesLike(const FRoadSurfaceDensity& Other) const
		{
			if (Mode != Other.Mode)
			{
				return false;
			}
			if (Mode == ESurfaceDensityMode::None)
			{
				return true; // neither side conditions anything; nothing to disagree about
			}
			if (!FMath::IsNearlyEqual(TriangleSize, Other.TriangleSize, 0.01)
				|| !FMath::IsNearlyEqual(VertexSnapTolerance, Other.VertexSnapTolerance, 1.0e-4)
				|| bEdgeDensity != Other.bEdgeDensity)
			{
				return false;
			}
			// The grading numbers only exist when grading is on -- comparing them otherwise would report a
			// difference the build cannot act on.
			return !bEdgeDensity
				|| (FMath::IsNearlyEqual(EdgeTriangleSize, Other.EdgeTriangleSize, 0.01)
					&& FMath::IsNearlyEqual(EdgeSizeBlendDistance, Other.EdgeSizeBlendDistance, 0.01));
		}
	};

	FRoadSurfaceDensity GetRoadSurfaceDensity(const URoadSplineComponent& Spline)
	{
		const UTriangulateRoadToolProperties* Props = ResolveRoadProps(Spline);
		return { Props->SurfaceDensityMode, Props->TriangleSize, Props->bEdgeDensity,
		         Props->EdgeTriangleSize, Props->EdgeSizeBlendDistance, Props->VertexSnapTolerance };
	}

	/**
	 * The finest max edge length one road would hand the boundary conditioner, in the conditioner's own units.
	 * 0 when that road conditions nothing at all.
	 *
	 * THROUGH FRoadDensityParams::FromSettings, not by re-deriving the arithmetic here. That function is where
	 * the mode, the Aligned factor, the 10 cm floor and the grading ramp are combined, and it is what the
	 * neighbour's OWN build calls -- so asking it is the only way to be sure this answers what that build will
	 * actually do. Re-implementing the formula would be a second dial that can drift from the first, which is
	 * the failure FRoadDensityParams exists to prevent (see its header).
	 */
	double ResolveConditionerFinestH(const URoadSplineComponent& Spline)
	{
		const UTriangulateRoadToolProperties* Props = ResolveRoadProps(Spline);

		FRoadTriangulationParams Tri;
		Tri.SurfaceDensityMode = Props->SurfaceDensityMode;
		Tri.TargetEdgeLength = Props->TriangleSize;
		Tri.bEdgeDensity = Props->bEdgeDensity;
		Tri.EdgeTargetEdgeLength = Props->EdgeTriangleSize;
		Tri.EdgeDensityFalloff = Props->EdgeSizeBlendDistance;
		Tri.bLaneCutsAreEdges = Props->bLaneCutsAreEdges;

		return FRoadDensityParams::FromSettings(Tri).ConditionerFinestH();
	}

	/** True when this endpoint NAMES a lane connection that is simply not loaded -- World Partition, a
	 *  neighbouring cell still on disk. Distinct from "free", and the only case that degrades silently. */
	bool IsUnloadedLink(const URoadConnection* Connection)
	{
		return Connection && !Connection->OuterLaneConnection.IsNull() && !Connection->OuterLaneConnection.IsValid();
	}

	/**
	 * Which road feeds this one's V origin, and at which station on it -- the road connected at THIS road's
	 * START.
	 *
	 * BOTH DIRECTIONS OF THE LINK, for the same reason the seam frames need both: a road connection names a
	 * lane connection and never the reverse, so a road that only holds the LANE side of a junction has both
	 * its own road endpoints free.
	 *
	 * At a branch the most COLLINEAR candidate wins -- the road that visually continues through the junction,
	 * which is the one a driver and a texture both read as "the same road". Ties are broken on the path name
	 * so the answer cannot depend on set iteration order.
	 */
	const URoadSplineComponent* FindVOriginFeeder(const URoadSplineComponent& Spline, double& OutFeederS, bool& bOutUnloaded)
	{
		// LAZY, because this runs for every spline of every road each time the level's out-of-date query
		// recomputes a digest, and most splines have no feeder at all -- evaluating the curve up front spent a
		// spline evaluation to answer a question nobody asked.
		//
		// WHAT WAS ACTUALLY MEASURED, since the obvious claim would be wrong: on the plugin's own maps it
		// takes a plain road from 1.4 to 1.0 us and leaves a multi-spline JUNCTION actor unchanged -- 24.3
		// before, and 31.8 then 24.1 on two runs of the same build afterwards, i.e. that spread is run noise
		// and not this change. The junction's splines do have candidates, so there is nothing there to skip.
		// Kept for the plain-road case, which is most of a level, and not for the junction.
		TOptional<FVector> MyForward;
		auto GetMyForward = [&Spline, &MyForward]() -> const FVector&
		{
			if (!MyForward.IsSet())
			{
				MyForward = Spline.GetRoadPosition(0.0, 0.0, ESplineCoordinateSpace::World).Quat.GetForwardVector();
			}
			return MyForward.GetValue();
		};

		const URoadSplineComponent* Best = nullptr;
		double BestS = 0.0;
		double BestScore = -TNumericLimits<double>::Max();
		FString BestName;

		auto Consider = [&](const URoadSplineComponent* Candidate, double CandidateS)
		{
			if (!Candidate || Candidate == &Spline)
			{
				return;
			}
			const FVector Forward =
				Candidate->GetRoadPosition(CandidateS, 0.0, ESplineCoordinateSpace::World).Quat.GetForwardVector();
			const double Score = FVector::DotProduct(GetMyForward(), Forward);
			const FString Name = Candidate->GetPathName();
			// NEAR-equality, not exact. A symmetric fork produces two dot products that agree to about a ulp
			// and never bit-for-bit, so `Score == BestScore` would hand the decision to floating-point noise
			// and the path-name tie-break this comment promises would never run.
			if (Score > BestScore + VOriginCollinearityEpsilon
				|| (Score > BestScore - VOriginCollinearityEpsilon && Name < BestName))
			{
				Best = Candidate;
				BestS = CandidateS;
				BestScore = Score;
				BestName = Name;
			}
		};

		// Our own start endpoint names a lane on the far road.
		const URoadConnection* Pred = Spline.GetPredecessorConnection();
		bOutUnloaded = bOutUnloaded || IsUnloadedLink(Pred);
		if (Pred && Pred->IsConnected())
		{
			if (const ULaneConnection* Lane = Pred->GetOuterConnection())
			{
				if (Lane->IsConnectionValid())
				{
					Consider(Lane->GetOwnedRoadSpline(), Lane->EvalSOffset());
				}
			}
		}

		// Or a far road names one of OUR lane endpoints, and that endpoint is at our start.
		for (const FRoadLaneSection& Section : Spline.GetRoadLayout().Sections)
		{
			auto ConsiderOurLane = [&](const ULaneConnection* Lane)
			{
				if (!Lane || Lane->OuterRoadConnections.IsEmpty() || !Lane->IsConnectionValid())
				{
					return;
				}
				if (FMath::Abs(Lane->EvalSOffset()) > VOriginStartTolerance)
				{
					return; // a joint further along this road does not feed its ORIGIN
				}
				for (const TWeakObjectPtr<URoadConnection>& Weak : Lane->OuterRoadConnections)
				{
					const URoadConnection* Road = Weak.Get();
					const URoadSplineComponent* Owner = Road ? Road->GetOwnedRoadSpline() : nullptr;
					if (Owner)
					{
						Consider(Owner, StationOfFarEnd(*Road, *Owner));
					}
				}
			};
			for (const FRoadLane& Lane : Section.Left)
			{
				ConsiderOurLane(Lane.PredecessorConnection);
				ConsiderOurLane(Lane.SuccessorConnection);
			}
			for (const FRoadLane& Lane : Section.Right)
			{
				ConsiderOurLane(Lane.PredecessorConnection);
				ConsiderOurLane(Lane.SuccessorConnection);
			}
		}

		OutFeederS = BestS;
		return Best;
	}

	/**
	 * The V a road already carries at one of its stations, per layer -- the sum of every road behind it.
	 *
	 * A RING OF CONNECTED ROADS IS CUT ARBITRARILY, and cannot not be: the visited set stops the walk, so each
	 * road in the ring measures its origin from a different place and one joint in the ring keeps its break.
	 * That is the same seam a single closed spline has and the same one AlignedUVScale exists to close on it;
	 * closing it around a MULTI-road ring would mean solving for a rate they all share, which is a different
	 * feature.
	 */
	void EvalChainV(const URoadSplineComponent& Solving, const URoadSplineComponent& Start, double StartS,
		double OutV[3], bool& bOutUnloaded)
	{
		OutV[0] = OutV[1] = OutV[2] = 0.0;

		TSet<const URoadSplineComponent*> Visited;
		// THE ROAD BEING SOLVED IS ALREADY VISITED, and seeding only the feeder was a bug: on a ring
		// A -> B -> A the walk from B reaches A again, A is not in the set, and A's own station is summed into
		// A's own origin -- a number no one can reproduce by hand and that changes with the ring's length.
		// A ring still keeps one break; it simply keeps a HONEST one, at the cut the walk makes.
		Visited.Add(&Solving);

		const URoadSplineComponent* Cur = &Start;
		double CurS = StartS;

		for (int32 Depth = 0; Depth < MaxVOriginChainDepth && Cur != nullptr; ++Depth)
		{
			bool bAlready = false;
			Visited.Add(Cur, &bAlready);
			if (bAlready)
			{
				break;
			}
			const FRoadUVRates Rates = GetRoadUVRates(*Cur);
			for (int32 Layer = 0; Layer < 3; ++Layer)
			{
				OutV[Layer] += CurS * Rates.V[Layer];
			}
			double FeederS = 0.0;
			Cur = FindVOriginFeeder(*Cur, FeederS, bOutUnloaded);
			CurS = FeederS;

			// THE CAP IS NOT A SILENT ONE. A chain longer than this keeps one joint torn, and with no line in
			// the log the only symptom is a texture that jumps somewhere in the middle of a long road with
			// nothing to point at. Warning rather than Log: reaching 64 is not a normal state.
			if (Depth + 1 == MaxVOriginChainDepth && Cur != nullptr)
			{
				UE_LOG(LogMetaRoad, Warning,
					TEXT("MetaRoad build: the texture-origin walk hit its %d-road limit on '%s' and stopped; the ")
					TEXT("joint at the far end of that chain keeps its texture break."),
					MaxVOriginChainDepth, *Solving.GetName());
			}
		}

		// Reduced mod one tile: only the fraction is visible, and an unbounded integer would spend float
		// precision on a number no material reads.
		for (int32 Layer = 0; Layer < 3; ++Layer)
		{
			OutV[Layer] -= FMath::FloorToDouble(OutV[Layer]);
		}
	}
}

void MetaRoad::GatherCrossScopeInputs(
	const AMetaRoad& Actor,
	const TArray<const URoadSplineComponent*>& ScopeSplines,
	const FRoadCrossScopeNoise& Noise,
	FRoadBuildInputs& Out,
	bool& bOutNeighbourNotLoaded)
{
	// ===== Cross-section profiles of roads connected from OUTSIDE this scope =====
	// This gather runs on the GAME THREAD (TBackgroundModelingComputeSource::StartNewCompute calls
	// MakeNewOperator() before StartBackgroundTask), which is the only reason this is possible at all: the
	// clones above carry NO connections. CloneFrom does not copy Pred/SuccessorConnection, FRoadLaneSection's
	// copy ctor nulls every lane connection, and bDontCreateLaneConnections stops UpdateLayout from making new
	// ones -- so IsConnected() on a clone is always false and the link has to be read from the live component
	// here, while it still exists.
	//
	// Only ends leaving the scope are recorded: a connection to a spline inside the same scope already shares
	// its vertices, so its profile resolves through the ordinary contour attribution.
	//
	// ONE FLAG FOR THE WHOLE GATHER, and ONE warning at the end of it. Under World Partition a neighbouring
	// road can be named and not loaded, and then neither the seam frame nor the V origin can be derived -- the
	// joint degrades to what it was before either existed. That is a legitimate state, not an error, so it
	// must not shout once per vertex or once per joint; a road network has thousands of both.

	for (int32 SplineIndex = 0; SplineIndex < ScopeSplines.Num(); ++SplineIndex)
	{
		const URoadSplineComponent* Spline = ScopeSplines[SplineIndex];
		auto SnapshotEnd = [&](const URoadConnection* Connection, bool bAtStart)
		{
			if (!Connection || !Connection->IsConnected())
			{
				return;
			}
			const ULaneConnection* Outer = Connection->GetOuterConnection();
			const URoadSplineComponent* Far = Outer ? Outer->GetOwnedRoadSpline() : nullptr;
			if (!Far || ScopeSplines.Contains(Far))
			{
				return; // unresolved, or inside this scope -- nothing to hand over
			}

			// The far road's profile at the joint: its own end nearest to us. Which end that is does not matter
			// for the value as long as the attribute is constant there, and taking the connected section is the
			// closest thing to "at the joint" we can name without projecting geometry.
			const FRoadLayout& FarLayout = Far->GetRoadLayout();
			const int32 FarSectionIndex = FMath::Clamp(Outer->GetSectionIndex(), 0, FarLayout.Sections.Num() - 1);
			if (!FarLayout.Sections.IsValidIndex(FarSectionIndex))
			{
				return;
			}
			for (const TPair<TSoftClassPtr<URoadLaneAttributeDescriptor>, FRoadLaneAttribute>& It : FarLayout.Sections[FarSectionIndex].Attributes)
			{
				if (It.Value.IsChildOf<FRoadLaneAttributeCrossSectionValue>())
				{
					// Explicitly Depth = 0 -- see MakeEdgeProfileOff: the "no profile" sentinel must not inherit
					// FRoadEdgeProfileParams::Depth's authoring default.
					static const FRoadLaneAttributeCrossSectionValue Off = MakeEdgeProfileOff();
					FRoadExternalEdgeProfile Entry;
					Entry.SplineIndex = SplineIndex;
					Entry.bAtStart = bAtStart;
					Entry.Params = It.Value.Evaluate(bAtStart ? 0.0 : Far->GetSplineLength(), Off).Profile;
					Out.ExternalEdgeProfiles.Add(Entry);
					break;
				}
			}
		};
		SnapshotEnd(Spline->GetPredecessorConnection(), /*bAtStart*/ true);
		SnapshotEnd(Spline->GetSuccessorConnection(), /*bAtStart*/ false);

		// ===== The surface frame every road meeting at a joint agrees on =====
		// See FRoadExternalSeamFrame for what this buys and why it is one unit vector rather than a welded
		// vertex chain: measured, the contours already coincide to 0.000000 cm and only the SHADING breaks.
		//
		// ONE sampling function for every road, called with each one's own station -- so the set this scope
		// reduces is bit-identical to the set the road on the other side reduces. Anything derived from a
		// single side (its mesh normal, its triangle fan) is the mistake FSplineMeshKnot exists to record.
		auto SampleRoadUp = [](const URoadSplineComponent& S, double SOffset)
		{
			return S.GetRoadPosition(SOffset, 0.0, ESplineCoordinateSpace::World).Quat.GetUpVector();
		};

		// ONE BUCKET PER STATION, because one row of vertices can only carry one normal. Two DIFFERENT lane
		// connections can land on the same station of this spline (a fork, a lane splitting off where another
		// road already joins), and the apply pass keys by (spline, station) -- so writing a frame per joint
		// let the last one silently overwrite the whole row.
		//
		// MERGED ONLY ON COLLISION, and that scoping is the point. A bucket fed by ONE joint is reduced from
		// exactly the participants that joint has, in the same sorted-then-summed order as before, so an
		// ordinary joint keeps its bit-for-bit agreement with the far side. Merging unconditionally would
		// have broken precisely the case that works.
		//
		// Merging is not spatial welding: every participant still arrives through an authored
		// ULaneConnection. What the merge admits is that two authored junctions sharing one vertex row cannot
		// have two answers -- and averaging every road that meets on that row is the closest thing to what a
		// single scope would have produced from the incident triangles.
		struct FSeamStationAccum
		{
			double SOffset = 0.0;
			TArray<TPair<const URoadSplineComponent*, double>> Participants; // (road, its own station)
			int32 NumJoints = 0;
			bool bLeavesScope = false;
			bool bIncomplete = false;
		};
		TArray<FSeamStationAccum> Stations;

		// Resolved once per spline rather than per participant: it is a property of THIS actor, and the
		// comparison below runs inside a loop.
		const FRoadSurfaceDensity OurDensity = GetRoadSurfaceDensity(*Spline);

		auto AddSeamJoint = [&](const ULaneConnection* Joint, double NearS)
		{
			if (!Joint)
			{
				return;
			}

			// A participant this scope cannot see makes the reduction WRONG, not merely absent: the far side
			// enumerates the missing road and normalises a different sum, so the two disagree while both
			// believe they agreed. Worse than the joint being skipped entirely, and it must reach the warning.
			int32 NumDroppedParticipants = 0;

			// Every road that meets here: the lane endpoint's own owner, plus every road connection naming it.
			// Reachable identically from either end of any one link, which is what makes the two scopes
			// enumerate the same set.
			TArray<TPair<const URoadSplineComponent*, double>> Participants;
			bool bLeavesScope = false;
			if (const URoadSplineComponent* Owner = Joint->GetOwnedRoadSpline())
			{
				if (Joint->IsConnectionValid())
				{
					// EvalSOffset, not "0 or the length": a lane endpoint sits at its SECTION boundary, which
					// is mid-spline for every lane but the first and last, and it accounts for reversed lanes.
					Participants.Emplace(Owner, Joint->EvalSOffset());
					bLeavesScope |= !ScopeSplines.Contains(Owner);
				}
				else
				{
					++NumDroppedParticipants;
				}
			}
			else
			{
				++NumDroppedParticipants;
			}
			for (const TWeakObjectPtr<URoadConnection>& Weak : Joint->OuterRoadConnections)
			{
				const URoadConnection* Road = Weak.Get();
				const URoadSplineComponent* Owner = Road ? Road->GetOwnedRoadSpline() : nullptr;
				if (!Owner)
				{
					++NumDroppedParticipants;
					continue;
				}
				Participants.Emplace(Owner, StationOfFarEnd(*Road, *Owner));
				bLeavesScope |= !ScopeSplines.Contains(Owner);
			}

			// A neighbour that subdivides the shared edge differently -- see FRoadSurfaceDensity. Checked from
			// the participant list because that is the one place both directions of the link are already
			// resolved; the noise-field check next door sees only our own two road endpoints and therefore
			// misses every road that holds the LANE side of a junction.
			for (const TPair<const URoadSplineComponent*, double>& It : Participants)
			{
				if (ScopeSplines.Contains(It.Key))
				{
					continue; // inside this scope -- one arrangement, one subdivision, nothing to disagree about
				}

				// ===== Does this neighbour use a DIFFERENT surface-noise field? =====
				// The noise is continuous across actors only because every road samples ONE world field, so a
				// per-road override is the single way to reintroduce a crack -- and it is invisible from the
				// road that carries it: the step appears on the NEIGHBOUR.
				//
				// ON THE PARTICIPANT LIST, which is a correction. This used to walk only our own two road
				// endpoints, so it saw nothing on the road holding the LANE side of a junction -- i.e. on the
				// receiving road at every junction, which is exactly where the crack shows.
				//
				// Only the FIELD is compared. A different AMPLITUDE is ordinary authoring (asphalt running into
				// a dirt track) and its step is the one the author asked for; a neighbour with the noise
				// switched off says the same thing. Both stay silent.
				if (Noise.bEnabled)
				{
					const UTriangulateRoadToolProperties* FarProps = ResolveRoadProps(It.Key->GetOwner());
					if (FarProps->bSurfaceNoise && FarProps->GetEffectiveSurfaceNoiseField() != Noise.Field)
					{
						if (const AActor* FarActor = It.Key->GetOwner())
						{
							Out.SurfaceNoiseFieldMismatches.AddUnique(FarActor->GetActorNameOrLabel());
						}
					}
				}

				const FRoadSurfaceDensity Theirs = GetRoadSurfaceDensity(*It.Key);
				if (!Theirs.SubdividesLike(OurDensity))
				{
					if (const AActor* FarActor = It.Key->GetOwner())
					{
						Out.SurfaceDensityMismatches.AddUnique(FarActor->GetActorNameOrLabel());
					}
				}
			}

			// A joint wholly inside this scope needs nothing: the arrangement already gave those roads one
			// shared vertex, so their normals were never two numbers to begin with.
			if (!bLeavesScope || Participants.Num() < 2)
			{
				return;
			}

			// Accumulate into this station's bucket; the reduction happens once, after every joint of this
			// spline has been seen.
			FSeamStationAccum* Accum = Stations.FindByPredicate([NearS](const FSeamStationAccum& It)
			{
				// The same tolerance the apply pass matches vertices with -- two joints closer than that
				// affect the SAME row, which is exactly when they must be merged.
				return FMath::Abs(It.SOffset - NearS) <= SeamStationTolerance;
			});
			if (!Accum)
			{
				Accum = &Stations.AddDefaulted_GetRef();
				Accum->SOffset = NearS;
			}
			++Accum->NumJoints;
			Accum->bLeavesScope = true;
			// AN INCOMPLETE SET POISONS THE WHOLE STATION, not just its own joint. Two ups still clear the
			// gate above, so a three-road joint with one participant unresolved would reduce to a DIFFERENT
			// vector on each side -- and both sides would apply it believing they had agreed, which is
			// strictly worse than the seam this feature exists to close. Skipping degrades to the old
			// behaviour, which is a state the user can recognise; a confident wrong answer is not.
			Accum->bIncomplete = Accum->bIncomplete || (NumDroppedParticipants > 0);
			Accum->Participants.Append(Participants);
		};

		// The reduction, run once per station after every joint of this spline has been accumulated.
		auto FlushSeamStations = [&]()
		{
			for (FSeamStationAccum& Station : Stations)
			{
				if (Station.bIncomplete)
				{
					bOutNeighbourNotLoaded = true;
					continue;
				}

				// DEDUPED BY (road, its own station), and only that pair. A road that genuinely meets this
				// place with BOTH its ends -- a tight loop -- contributes two different frames and both
				// belong; the same road reached twice through two merged joints is one road and must be
				// counted once, or the average tilts toward whoever happens to be named more often.
				TArray<TPair<const URoadSplineComponent*, double>> Unique;
				for (const TPair<const URoadSplineComponent*, double>& It : Station.Participants)
				{
					const bool bSeen = Unique.ContainsByPredicate(
						[&It](const TPair<const URoadSplineComponent*, double>& Other)
						{
							return Other.Key == It.Key && FMath::Abs(Other.Value - It.Value) <= SeamStationTolerance;
						});
					if (!bSeen)
					{
						Unique.Add(It);
					}
				}
				if (Unique.Num() < 2)
				{
					continue;
				}

				TArray<FVector> Ups;
				Ups.Reserve(Unique.Num());
				for (const TPair<const URoadSplineComponent*, double>& It : Unique)
				{
					Ups.Add(SampleRoadUp(*It.Key, It.Value));
				}

				// SORTED, then summed -- see FRoadExternalSeamFrame. The set arrives from a TSet whose order
				// nothing pins, and FP addition is not associative.
				Ups.Sort([](const FVector& A, const FVector& B)
				{
					if (A.X != B.X) { return A.X < B.X; }
					if (A.Y != B.Y) { return A.Y < B.Y; }
					return A.Z < B.Z;
				});
				FVector Sum = FVector::ZeroVector;
				for (const FVector& Up : Ups)
				{
					Sum += Up;
				}
				const FVector Shared = Sum.GetSafeNormal();
				if (Shared.IsNearlyZero())
				{
					continue; // opposed frames cancel -- meaningless to average, same guard as the ring weld
				}

				if (Station.NumJoints > 1)
				{
					// Worth saying out loud: the row now carries an answer neither junction owns alone, and
					// the far side merges only what IT can see at ITS station, so a fork is the one shape
					// where the two sides can still differ. Log rather than warn -- the alternative (refusing
					// both) leaves a break that is certainly visible, and this one may not be.
					UE_LOG(LogMetaRoad, Log,
						TEXT("MetaRoad build: %d separate joints share station %.1f on spline %d; their %d road(s) ")
						TEXT("were merged into one seam frame, because one vertex row cannot carry two."),
						Station.NumJoints, Station.SOffset, SplineIndex, Unique.Num());
				}

				FRoadExternalSeamFrame Frame;
				Frame.SplineIndex = SplineIndex;
				Frame.SOffset = Station.SOffset;
				Frame.SharedUp = Shared;
				Out.ExternalSeamFrames.Add(Frame);

				// ===== The agreed subdivision of the cap the participants share =====
				// Same station, same participant list, same refusal rules -- see FRoadExternalSeamDensity. Only
				// the reduction differs, and it differs in a way that removes work: Min over doubles is exact and
				// order-independent, so unlike the frame above this needs no sort.
				{
					double Finest = TNumericLimits<double>::Max();
					double Coarsest = 0.0;
					bool bAnyInactive = false;
					for (const TPair<const URoadSplineComponent*, double>& It : Unique)
					{
						const double TheirH = ResolveConditionerFinestH(*It.Key);
						if (TheirH <= 0.0)
						{
							// Surface Density Mode = None: that road's conditioner never runs, so its cap stays a
							// single edge and no agreed length can bring the two rows together. Refuse the whole
							// station rather than harmonise the others and call the seam closed.
							bAnyInactive = true;
							break;
						}
						Finest = FMath::Min(Finest, TheirH);
						Coarsest = FMath::Max(Coarsest, TheirH);
					}

					// EMITTED ONLY WHERE THEY ACTUALLY DISAGREE. With no record the conditioner takes exactly the
					// branch it took before this channel existed, which is what keeps every already-consistent
					// level byte-identical -- by construction rather than by measurement. The threshold is finer
					// than the digest's own quantisation of SharedH, so a difference small enough to skip here can
					// never be one large enough to move the digest.
					if (!bAnyInactive && Coarsest - Finest > 1.0e-6)
					{
						FRoadExternalSeamDensity Density;
						Density.SplineIndex = SplineIndex;
						Density.SOffset = Station.SOffset;
						Density.SharedH = Finest;
						Density.bAtSplineEnd =
							FMath::Abs(Station.SOffset) <= SeamStationTolerance
							|| FMath::Abs(Station.SOffset - Spline->GetSplineLength()) <= SeamStationTolerance;
						Out.ExternalSeamDensities.Add(Density);
					}
				}
			}
			Stations.Reset();
		};

		// ===== Where this spline's texture starts along V =====
		// See FRoadSplineUVOrigin. Only stored when it is actually non-zero, so a road that heads its own
		// chain keeps the output it had before this channel existed.
		{
			double FeederS = 0.0;
			const URoadSplineComponent* Feeder = FindVOriginFeeder(*Spline, FeederS, bOutNeighbourNotLoaded);
			if (Feeder)
			{
				FRoadSplineUVOrigin Origin;
				Origin.SplineIndex = SplineIndex;
				EvalChainV(*Spline, *Feeder, FeederS, Origin.VOrigin, bOutNeighbourNotLoaded);
				if (Origin.VOrigin[0] != 0.0 || Origin.VOrigin[1] != 0.0 || Origin.VOrigin[2] != 0.0)
				{
					Out.SplineUVOrigins.Add(Origin);
				}
			}
		}

		// Reached from OUR road endpoint. IsConnected() is false for an endpoint that NAMES a lane connection
		// on a package that is not loaded, so the unloaded case has to be asked separately -- otherwise it is
		// indistinguishable from a free end and the joint disappears with nothing said.
		auto SeamFromOurEnd = [&](const URoadConnection* Connection, double NearS)
		{
			if (!Connection)
			{
				return;
			}
			if (Connection->IsConnected())
			{
				AddSeamJoint(Connection->GetOuterConnection(), NearS);
			}
			else if (IsUnloadedLink(Connection))
			{
				bOutNeighbourNotLoaded = true;
			}
		};
		SeamFromOurEnd(Spline->GetPredecessorConnection(), 0.0);
		SeamFromOurEnd(Spline->GetSuccessorConnection(), Spline->GetSplineLength());

		// ...and from OUR lane endpoints, which is the other half and not a duplicate of it. The link is
		// one-way in the model -- a road connection names a lane connection, never the reverse -- so a road
		// that only holds the LANE side of a junction has both its own road connections free and would learn
		// nothing from the loop above. That is every receiving road at every junction.
		for (const FRoadLaneSection& Section : Spline->GetRoadLayout().Sections)
		{
			auto FromOurLane = [&](const ULaneConnection* Lane)
			{
				if (Lane && !Lane->OuterRoadConnections.IsEmpty() && Lane->IsConnectionValid())
				{
					AddSeamJoint(Lane, Lane->EvalSOffset());
				}
			};
			for (const FRoadLane& Lane : Section.Left)
			{
				FromOurLane(Lane.PredecessorConnection);
				FromOurLane(Lane.SuccessorConnection);
			}
			for (const FRoadLane& Lane : Section.Right)
			{
				FromOurLane(Lane.PredecessorConnection);
				FromOurLane(Lane.SuccessorConnection);
			}
		}

		// Every joint of THIS spline has been seen, so the stations can be reduced. Per spline rather than
		// per actor: a station is a station ON ONE SPLINE, and two splines of one scope share no vertex row
		// by way of their S coordinates.
		FlushSeamStations();

	}


	// STAMPED BY THE GATHER, so the number and the data it describes can never be one edit apart. See
	// FRoadBuildInputs::CrossScopeDigest.
	Out.bCrossScopeIncomplete = bOutNeighbourNotLoaded;
	Out.CrossScopeDigest = HashCrossScopeInputs(ScopeSplines, Out);
}

//------------------------------------------------------------------------------------------------------------------------------------------------------
//
// THE DIGEST -- "do my neighbours still say what they said when I was built?"
//
namespace
{
	/**
	 * FNV-1a over 64 bits, spelled out rather than reached for.
	 *
	 * GetTypeHash / HashCombine are 32-bit in this engine, and the consequence of a collision here is a
	 * MISSED rebuild -- a seam that stays torn with nothing logged. 64 bits costs nothing and removes the
	 * argument. Written out because the digest is a PERSISTED value: an engine helper that changed its mixing
	 * between versions would invalidate every stored snapshot at once, silently.
	 */
	struct FSeamHash
	{
		uint64 Value = 0xcbf29ce484222325ull;

		void Fold(uint64 X)
		{
			for (int32 Byte = 0; Byte < 8; ++Byte)
			{
				Value ^= (X >> (Byte * 8)) & 0xffull;
				Value *= 0x100000001b3ull;
			}
		}
		void Fold(int64 X) { Fold(static_cast<uint64>(X)); }
		void Fold(int32 X) { Fold(static_cast<uint64>(static_cast<int64>(X))); }
		void Fold(bool X)  { Fold(static_cast<uint64>(X ? 1 : 0)); }
		void Fold(FName X) { Fold(static_cast<uint64>(GetTypeHash(X.ToString()))); }

		/** Quantised, and the CALLER names the scale -- see ComputeCrossScopeDigest on why it is always finer
		 *  than the consumer's own tolerance. */
		void FoldQ(double X, double Scale) { Fold(static_cast<int64>(FMath::RoundToDouble(X * Scale))); }
	};

	/** Every build scope of one actor, exactly as IRoadMeshBuildHost::SetSplineActors partitions them. A
	 *  digest taken over different scopes than the build's is a digest of nothing. */
	void GatherScopes(const AMetaRoad& Actor, TArray<TPair<FName, TArray<const URoadSplineComponent*>>>& Out)
	{
		TArray<UActorComponent*> AllRoadComponents =
			const_cast<AMetaRoad&>(Actor).GetComponentsByInterface(URoadComponent::StaticClass());

		TMap<FName, TArray<TWeakObjectPtr<UActorComponent>>> ByGroup;
		for (UActorComponent* C : AllRoadComponents)
		{
			if (const IRoadComponent* RoadComp = Cast<IRoadComponent>(C))
			{
				ByGroup.FindOrAdd(RoadComp->GetSubGroup()).Add(C);
			}
		}

		TArray<const URoadSplineComponent*> AllSplines;
		Actor.GetComponents(AllSplines);

		if (ByGroup.Num() <= 1)
		{
			// The single-group path collapses to NAME_None with an EMPTY filter, i.e. the whole actor.
			Out.Emplace(NAME_None, AllSplines);
			return;
		}
		for (const TPair<FName, TArray<TWeakObjectPtr<UActorComponent>>>& Group : ByGroup)
		{
			TArray<const URoadSplineComponent*> Scope;
			for (const URoadSplineComponent* Spline : AllSplines)
			{
				const bool bInGroup = Group.Value.ContainsByPredicate(
					[Spline](const TWeakObjectPtr<UActorComponent>& W) { return W.Get() == Spline; });
				if (bInGroup)
				{
					Scope.Add(Spline);
				}
			}
			Out.Emplace(Group.Key, MoveTemp(Scope));
		}
	}

	FName NameOfSpline(const TArray<const URoadSplineComponent*>& ScopeSplines, int32 Index)
	{
		return ScopeSplines.IsValidIndex(Index) && ScopeSplines[Index]
			? ScopeSplines[Index]->GetFName() : NAME_None;
	}
}

uint64 MetaRoad::HashCrossScopeInputs(const TArray<const URoadSplineComponent*>& ScopeSplines,
	const FRoadBuildInputs& Inputs)
{
	TArray<uint64> Records;

	for (const FRoadExternalSeamFrame& Frame : Inputs.ExternalSeamFrames)
	{
		FSeamHash H;
		H.Fold(NameOfSpline(ScopeSplines, Frame.SplineIndex));
		H.FoldQ(Frame.SOffset, 100.0);      // 0.01 cm -- finer than SeamStationTolerance
		H.FoldQ(Frame.SharedUp.X, 1.0e4);   // ~0.006 degrees on a unit vector
		H.FoldQ(Frame.SharedUp.Y, 1.0e4);
		H.FoldQ(Frame.SharedUp.Z, 1.0e4);
		Records.Add(H.Value);
	}
	// WITHOUT THIS THE CHANNEL HAS A SILENT HOLE, and it is not the obvious one. Changing a neighbour's
	// Triangle Size from 100 to 37 already moves the digest -- through SurfaceDensityMismatches, whose LABEL
	// list gains an entry. Changing it from 37 to 40 does not: the label list is unchanged, so without the
	// agreed length itself in the answer this road keeps a mesh cut for SharedH = 37 and never notices.
	for (const FRoadExternalSeamDensity& Density : Inputs.ExternalSeamDensities)
	{
		FSeamHash H;
		H.Fold(NameOfSpline(ScopeSplines, Density.SplineIndex));
		H.FoldQ(Density.SOffset, 100.0);  // the same station scale the frame uses -- one quantity, one number
		// 1e-4 cm on a length floored at 10 cm: orders below any edit a user can make, orders above the noise
		// in the one multiply (the Aligned factor) that produces it.
		H.FoldQ(Density.SharedH, 1.0e4);
		H.Fold(Density.bAtSplineEnd);
		Records.Add(H.Value);
	}
	for (const FRoadSplineUVOrigin& Origin : Inputs.SplineUVOrigins)
	{
		FSeamHash H;
		H.Fold(NameOfSpline(ScopeSplines, Origin.SplineIndex));
		for (int32 Layer = 0; Layer < 3; ++Layer)
		{
			H.FoldQ(Origin.VOrigin[Layer], 1.0e6); // far below one texel, far above the sum's own noise
		}
		Records.Add(H.Value);
	}
	for (const FRoadExternalEdgeProfile& Profile : Inputs.ExternalEdgeProfiles)
	{
		FSeamHash H;
		H.Fold(NameOfSpline(ScopeSplines, Profile.SplineIndex));
		H.Fold(Profile.bAtStart);
		H.FoldQ(Profile.Params.Depth, 100.0);
		H.FoldQ(Profile.Params.FalloffWidth, 100.0);
		H.FoldQ(Profile.Params.Exponent, 100.0);
		Records.Add(H.Value);
	}
	// The two mismatch lists belong in the answer, not in the commentary: a neighbour that has just changed
	// its density changes what THIS road's build warns about, and a warning that appears only after some
	// unrelated rebuild is the same silence in slower motion.
	for (const FString& Label : Inputs.SurfaceNoiseFieldMismatches)
	{
		FSeamHash H; H.Fold(static_cast<uint64>(GetTypeHash(Label))); H.Fold(int32(1)); Records.Add(H.Value);
	}
	for (const FString& Label : Inputs.SurfaceDensityMismatches)
	{
		FSeamHash H; H.Fold(static_cast<uint64>(GetTypeHash(Label))); H.Fold(int32(2)); Records.Add(H.Value);
	}

	// THE COUNTS, so that LOSING a joint moves the digest even when every surviving record is unchanged.
	// Without them, disconnecting one road of a junction whose other roads did not move reads as no change at
	// all -- which is precisely the edit that leaves a mesh built for a seam that is gone.
	// The density count is load-bearing in its own right: Min is INSENSITIVE to a participant leaving unless
	// that participant was the minimum -- correctly, since the survivors still agree -- but a whole station
	// appearing or vanishing must be visible, and only the count says so.
	FSeamHash Counts;
	Counts.Fold(Inputs.ExternalSeamFrames.Num());
	Counts.Fold(Inputs.ExternalSeamDensities.Num());
	Counts.Fold(Inputs.SplineUVOrigins.Num());
	Counts.Fold(Inputs.ExternalEdgeProfiles.Num());
	Counts.Fold(Inputs.SurfaceNoiseFieldMismatches.Num());
	Counts.Fold(Inputs.SurfaceDensityMismatches.Num());
	Records.Add(Counts.Value);

	// SORTED before folding: neither the component order (which nothing pins) nor a container's iteration
	// order may reach the answer.
	Records.Sort();

	FSeamHash Total;
	for (uint64 Record : Records)
	{
		Total.Fold(Record);
	}
	return Total.Value;
}

uint64 MetaRoad::FoldSeamDigests(TArray<uint64> ScopeDigests)
{
	ScopeDigests.Sort(); // scope order is not pinned anywhere and must not reach the answer
	FSeamHash Total;
	for (uint64 Digest : ScopeDigests)
	{
		Total.Fold(Digest);
	}
	return Total.Value;
}

uint64 MetaRoad::ComputeCrossScopeDigest(const AMetaRoad& Actor, bool& bOutIncomplete)
{
	bOutIncomplete = false;

	FRoadCrossScopeNoise Noise;
	{
		const UTriangulateRoadToolProperties* Props = ResolveRoadProps(&Actor);
		Noise.bEnabled = Props->bSurfaceNoise;
		Noise.Field = Props->GetEffectiveSurfaceNoiseField();
	}

	TArray<TPair<FName, TArray<const URoadSplineComponent*>>> Scopes;
	GatherScopes(Actor, Scopes);

	TArray<uint64> ScopeDigests;
	for (const TPair<FName, TArray<const URoadSplineComponent*>>& Scope : Scopes)
	{
		FRoadBuildInputs Scratch;
		bool bIncomplete = false;
		GatherCrossScopeInputs(Actor, Scope.Value, Noise, Scratch, bIncomplete);
		bOutIncomplete = bOutIncomplete || bIncomplete;
		// The SAME call the build's own scope made -- Scratch.CrossScopeDigest was filled by the gather.
		ScopeDigests.Add(Scratch.CrossScopeDigest);
	}
	return FoldSeamDigests(MoveTemp(ScopeDigests));
}

void MetaRoad::GatherJoinedActors(const AMetaRoad& Actor, TArray<AMetaRoad*>& Out)
{
	TArray<const URoadSplineComponent*> Splines;
	Actor.GetComponents(Splines);

	auto AddOwner = [&Out, &Actor](const URoadSplineComponent* Spline)
	{
		AMetaRoad* Owner = Spline ? Cast<AMetaRoad>(Spline->GetOwner()) : nullptr;
		if (Owner && Owner != &Actor)
		{
			Out.AddUnique(Owner);
		}
	};

	for (const URoadSplineComponent* Spline : Splines)
	{
		if (!Spline)
		{
			continue;
		}
		// Our own endpoints name a far lane...
		const URoadConnection* OwnEnds[2] = { Spline->GetPredecessorConnection(), Spline->GetSuccessorConnection() };
		for (const URoadConnection* Road : OwnEnds)
		{
			if (Road && Road->IsConnected())
			{
				if (const ULaneConnection* Lane = Road->GetOuterConnection())
				{
					AddOwner(Lane->GetOwnedRoadSpline());
				}
			}
		}
		// ...and far roads name OUR lanes. Both, for the reason RoadJointWalk.h states: a road holding only
		// the lane side of a junction is invisible from its own two endpoints, and that is the receiving road
		// at every junction.
		for (const FRoadLaneSection& Section : Spline->GetRoadLayout().Sections)
		{
			auto FromLane = [&](const ULaneConnection* Lane)
			{
				if (!Lane)
				{
					return;
				}
				for (const TWeakObjectPtr<URoadConnection>& Weak : Lane->OuterRoadConnections)
				{
					if (const URoadConnection* Road = Weak.Get())
					{
						AddOwner(Road->GetOwnedRoadSpline());
					}
				}
			};
			for (const FRoadLane& Lane : Section.Left)
			{
				FromLane(Lane.PredecessorConnection);
				FromLane(Lane.SuccessorConnection);
			}
			for (const FRoadLane& Lane : Section.Right)
			{
				FromLane(Lane.PredecessorConnection);
				FromLane(Lane.SuccessorConnection);
			}
		}
	}
}

//------------------------------------------------------------------------------------------------------------------------------------------------------
//
// THE CASCADE -- which neighbours an edit actually invalidates.
//
void MetaRoad::GatherSeamDependents(const AMetaRoad& Edited, TArray<AMetaRoad*>& OutNeedRebuild)
{
	// Breadth-first over the joint graph, with a visited set. A ring of connected roads is a real shape, so
	// termination cannot rest on the depth cap alone.
	TSet<const AMetaRoad*> Visited;
	Visited.Add(&Edited);

	TArray<TPair<const AMetaRoad*, int32>> Queue;
	Queue.Emplace(&Edited, 0);

	while (!Queue.IsEmpty())
	{
		const TPair<const AMetaRoad*, int32> Current = Queue.Pop();
		if (Current.Value >= MaxSeamCascadeDepth)
		{
			// Not a second knob: it is the SAME cap the texture-origin walk uses, because the chain this
			// follows is that chain. Reaching it means a road 64 joints away, which no texture is recognisably
			// continuous across anyway.
			continue;
		}

		TArray<AMetaRoad*> Neighbours;
		GatherJoinedActors(*Current.Key, Neighbours);

		for (AMetaRoad* Neighbour : Neighbours)
		{
			bool bAlready = false;
			Visited.Add(Neighbour, &bAlready);
			if (bAlready)
			{
				continue;
			}

			// TRAVERSED EVEN WHEN IT DOES NOT NEED REBUILDING, and that is deliberate. The texture origin is
			// TRANSITIVE -- a road takes it from its feeder, which took it from ITS feeder -- so a road two
			// joints away can move because of an edit that left the road between them untouched. Stopping at
			// the first unaffected neighbour would silently truncate the chain.
			Queue.Emplace(Neighbour, Current.Value + 1);

			if (Neighbour->RoadSnapshot.bStale)
			{
				continue; // already out of date; nothing to add by saying so again
			}

			// THE GATE. Without it this is "dirty every connected road on every edit", which in a junction-
			// heavy level is "rebuild the world on every drag" -- and a version of that has shipped here
			// before, as roads that reported themselves out of date forever.
			bool bIncomplete = false;
			const uint64 Current_ = ComputeCrossScopeDigest(*Neighbour, bIncomplete);
			const ESeamInputState State = Neighbour->RoadSnapshot.CheckSeamInputs(Current_);

			// Unknown (built before the digest existed) is NOT Matches: a road whose seam inputs were never
			// recorded cannot claim they are unchanged. Incomplete is not either -- see ESeamInputState.
			if (State != ESeamInputState::Matches)
			{
				OutNeedRebuild.AddUnique(Neighbour);
			}
		}
	}
}
