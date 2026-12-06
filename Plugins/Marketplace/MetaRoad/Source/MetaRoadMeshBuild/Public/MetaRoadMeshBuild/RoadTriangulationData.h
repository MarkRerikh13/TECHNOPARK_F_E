/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Misc/ScopeLock.h"
#include "IndexTypes.h"
#include "ModelingOperators.h"
#include "MetaRoadMeshBuild/Geometry/Arrangement2d.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "Engine/HitResult.h"
#include "Components/RoadSplineComponent.h"
#include "RoadFeature.h"
#include "MetaRoadMeshBuild/RoadSplineEditorComponent.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "RoadEdgeProfile.h" // FRoadEdgeProfileParams
#include "RoadSurfaceNoise.h" // FRoadSurfaceNoiseField
#include "MetaRoadMeshBuild/RoadSurfaceDensity.h" // ESurfaceDensityMode
#include "MetaRoadMeshBuild/RoadBuildSettings.h" // FRoadSeamSmoothing (FinalizeVertexGeometry parameter)

namespace MetaRoad
{
	//~ The three phase types that may write to the arrangement -- see the friend list at the bottom of
	//~ FRoadTriangulationData, which is the whole of the write set.
	class  FRoadArrangementBuilder;
	struct FRoadCompletionSink;
	class  FRoadSurfacePointSink;

	// ---------------------------------------------------------------------------
	//~ FRoadSeamSmoothing moved to MetaRoadMeshBuild/RoadBuildSettings.h (included above).

	/**
	 * FRoadExternalEdgeProfile
	 *
	 * One end of one spline in this scope, plus the cross-section profile of the road it connects to OUTSIDE
	 * the scope. See FRoadBuildInputs::ExternalEdgeProfiles.
	 */
	struct FRoadExternalEdgeProfile
	{
		int32 SplineIndex = INDEX_NONE;  // index into FRoadBuildInputs::Splines
		bool bAtStart = false;           // true = predecessor end (S == 0), false = successor end
		FRoadEdgeProfileParams Params;
	};

	// ---------------------------------------------------------------------------

	/**
	 * FRoadExternalSeamFrame -- one joint where a road in this scope meets a road OUTSIDE it, and the two
	 * road-surface UP vectors that meet there.
	 *
	 * WHY UP VECTORS AND NOTHING ELSE. Measured before any of this was written
	 * (MetaRoad.Seam.ProbeAcrossActorsAndSubGroups): across a scope boundary the two contours already coincide
	 * to 0.000000 cm and their heights to 0.000000 cm -- and that is structural rather than lucky, because
	 * both passes that could move a contour refuse to. BlendOverlaps skips IsBoundaryVertex as a target, and
	 * the cotan solver pins the boundary to its input positions unconditionally. What does NOT agree is the
	 * SHADING: normals are recomputed from each scope's own triangles, so a seam vertex sees only its own
	 * side. On a flat road running into a 10% grade the two sides answered 5.7106 degrees apart -- the whole
	 * grade change, with no averaging at all -- and 15.7783 degrees once the near scope carried a second road.
	 *
	 * So the crossing datum is the smallest thing that fixes shading: two unit vectors. No welded feature
	 * line, no shared vertex chain, no new arrangement stage -- there is no gap for those to close.
	 *
	 * THE JOINT IS THE ULaneConnection, and that is what makes the two sides agree BY CONSTRUCTION rather
	 * than by tolerance. A junction is many road connections pointing at ONE lane connection, so every
	 * participant -- the lane connection's owner and each road that names it -- is reachable from either end
	 * of any single link. Each scope therefore enumerates the SAME set of roads, samples the SAME pure
	 * function of (spline, S) on the SAME live components, and reduces the set the same way.
	 *
	 * REDUCED ON THE GATHERING SIDE, and SORTED before it is summed. Floating-point addition is commutative
	 * but NOT associative, and the participants arrive from a TSet whose order nothing pins -- so summing in
	 * iteration order would give two scopes the same vectors and different bits, which is the whole failure
	 * this exists to avoid. Sorting them by value costs nothing and needs no stable naming scheme.
	 *
	 * Deriving the frame from anything ONE side owns -- its own mesh normal, its own triangle fan -- is the
	 * exact mistake FSplineMeshKnot records.
	 */
	struct FRoadExternalSeamFrame
	{
		int32   SplineIndex = INDEX_NONE;      // index into FRoadBuildInputs::Splines
		double  SOffset = 0.0;                 // station on THIS scope's spline where the joint sits
		FVector SharedUp = FVector::UpVector;  // the agreed surface up of every road meeting here, world
	};

	// ---------------------------------------------------------------------------

