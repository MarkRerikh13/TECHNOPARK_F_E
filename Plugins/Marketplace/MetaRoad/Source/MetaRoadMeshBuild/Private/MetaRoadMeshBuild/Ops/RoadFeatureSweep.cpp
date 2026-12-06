/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadFeatureSweep.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h" // FRoadTriangulationData::IsInsideMesh

namespace MetaRoad::FeatureSweep
{
	void ComputeOnMeshRuns(const FRoadTriangulationData& Data, const TArray<FVector2D>& Points2D, double TolCm,
		TArray<UE::Geometry::FIndex2i>& OutRuns)
	{
		OutRuns.Reset();

		const int32 N = Points2D.Num();
		int32 RunStart = INDEX_NONE;
		for (int32 i = 0; i < N; ++i)
		{
			const bool bOn = Data.IsInsideMesh(Points2D[i], TolCm);
			if (bOn && RunStart == INDEX_NONE)
			{
				RunStart = i;                          // open a run
			}
			else if (!bOn && RunStart != INDEX_NONE)
			{
				if (i - RunStart >= 2) { OutRuns.Add({ RunStart, i }); } // close it (drop single-station runs)
				RunStart = INDEX_NONE;
			}
		}
		if (RunStart != INDEX_NONE && N - RunStart >= 2)
		{
			OutRuns.Add({ RunStart, N });
		}
	}
}

TConstArrayView<int32> MetaRoad::FeatureSweep::GetPublishedChain(const FRoadTriangulationData& Data, int32 LineIndex)
{
	// A chain of fewer than two vertices is not a path -- treat it as "none" here so neither op has to remember
	// the >= 2 half of the test.
	if (!Data.FeatureLineWeldedPaths.IsValidIndex(LineIndex) || Data.FeatureLineWeldedPaths[LineIndex].Num() < 2)
	{
		return {};
	}
	return Data.FeatureLineWeldedPaths[LineIndex];
}
