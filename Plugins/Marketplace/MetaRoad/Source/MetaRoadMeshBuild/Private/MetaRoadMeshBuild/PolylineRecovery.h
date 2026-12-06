/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h" // FLineInfo
#include "MetaRoadMeshBuild/Geometry/DynamicGraph2.h"          // MetaRoad::FDynamicGraph2d

namespace MetaRoad
{
	/**
	 * Recover the ordered vertex chain of one inserted/tagged polyline from the FINAL arrangement graph, walking only
	 * the edges that carry LineInfo.PID (a Dijkstra over the PID-filtered adjacency). This is THE phase-1 recovery
	 * primitive of the FProceduralPolygon lifecycle: every subtype's OnCompleteArrangement funnels through it, and the
	 * chain it returns includes every crossing vertex later inserts split into the line -- which is how recovered
	 * boundaries hug the base mesh exactly.
	 *
	 * Single point (VID_B == -1): returns just VID_A. Loop (VID_A == VID_B): removes one incident edge at a time and
	 * routes back around, closing the ring. Open: plain shortest path VID_A -> VID_B.
	 */
	bool FindPolyline(const FDynamicGraph2d& Graph, const FLineInfo& LineInfo, TArray<int>& VIDs);
}