	/**
	 * FRoadExternalSeamDensity -- the one length two scopes must divide their SHARED end cap by, so that the
	 * row of vertices on it is one set rather than two.
	 *
	 * THE ONE THING THE SEAM FRAME CANNOT AGREE ON IS POSITIONS, and this is the half of that which a rule can
	 * close. MetaRoad::BoundaryConditioner splits the cap edge into ceil(L/H) intervals, and H is resolved from
	 * each actor's OWN settings -- so two neighbours with different Triangle Size produce different vertex
	 * sets on one edge. Measured (MetaRoad.Seam, 100 vs 37): rows of 9 and 21. On a FLAT cap that is invisible,
	 * because two polylines through different stations of one straight edge describe the same edge. Bend it
	 * with anything -- surface noise, a gutter, ground snap, crossfall -- and the coarse side chords the curve:
	 * 0.218827 cm of height disagreement at a 10 cm noise amplitude.
	 *
	 * AND FIXING IT PAYS FOR MORE THAN ITSELF. Surface noise and ground snap are pure functions of WORLD XY, so
	 * at a vertex both sides actually place they agree bit-for-bit and need no channel of their own. It is the
	 * vertices NOT coinciding that turns them into a crack.
	 *
	 * MIN OVER THE ACTIVE PARTICIPANTS. Min is exact and needs no sort -- unlike the frame's sum, which had to
	 * be ordered because FP addition is not associative -- and it errs toward more vertices, which is the same
	 * one-directional bias the digest quantisation takes: too fine costs a row of extra vertices, which is
	 * visible and harmless; too coarse costs a crack, which is not.
	 *
	 * IN CONDITIONER UNITS, NOT Triangle Size. Aligned resolves H = TriangleSize * sqrt(2/3) * 0.95 while
	 * Refined uses it verbatim, so reducing on the authored number would apply that factor on one side of a
	 * joint and not the other. See FRoadDensityParams::ConditionerFinestH.
	 *
	 * A PARTICIPANT WITH Surface Density Mode = None DOES NOT PARTICIPATE. Its conditioner never runs, so its
	 * cap stays a single 2-vertex edge and no shared length can help; treating it as "infinitely coarse" would
	 * silently harmonise nothing, and treating it as 0 would strip our own cap. The station emits no record and
	 * the build keeps naming the neighbour -- refuse rather than guess, the same rule an incomplete participant
	 * set follows.
	 *
	 * THE SHARED CAP IS ALWAYS SPLIT UNIFORMLY, even when both sides are graded. A graded size is measured
	 * against that scope's OWN attractor set, and reproducing the neighbour's would need the neighbour's
	 * arrangement -- the "A waits for B" this whole channel family refuses. A cap attracts no density by design
	 * anyway (FRoadSizingField), so uniformity there costs nothing that was intended.
	 */
	struct FRoadExternalSeamDensity
	{
		int32  SplineIndex = INDEX_NONE; // index into FRoadBuildInputs::Splines
		double SOffset = 0.0;            // station on THIS scope's spline where the joint sits
		double SharedH = 0.0;            // agreed max edge length on the shared cap, CONDITIONER units, cm

		/** Our own end of the spline, so the consumer can tell "no cap here" apart from "cap not found". A
		 *  mid-spline joint -- an exit ramp feeding a through road's flank -- gives the through road no cap at
		 *  all, and that is normal; a missing cap AT a spline end is an anomaly worth a warning. */
		bool bAtSplineEnd = false;
	};

	// ---------------------------------------------------------------------------

	/**
	 * FRoadSplineUVOrigin -- where one spline's texture starts along V, in TILES, per UV layer.
	 *
	 * V along a road is `S * rate`, i.e. a parametrization of that road's OWN spline: every road starts its
	 * texture again from zero at its own S = 0, so at a joint the pattern restarts. This is the offset that
	 * makes it continue instead -- the V the road it grows out of already had at the station where they meet.
	 *
	 * MEASURED FIRST, and the numbers say why this is a channel of its own rather than part of the seam frame:
	 *
	 *   - At an END-TO-START joint the phase is ALREADY continuous on UV0 and UV1, and by accident. Their
	 *     scale is snapped to a whole number of tiles over the spline (MetaRoad::AlignedUVScale), so V at the
	 *     last station is exactly round(L * Scale) -- an integer -- and the next road starting at 0 lands on
	 *     the same phase. UV2 is not snapped on an open spline and broke by 0.4500 of a tile on the same
	 *     fixture. The snap is therefore paying for something nobody asked it to pay for, which is worth
	 *     knowing before anyone "fixes" the frequency error it costs.
	 *   - At a joint MID-spline -- a lane of a middle section feeding another road, i.e. every exit ramp --
	 *     there is no such accident: the station is arbitrary, so the leftover is an arbitrary fraction. On
	 *     one scope with a ramp: 0.33 of a tile on average, up to half, on all three layers.
	 *
	 * IN TILES AND REDUCED MOD ONE. Only the fraction is visible to a tiling texture, and the build already
	 * relies on that (SetUVLayers subtracts a whole multiple of UVWrapPeriod per triangle). Keeping it
	 * bounded also stops a long chain from spending float precision on an integer nobody reads.
	 *
	 * THE COST IS REAL AND WAS ACCEPTED KNOWINGLY: the origin is derived by walking BACK along the authored
	 * connections, so editing the length of the first road in a chain moves the texture of the seventh.
	 */
	struct FRoadSplineUVOrigin
	{
		int32  SplineIndex = INDEX_NONE; // index into FRoadBuildInputs::Splines
		double VOrigin[3] = { 0.0, 0.0, 0.0 };
	};

	// ---------------------------------------------------------------------------

	/**
	 * FRoadTriangulationParams
	 *
	 * Pass-through parameters produced by FRoadTriangulationOp and consumed by downstream layer
	 * operators (UV scaling, section splitting, spline-tessellation tolerances). Set once.
	 */
	struct FRoadTriangulationParams
	{
		//~ THESE FOUR MIRROR UTriangulateRoadToolProperties' CDO, and that is a contract rather than a
		//~ coincidence -- RoadLayerParams.h states it for the layer bundles and this struct is filled from the
		//~ same settings by FillParamsFromBuildSettings. Three of them used to disagree (0.001 / 0 / 0), which
		//~ was invisible only because every real build overwrites them; a test or a directly constructed op got
		//~ a road with UV0/UV1 collapsed. AlignedUVScale(L, 0) in particular returns 1/L -- one tile over the
		//~ whole spline -- silently.
		double DefaultUVDensity = 0.003;       // UV units per cm -- the uniform density of the whole road surface
		double UV0ScaleFactor = 0.0025;        // along-the-road density of UV0 (the per-lane channel)
		double UV1ScaleFactor = 0.001;         // along-the-road density of UV1 (the whole-road channel)
		int    UVMaxSize = 13;
		bool   bSplitBySections = false;
		double MergeSectionsAreaThreshold = 0; // cm², already multiplied by 100*100
		double ChordToleranceSq = 0;           // squared chord-height tolerance for spline tessellation
		double MinSegmentLength = 0;
		/** Whether the surface is filled with generated vertices, and by which producer. None = the mesh is
		 *  bit-identical to before the feature existed. Resolved together with TargetEdgeLength by
		 *  FRoadDensityParams::FromSettings, which is the only place the two are combined. */
		ESurfaceDensityMode SurfaceDensityMode = ESurfaceDensityMode::None;

