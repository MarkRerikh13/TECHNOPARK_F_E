/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h"

namespace MetaRoad
{
	/**
	 * HOW FAR THE BUILT SURFACE SITS ABOVE THE BASE MESH AT ONE VERTEX, AS ONE POLYGON SEES IT.
	 *
	 * The base mesh is street level EVERYWHERE — FSidewalksOp displaces its OWN layer along the vertex normal
	 * instead of raising the shared surface — so anything that samples the surface rather than a lane has to
	 * add this back or it reads street level under a 15 cm kerb and buries whatever it places.
	 *
	 * The rule is FSidewalksOp's, not a second copy of it: the polygon's HeightOffset at the vertex times the
	 * vertex's HeightScale. A ring host bakes its curb cut into HeightScale and the lane host bakes its own
	 * straight into HeightOffset, so multiplying is right for both and double-counts neither.
	 *
	 * WHICH POLYGON IS THE WHOLE SUBTLETY, and the max over every Info at the vertex — which this once did —
	 * is wrong. A kerb is a DISCONTINUITY: the vertex row shared by a driving lane and the pavement beside it
	 * carries 0 from one side and 15 cm from the other, and BOTH are correct. Maxing lifts that row for
	 * everybody; the driving lane's own triangles then interpolate it inward and its centre line comes back as
	 * a ramp — measured at exactly 7.5 cm across a 350 cm lane, constant along the road, i.e. every prop on the
	 * carriageway floating half a kerb. So the SAMPLED polygon's own Info wins, and the max survives only as
	 * the fallback for a corner that polygon does not own (a triangle straddling into a neighbour, a junction
	 * overlap), where it is the best available answer and still covers a vertex shared with a sidewalk spline.
	 *
	 * IT LIVES HERE BECAUSE IT HAS MORE THAN ONE CONSUMER, and they must not drift: the snapshot's lane
	 * polylines and its per-vertex lift channel (FRoadSnapshotOp), and the build-time surface source the
	 * ERoadSurfaceMode::Overlay stamp reads (FOverlaysOp) — which needs it for exactly the same reason the
	 * snapshot did, one build stage earlier. Two spellings of "how high is the kerb here" would disagree
	 * precisely where nobody looks: on a curb cut, or on a pavement whose Sidewalk Height varies along S.
	 */
	inline double ResolveVertexLift(const FRoadTriangulationData& Data, const FProceduralPolygon& Poly, int32 VID)
	{
		if (!Data.Vertices3d.IsValidIndex(VID))
		{
			return 0.0;
		}

		const FArrangementVertex3d& V = Data.Vertices3d[VID];

		double Lift = 0.0;
		if (const FRoadVertexInfo* Own = V.Infos.Find(&Poly))
		{
			Lift = Own->HeightOffset;
		}
		else
		{
			for (const TPair<const FProceduralPolygon*, FRoadVertexInfo>& It : V.Infos)
			{
				Lift = FMath::Max(Lift, It.Value.HeightOffset);
			}
		}
		return Lift * V.HeightScale;
	}
}