		/** Target length of a mesh edge on the road surface, cm. THE ONLY SIZE DIAL: every other constant the
		 *  density needs is derived from it in exactly one place, FRoadDensityParams::FromSettings -- including
		 *  the minimum spacing between generated vertices, which used to be a second, independent setting that
		 *  could contradict this one. Distinct from MinSegmentLength, which caps the chord of the SPLINE
		 *  SAMPLING along S rather than the triangulation. */
		double TargetEdgeLength = 0;

		/**
		 * Whether the surface uses a finer size near the edges of the DRIVING region than in the middle.
		 *
		 * A SEPARATE FLAG rather than "EdgeTargetEdgeLength == 0 means off". A magic zero hides a mode inside a
		 * measurement: the field then has no honest clamp (10 is the smallest real size, but 0 has to stay
		 * legal), the UI cannot grey out what depends on it without repeating the sentinel, and a user who
		 * types 0 meaning "as fine as possible" gets the opposite. The mode is a mode; give it a bool.
		 *
		 * Note this is NOT an argument against ESurfaceDensityMode::None -- an enumerator IS an explicit state,
		 * and that one is deliberately a mode rather than a bool for reasons recorded in CLAUDE.md.
		 */
		bool bEdgeDensity = false;

		/** Target edge length AT the edges of the driving region, cm. Only meaningful when bEdgeDensity. Only
		 *  ever SMALLER than TargetEdgeLength; a larger value is clamped, since "coarse at the kerb, fine in
		 *  the middle" is not a thing anything here wants. */
		double EdgeTargetEdgeLength = 0;

		/** How far from the edge the fine size relaxes to TargetEdgeLength, cm. This is the DENOMINATOR of the
		 *  grading slope, and the slope is what the 30-degree guarantee degrades with -- see
		 *  FRoadDensityParams::FromSettings. */
		double EdgeDensityFalloff = 0;

		// Edge profile (gutter). Depth/FalloffWidth/Exponent are NOT here -- they are authored per spline by the
		// Cross Section lane attribute and resolved per contour segment; these two are the per-actor switches.
		bool   bEdgeProfile = false;           // master gate; false = the pass does not run at all
		bool   bOverrideEdgeProfileBlendRadius = false; // off = auto: the largest FalloffWidth on the contour
		double EdgeProfileBlendRadius = 300;   // cm; read only when the flag above is set
		bool   bLaneCutsAreEdges = true;       // does a lane running out mid-road count as an edge of the asphalt

		// Surface noise (the worn-road roughening). The FIELD arrives already resolved -- the world's or this
		// road's override, decided once on the game thread by
		// UTriangulateRoadToolProperties::GetEffectiveSurfaceNoiseField. The stage must not learn which it was:
		// its whole correctness argument is that the field is a pure function of world XY, and a stage that
		// could tell the two apart is one that could start treating them differently.
		bool   bSurfaceNoise = false;          // master gate; false = the pass does not run at all
		double SurfaceNoiseAmplitude = 5.0;    // cm, peak displacement; 0 = flat
		FRoadSurfaceNoiseField SurfaceNoiseField;
	};

	// ---------------------------------------------------------------------------

	/**
	 * FDebugLineBuffer
	 *
	 * Thread-safe collection of debug line batches. Written by operators on background threads
	 * (e.g. FSplineMeshOp when bDrawRefSplines), drained by UMetaRoadPreviewManager::RenderDebugLines()
	 * on the game thread. Encapsulates the lock so callers never touch a raw FCriticalSection.
	 */
	struct FDebugLineBuffer
	{
		struct FBatch
		{
			TArray<TPair<FVector, FVector>> Lines;
			FColor Color;
			float Thickness;
		};

		void Add(FBatch Batch)
		{
			FScopeLock Lock(&Mutex);
			Batches.Add(MoveTemp(Batch));
		}

		template <typename FFunc>
		void ForEach(FFunc&& Func) const
		{
			FScopeLock Lock(&Mutex);
			for (const FBatch& Batch : Batches)
			{
				Func(Batch);
			}
		}

	private:
		TArray<FBatch> Batches;
		mutable FCriticalSection Mutex;
	};

	// ---------------------------------------------------------------------------

	/**
	 * FSpatialQuery
	 *
	 * Owns the 2D/3D triangle meshes and their AABB trees used for ray/point queries against the
	 * triangulated road surface. Build() enforces the invariant that the backing FDynamicMesh3
	 * outlives the AABB tree that references it.
	 */
	struct FSpatialQuery
	{
		void Build(TConstArrayView<FArrangementVertex3d> Vertices3d, const TArray<FIndex3i>& Triangles);
		bool FindRayIntersection(const FVector2D& Point, double TopZ, FHitResult& HitOut) const;

		/** True when Point (XY) lies within the mesh footprint: the nearest 2D triangle is within TolSqCm (cm^2).
		 *  Unlike FindRayIntersection (which returns the NEAREST triangle even for an off-footprint point), this
		 *  actually distinguishes on-mesh from off-mesh -- used to clip feature-line sweeps to the road surface. */
		bool IsInside(const FVector2D& Point, double TolSqCm) const;

	private:
		FDynamicMesh3 Mesh3d;            // backs Tree3d
		FDynamicMesh3 Mesh2d;            // Z=0 copy, backs Tree2d
		UE::Geometry::FDynamicMeshAABBTree3 Tree3d;
		UE::Geometry::FDynamicMeshAABBTree3 Tree2d;
	};

	// ---------------------------------------------------------------------------

	/**
	 * FRoadBuildInputs
	 *
	 * What FRoadTriangulationOp::SetActorWithRoads gathered from one (AMetaRoad, SubGroup) scope. Grouped into its
	 * own struct (a member of FRoadTriangulationData) so the input/output split is explicit rather than a banner
	 * comment: layer ops receive the whole triangulation data by const&, and read inputs via `Data.Inputs.X`.
	 * (FRoadTriangulationParams stays top-level on FRoadTriangulationData -- it is downstream config, not a gathered
	 * input, and is read at many UV sites.) Note SimplePolygons can still GROW during the build: a RoadLane's
	 * PRO polygon-attribute appends to it -- it is stable only by the time layer ops run.
	 */
	struct METAROADMESHBUILD_API FRoadBuildInputs
	{
		FTransform ActorTransform;
		TArray<TStrongObjectPtr<URoadSplineEditorComponent>> Splines;
		TArray<FRoadPolygonData> SimplePolygons;
		TArray<FRoadFeatureLine> FeatureLines; // profile-follows-spline contributions (curbs/marks); consumed as-is by the sweep ops (not triangulated)

		/**
		 * The IRoadFeatureInterface components SimplePolygons / FeatureLines were gathered from, held alive for
		 * the whole async build. Same reason Splines above is rooted, and NOT optional:
		 *
		 * This struct is plain C++ held by a TSharedPtr, so no UObject's reference graph reaches it and the
		 * UPROPERTY markers inside FRoadPolygonData / FRoadFeatureLine never get visited. Their
		 * TObjectPtr<UMaterialInterface>s (FRoadZone::OverrideMaterial / OverrideDecal,
		 * FRoadFeatureCurb::OverrideMaterial, FRoadMarkData::OverrideMaterial) therefore keep NOTHING alive -- for
		 * GC they are bare pointers. The gather runs on a worker thread and the sweep ops read the arrays later on
		 * other workers, so a GC in between could free a material still in use.
		 *
		 * Rooting the producing COMPONENT rather than each material is deliberate: every such material is owned by
		 * the component that named it (its own UPROPERTY), so one strong ref covers all of them transitively --
		 * including whatever UObject a future feature or zone type adds, which a hand-written per-type collector
		 * would silently miss.
		 */
		TArray<TStrongObjectPtr<UActorComponent>> FeatureComponents;

		/**
		 * Cross-section profiles read off road splines that are CONNECTED to this scope but live OUTSIDE it --
		 * a different AMetaRoad, or a different SubGroup of the same actor. Without them the two meshes would
		 * meet at a step wherever their profiles differ.
		 *
		 * Snapshotted as plain data in SetActorWithRoads, which runs on the GAME THREAD
		 * (TBackgroundModelingComputeSource::StartNewCompute calls MakeNewOperator() before StartBackgroundTask),
		 * because the connection graph is unreachable from here: URoadSplineEditorComponent::CloneFrom does not
		 * copy Pred/SuccessorConnection, FRoadLaneSection's copy ctor nulls every lane connection, and
		 * bDontCreateLaneConnections stops UpdateLayout from making new ones -- so IsConnected() on a clone is
		 * ALWAYS false.
		 */
		TArray<FRoadExternalEdgeProfile> ExternalEdgeProfiles;

		/**
		 * Every joint where a road in this scope meets one outside it, with both sides' surface up vectors.
		 * Gathered beside ExternalEdgeProfiles, on the game thread and for the same reason: the connection
		 * graph does not survive CloneFrom.
		 *
		 * TWO DIRECTIONS ARE WALKED, and only one of them is the one ExternalEdgeProfiles uses. A link is
		 * URoadConnection -> ULaneConnection, so the road that OWNS the road-connection can find its partner
		 * by asking its own endpoint -- but the road holding the LANE endpoint cannot: its own two road
		 * connections are free. It has to look the other way, through ULaneConnection::OuterRoadConnections.
		 * Gathering only the first direction gives a channel that works on exactly one of the two roads at
		 * every joint, which for a normal is the same as not working at all.
		 */
		TArray<FRoadExternalSeamFrame> ExternalSeamFrames;

		/**
		 * The agreed max edge length on each shared end cap -- see FRoadExternalSeamDensity.
		 *
		 * EMITTED ONLY WHERE THE PARTICIPANTS ACTUALLY DISAGREE, which is what keeps this channel free for
		 * every level that was already consistent: with no record the conditioner takes exactly the branch it
		 * took before this existed, so the build fingerprint is unchanged by construction rather than by luck.
		 * Emitting always would move every graded scope with an outside joint, matched settings and all,
		 * because a uniform cap is not what a graded scope produces on its own.
		 */
		TArray<FRoadExternalSeamDensity> ExternalSeamDensities;

		/** The agreed cap length for one spline at one station, or 0 when this station has no agreement. */
		const FRoadExternalSeamDensity* FindSeamDensity(int32 SplineIndex, double SOffset, double Tolerance) const
		{
			return ExternalSeamDensities.FindByPredicate(
				[SplineIndex, SOffset, Tolerance](const FRoadExternalSeamDensity& It)
				{
					return It.SplineIndex == SplineIndex && FMath::Abs(It.SOffset - SOffset) <= Tolerance;
				});
		}

		/**
		 * Where each spline's texture starts along V. EMPTY for a road that grows out of nothing, which keeps
		 * a lone road's output bit-identical to before this channel existed.
		 */
		TArray<FRoadSplineUVOrigin> SplineUVOrigins;

		/** V origin of one spline in one layer, in tiles; 0 when this spline heads no chain. */
		double GetSplineVOrigin(int32 SplineIndex, int32 Layer) const
		{
			if (Layer < 0 || Layer >= 3)
			{
				return 0.0;
			}
			const FRoadSplineUVOrigin* Found = SplineUVOrigins.FindByPredicate(
				[SplineIndex](const FRoadSplineUVOrigin& It) { return It.SplineIndex == SplineIndex; });
			return Found ? Found->VOrigin[Layer] : 0.0;
		}

		/** The external profile for one end of a spline, or null when that end is free / not connected outward. */
		const FRoadEdgeProfileParams* FindExternalEdgeProfile(int32 SplineIndex, bool bAtStart) const
		{
			const FRoadExternalEdgeProfile* Found = ExternalEdgeProfiles.FindByPredicate(
				[SplineIndex, bAtStart](const FRoadExternalEdgeProfile& It)
				{
					return It.SplineIndex == SplineIndex && It.bAtStart == bAtStart;
				});
			return Found ? &Found->Params : nullptr;
		}

		/**
		 * Labels of CONNECTED roads that resolve a DIFFERENT surface-noise field from this scope's -- i.e. one
		 * of the two carries an override. Collected beside ExternalEdgeProfiles, on the game thread and for the
		 * same reason: the connections exist only on the live components.
		 *
		 * This is the feature's one silent failure. Two roads sharing a world field meet exactly, so nobody
		 * ever looks at the joint; give one of them a field of its own and the joint cracks -- on the
		 * NEIGHBOUR, which is not the road anyone was editing, and looking like a triangulation defect rather
		 * than a setting. It costs one comparison inside a loop that already resolves the far actor.
		 *
		 * FString rather than a pointer: this crosses to a worker thread, and the labels are only ever printed.
		 * Empty is the normal state -- an override is rare and a mismatched one is a mistake.
		 */
		TArray<FString> SurfaceNoiseFieldMismatches;

		/**
		 * Labels of CONNECTED roads that build their surface at a DIFFERENT density from this scope.
		 *
		 * The seam mechanism agrees on a frame and a texture origin; it derives no POSITIONS. The two scopes'
		 * contour vertices coincide because both subdivide the same authored edge -- and
		 * MetaRoad::BoundaryConditioner subdivides it to each actor's own target, so a different Triangle Size
		 * gives the shared edge two different vertex sets.
		 *
		 * Harmless while the seam row is straight (measured: rows of 9 and 21, gap and step 0.000000 cm) and
		 * not once anything bends it -- noise, a gutter, ground snap, crossfall -- because the coarse side
		 * then chords the curve differently (0.218827 cm at a 10 cm noise amplitude). Collected beside
		 * SurfaceNoiseFieldMismatches, on the game thread, for the same reason and reported the same way.
		 */
		TArray<FString> SurfaceDensityMismatches;

		/**
		 * A hash of everything above that came from OUTSIDE this scope, computed by the gather itself.
		 *
		 * CARRIED, NOT RECOMPUTED AT THE COMMIT, and that is the whole reason it lives on the inputs. The
		 * gather runs on the game thread before the async build; the commit happens after it. Re-deriving the
		 * number at commit time would record the neighbours as they are THEN, so a neighbour edited while this
		 * road was building would be stamped as already accounted for -- the road would read "up to date" with
		 * a mesh built against the older data, which is the exact failure the whole digest exists to catch.
		 */
		uint64 CrossScopeDigest = 0;

		/** True when the gather could not reach a connected road. The digest of an incomplete gather is
		 *  perfectly stable, so it can never notice that the missing road became reachable. */
		bool bCrossScopeIncomplete = false;
	};

	// ---------------------------------------------------------------------------

	/**
	 * FRoadCurbCutSite -- one curb cut, resolved into world space and detached from whoever authored it.
	 *
	 * Carries only the STRETCH of the authoring ring the cut can reach (CurbCutRing::ExtractWindow), not the whole
	 * ring: ApplyCurbCuts evaluates every site against every vertex in the scope, and projecting onto a full ring
	 * each time is not affordable on a densified surface. `Influence` is the same window expanded by Depth and is
	 * the cheap reject that keeps the pass linear in practice.
	 */
	struct METAROADMESHBUILD_API FRoadCurbCutSite
	{
		/** The reachable stretch of ring, world XY, OPEN (it may wrap the seam). */
		TArray<FVector2D> Chain;

		/** Absolute, strictly increasing arc length per Chain vertex; past RingLength where the chain wrapped. */
		TArray<double> Arcs;

		/** Centre of the cut in the ring's arc coordinate. */
		double ArcOffset = 0.0;

		/** Full ring length, so the cut's own evaluation can measure along the shortest arc across the seam. */
		double RingLength = 0.0;

		FRoadCurbCut Cut;

		/** Chain bounds expanded by Depth — a vertex outside cannot be affected. */
		FBox2D Influence = FBox2D(ForceInit);

		bool IsValid() const { return Chain.Num() >= 2 && Arcs.Num() == Chain.Num() && Cut.Depth > UE_DOUBLE_SMALL_NUMBER; }
	};

	// ---------------------------------------------------------------------------

	/**
	 * FRoadTriangulationData
	 *
	 * Shared triangulation result produced by FRoadTriangulationOp and consumed by all layer
	 * operators. `Inputs` (what was gathered) is grouped separately from the base-mesh OUTPUTS below;
	 * layer ops receive this whole struct by const& so they cannot mutate the base mesh (DebugDraw, a
	 * thread-safe service, is the one `mutable` escape). Params (downstream config), DebugDraw and
	 * Spatial (mesh/AABB query) are the non-input concerns. Arrangement/Vertices3d/Triangles/Polygons/
	 * Boundaries are the core geometry.
	 */
	/**
	 * FRoadVertexTable -- the 3D lift of the arrangement, indexed 1:1 by arrangement vertex id (VID).
	 *
	 * THE HUG CONTRACT USED TO BE A COMMENT. The rule is
	 *
	 *     Num() == Graph.MaxVertexID()   and   index == VID
	 *
	 * and everything downstream leans on it: a claimed triangle is inserted into a layer mesh by its raw
	 * FIndex3i with no remapping, which only works because a mesh vertex id and an arrangement vertex id are
	 * the same number. A SHORT array was an out-of-bounds read three stages later; a LONG one was caught by
	 * nothing at all.
	 *
	 * This type does not make a violation impossible -- nothing can, while the ids come from a separate graph
	 * object. What it does is remove the two ways it happened: SetNum is not reachable, so the size can only be
	 * set FROM the graph; and MatchesGraph() gives the consumers that a mis-size corrupts silently something to
	 * assert on.
	 *
	 * The read surface is deliberately a drop-in for the TArray it replaces -- Num, IsValidIndex, operator[],
	 * range-for. Across the whole subsystem only three call sites change, and none of them is a read: the two
	 * sizing sites and one signature. A stronger interface (a distinct FRoadVertexId, GetVertex/ModifyVertex
	 * accessors) would have touched forty call sites to buy nothing: the ids already come from the graph, so
	 * there is no second integer namespace to confuse them with.
	 */
	class METAROADMESHBUILD_API FRoadVertexTable
	{
	public:
		int32 Num() const { return Vertices.Num(); }
		bool IsValidIndex(int32 VID) const { return Vertices.IsValidIndex(VID); }

		const FArrangementVertex3d& operator[](int32 VID) const { return Vertices[VID]; }
		FArrangementVertex3d& operator[](int32 VID) { return Vertices[VID]; }

		const FArrangementVertex3d* begin() const { return Vertices.GetData(); }
		const FArrangementVertex3d* end() const { return Vertices.GetData() + Vertices.Num(); }
		FArrangementVertex3d* begin() { return Vertices.GetData(); }
		FArrangementVertex3d* end() { return Vertices.GetData() + Vertices.Num(); }

		/** For the one consumer that wants the whole run of vertices (the spatial index). */
		TConstArrayView<FArrangementVertex3d> View() const { return Vertices; }

		/** The contract, as a question. Assert on it wherever a mis-size would corrupt rather than crash. */
		bool MatchesGraph(const MetaRoad::FDynamicGraph2d& Graph) const { return Vertices.Num() == Graph.MaxVertexID(); }

		/**
		 * Grow to cover every vertex now in Graph. THE ONLY OPERATION THAT CHANGES Num(), and it takes the size
		 * FROM the graph rather than from the caller -- which is the whole point, because both historical bugs
		 * were a caller computing that number itself.
		 *
		 * Idempotent and monotone. A shrink ensures rather than truncating: silently dropping vertices is
		 * exactly the failure this exists to prevent, and there is no legitimate caller for it.
		 */
		void SyncToGraph(const MetaRoad::FDynamicGraph2d& Graph)
		{
			const int32 Target = Graph.MaxVertexID();
			if (!ensureMsgf(Target >= Vertices.Num(),
				TEXT("FRoadVertexTable::SyncToGraph asked to SHRINK %d -> %d; refusing"), Vertices.Num(), Target))
			{
				return;
			}
			Vertices.SetNum(Target);
		}

	private:
		TArray<FArrangementVertex3d> Vertices; // index == VID, always
	};

	struct METAROADMESHBUILD_API FRoadTriangulationData
	{
		~FRoadTriangulationData();

		// Inputs (gathered from the actor) + downstream config:

		FRoadBuildInputs Inputs;
		FRoadTriangulationParams Params; // downstream config, not a gathered input (kept top-level)

		// Outputs:

		FGeometryResult ResultInfo;
		FAxisAlignedBox3d Bounds;

		/**
		 * THE ARRANGEMENT, READ-ONLY. One accessor serves every read in the plugin, because FArrangement2d is
		 * already const-correct where it matters: FindExistingVertex / FindNearestVertex are const, PointHash's
		 * queries are const, and `Graph` reached through a const FArrangement2d& is a const FDynamicGraph2d& for
		 * free -- which is exactly what FindPolyline, MakeDelaunay2, OpUtils::FindBoundaries, SyncToGraph,
		 * MatchesGraph, FindPinnedVertex and MatchPolyline all take already.
		 *
		 * A GetGraph()-only surface would NOT have been enough: PointHash and VertexSnapTol are SIBLINGS of
		 * Graph inside FArrangement2d, unreachable from it, and six sites pass the whole arrangement.
		 */
		const MetaRoad::FArrangement2d& GetArrangement() const { check(Arrangement.IsValid()); return *Arrangement; }

		/** Sugar for the ~30 sites that only want the graph. Const, so it cannot quietly become a second
		 *  spelling of a mutable path. */
		const MetaRoad::FDynamicGraph2d& GetGraph() const { return GetArrangement().Graph; }

		/** The arrangement does not exist until FRoadArrangementBuilder creates it, so a build that bailed out
		 *  during Initialize never gets one. Ask before reading on any path that can run after a bail. */
		bool HasArrangement() const { return Arrangement.IsValid(); }

		FRoadVertexTable Vertices3d; // 1:1 with the arrangement by VID -- see FRoadVertexTable

		/**
		 * Normals the SEAM forces, by VID -- the vertices on a joint with a road outside this scope, whose
		 * shading must match a mesh this build cannot see. Empty on a scope with no external connection, which
		 * is every road that stands alone.
		 *
		 * A SEPARATE CHANNEL rather than just writing Vertices3d[VID].Normal (which is also done, for the
		 * consumers that read the base table): every layer op recomputes normals from ITS OWN mesh at the end
		 * of CalculateResult, so a value written here would be overwritten a moment later. The ops that hold
		 * the VID identity hand this map to MeshUtils::RecomputeNormals, which re-applies it after the
		 * recompute. Ops without that identity -- FDecalsOp appends its own vertices -- must not be given it.
		 */
		TMap<int32, FVector3f> SeamNormals;

	/** Vertex heights BEFORE the game-thread Snap to Ground pass mutated Vertices3d — parallel by VID,
	 *  EMPTY unless that pass ran (ApplyGroundSnap fills it). The landscape-mesh capture prefers these,
	 *  so a landscape fitted to the road and a road snapped to the landscape converge instead of
	 *  walking each other downhill. */
	TArray<double> PreSnapZ;

		/**
		 * Every surface polygon this build will triangulate: the GATHERED ones first (copied from
		 * Inputs.SimplePolygons by the Initialize stage), then the ones a lane's PRO Polygon attribute derives
		 * while its constructor runs. Order is therefore unchanged from when the two lived in one array, which
		 * matters -- FProceduralPolygon_Simple's index and GetObjectIndex() are both positions in it.
		 *
		 * It lives HERE rather than on FRoadBuildInputs because it grows during the build, and an input that
		 * grows is not a snapshot. That was the state of affairs before: the inputs struct carried a caveat
		 * saying so, and layer ops received the whole thing as const& while one polygon constructor had already
		 * been appending to it.
		 */
		TArray<FRoadPolygonData> SurfacePolygons;

		/**
		 * This scope had ERoadSurfaceMode::Overlay fills and NO road spline to lay them on, so they were built
		 * as ordinary Inlay fills instead — see BuildStages::AddSimplePolygons, which is the only writer.
		 *
		 * FOverlaysOp MUST read it and produce nothing. Without it the op would stamp those same fills a second
		 * time, onto the surface they themselves just became: the scope does have an emitted surface in that
		 * case, so every gate the op has would pass and the only symptom would be two coincident copies of
		 * every marking — z-fighting, view-dependent, and invisible to every automation test.
		 */
		bool bOverlaysFellBackToInlay = false;

		TArray<TArray<FIndex2i>> Boundaries;
		TArray<FIndex3i> Triangles;
		TArray<TUniquePtr<FProceduralPolygon>> Polygons;

		/** For each FRoadFeatureLine that hugs the mesh (HugMode == Weld OR Magnetize), the EXACT ordered arrangement VID
		 *  chain -- recovered by FProceduralPolygon_FeatureLine (FindPolyline over its PID), so it includes every crossing
		 *  vertex triangulation added. Weld INSERTS the chain as CenterLine edges; Magnetize TAGS the existing edges its
		 *  approximation matched (inserting nothing). Indexed 1:1 with FeatureLines; empty for Drape lines or when the
		 *  weld/match failed. The sweep ops walk this MODE-BLIND so a mark/curb centerline hugs the mesh edges EXACTLY,
		 *  instead of a chord between the authored vertices (which cuts across crossings where the surface bends).
		 *  Indexes into Vertices3d. */
		TArray<TArray<int32>> FeatureLineWeldedPaths;

		/**
		 * Every curb cut authored on a closed RING in this scope, as a SCOPE-WIDE field rather than a property of
		 * the polygon that authored it. Registered during the open phase (FRoadArrangementBuilder::AddCurbCutSite)
		 * and consumed once by BuildStages::ApplyCurbCuts, which writes FArrangementVertex3d::HeightScale.
		 *
		 * IT HAS TO BE SCOPE-WIDE, and that is the whole point of the type. A cut used to be applied inside the
		 * authoring polygon's FillVertexInfo, so it reached only the vertices THAT polygon owned. At the seam where
		 * a sidewalk spline meets a road sidewalk lane the two share their boundary vertices but nothing else, so
		 * the lane kept full height a centimetre inside the ramp: its surface did not match the fill's, and its
		 * curb -- which reads its own polygon's lift -- followed the cut only where a shared vertex happened to
		 * exist. A ramp is a property of a PLACE, not of an owner.
		 */
		TArray<FRoadCurbCutSite> CurbCutSites;

		/**
		 * Curb cuts a LANE-hosted attribute applied, reported by its hook -- see IRoadConstraintSink.
		 *
		 * SEPARATE FROM CurbCutSites ABOVE, and not merged into it: a site is a work item for
		 * BuildStages::ApplyCurbCuts, carrying a stretch of ring and an influence box so the pass can stay
		 * linear. A lane cut needs none of that -- the lane host already applied it, per vertex, during the
		 * polygon's own construction. This list is a RECORD for the snapshot, consumed by nothing in the
		 * build, and giving it the site's shape would invite a reader to run the ring pass over it.
		 */
		TArray<FRoadLaneCurbCutRecord> LaneCurbCuts;
		// mutable: a thread-safe debug channel (its own FCriticalSection). The one field a layer op may write while
		// holding the data by const& (FSplineMeshOp's ref-spline debug draw) -- it is not part of the base mesh.
		mutable FDebugLineBuffer DebugDraw;
		FSpatialQuery Spatial;

		//~ ---------------------------------------------------------------------------------------------------------
		//~ Diagnostics only, and only while meta.road.BuildFingerprint is on: a running digest of every 2D point the
		//~ polygon contours hand to the arrangement, hashed by RAW BITS.
		//~
		//~ It exists to split one specific question. The fingerprint showed that the arrangement's stored vertex
		//~ coordinates drift below 1e-4 between a fresh editor process and one that has already built other roads,
		//~ while the gathered spline input is bit-identical -- so the drift is manufactured somewhere between the two.
		//~ Only two steps sit in that gap: sampling the spline into contours, and inserting those contours (with
		//~ snapping and intersection splitting). Hashing the points AS HANDED IN separates them: this digest moving
		//~ means the sampling drifts; this digest holding while graphVx moves means the arrangement does.
		//~
		//~ Seeded with the FNV-1a offset basis so an empty build hashes to the same value the fingerprint prints for
		//~ any other empty sequence.
		uint64 SampleDigestSequential = 0xcbf29ce484222325ull;
		uint64 SampleDigestCommutative = 0;
		int32  SampleDigestCount = 0;

		//~ -----------------------------------------------------------------------------------------------------
		//~ Derived lookups. Not inputs and not outputs -- answers to questions asked once per vertex or per
		//~ triangle by passes that would otherwise each re-derive them by linear scan. Both are built by the
		//~ build stage that produces the data they summarise, and both are pure functions of it, so a pass that
		//~ mutates Boundaries or a polygon's TrianglesIDs must rebuild the matching one.

		/** Set for every VID that appears in any Boundaries edge. Built by BuildBoundaryVertexIndex(). */
		TBitArray<> bBoundaryVertex;

		/** Set for every TID some polygon claimed. Built by BuildClaimedTriangleIndex(). */
		TBitArray<> bClaimedTriangle;

		/** Call after Boundaries is final. IsBoundaryVertex() answers from a linear scan until this runs, which
		 *  is correct but O(boundary edges) per call -- and its callers ask once per neighbour per vertex. */
		void BuildBoundaryVertexIndex();

		/** Call after every polygon has claimed its triangles. */
		void BuildClaimedTriangleIndex();

		/** A triangle no polygon claimed at all -- a gap left inside a junction. Requires the index. */
		bool IsTriangleClaimed(int TID) const;

		void AddDebugLines(const TArray<FIndex2i>& InBoundaries, const FColor& Color, float Thickness);
		bool IsBoundaryVertex(int VID) const;
		bool FindRayIntersection(const FVector2D& Point, FHitResult& HitOut) const;

		/** True when Point (XY) lies on the generated surface (within TolCm of the nearest triangle). Used to clip
		 *  feature-line sweeps (marks / curbs) to the road, so a marking that overhangs the mesh is not drawn. */
		bool IsInsideMesh(const FVector2D& Point, double TolCm) const;

		/**
		 * Rebuilds vertex normals from the current Vertices3d + Triangles (optionally CotanSmoothing the
		 * Z first), then (optionally) rebuilds the Spatial AABB tree. Pure geometry — never touches UWorld,
		 * so it is safe both on the op's background thread and on the game thread (e.g. after the
		 * Snap to Ground line-trace pass overrides per-vertex Z). Behaviour matches the inline code that
		 * previously lived at the end of FRoadTriangulationOp::CalculateResult().
		 *
		 * The cotan solver NEVER moves the silhouette — it solves for interior vertices only and copies the
		 * boundary back from its input, with no option either way. Vertex heights on the road outline are
		 * therefore always exactly as authored; SeamSmoothing is about the INTERIOR.
		 */
		void FinalizeVertexGeometry(bool bCotanSmoothZ, float SmoothSpeed, float Smoothness,
		                            const FRoadSeamSmoothing& SeamSmoothing,
		                            bool bRebuildSpatial, FProgressCancel* Progress = nullptr);

	private:
		/**
		 * PRIVATE, because const did not reach it. TUniquePtr::operator->() const hands back a NON-const
		 * FArrangement2d*, so `const FRoadTriangulationData&` -- what a polygon's Owner holds, what every layer
		 * op holds as TSharedPtr<const ...>, what every diagnostic holds -- did not stop a write to the graph.
		 * Every other write into this struct is caught by const; this one was not, and it was not theoretical:
		 * FDriveSurfaceOp and FDecalsOp each bound a live NON-const FDynamicGraph2d& out of a const build, on
		 * every build, because `auto&` gave them one for the asking.
		 *
		 * THREE TYPES MAY WRITE, ONE PER PHASE, and this list is the answer to "who". A fourth entry needs a new
		 * PHASE, not a new caller: a friend added because some function wants to write is GetMutableArrangement()
		 * with extra steps, which is the thing this is here to refuse.
		 *
		 * What it makes impossible, concretely -- each of these used to be a silent corruption:
		 *   - an Insert after Close(): Vertices3d ends up short of MaxVertexID, read out of bounds three stages later;
		 *   - a SplitEdgeAtPoint after CompleteArrangement: every recovered VID chain, FeatureLineWeldedPaths and
		 *     the cap-edge adjacency go stale while still looking well-formed;
		 *   - an edge added during densification: FRoadSurfacePointSink's segment index is a one-shot snapshot, so
		 *     a generated vertex can land on a constrained edge, FDelaunay2 then drops one of the coincident pair,
		 *     and the winding fill leaks -- announced only as "N of M constrained edges were NOT inserted".
		 *
		 * NOT CLOSED, and deliberately not overclaimed: `Polygons` launders const in exactly the same way
		 * (FRoadSurfacePointSink writes InteriorSampleVIDs through it). Same hole, same fix, separate change.
		 */
		TUniquePtr<MetaRoad::FArrangement2d> Arrangement;

		friend class  FRoadArrangementBuilder;  // SETUP + OPEN: creates it, inserts, conditions, Close() sizes Vertices3d
		friend struct FRoadCompletionSink;      // COMPLETION:   tags existing edges -- adds no vertex, no edge
		friend class  FRoadSurfacePointSink;    // DENSITY:      appends ISOLATED vertices -- adds no edge
	};
}
