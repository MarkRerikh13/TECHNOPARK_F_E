/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "PolylineRecovery.h"

#include <limits>
#include <queue>

namespace MetaRoad
{

// @param Adj - Assuming graph representation as adjacency list {neighbor, weight}. See https://en.wikipedia.org/wiki/Adjacency_list
static TArray<int> Dijkstra(const TMap<int, TArray<TPair<int, double>>>& Adj, int Source, int Destination)
{
	TMap<int, double> dist;
	TMap<int, int> parent; // Store parent for path reconstruction

	for (auto& [Key, Value] : Adj)
	{
		dist.Add(Key, std::numeric_limits<double>::max());
		parent.Add(Key, -1);
	}

	std::priority_queue<std::pair<double, int>, std::vector<std::pair<double, int>>, std::greater<std::pair<double, int>>> pq;

	dist[Source] = 0.0;
	pq.push({ 0.0, Source });

	while (!pq.empty())
	{
		double d = pq.top().first;
		int u = pq.top().second;
		pq.pop();

		if (d > dist[u]) continue; // Already found a shorter path

		for (const auto& edge : Adj[u])
		{
			int v = edge.Key;
			double weight = edge.Value;

			if (dist[u] + weight < dist[v])
			{
				dist[v] = dist[u] + weight;
				parent[v] = u; // Update parent
				pq.push({ dist[v], v });
			}
		}
	}

	// Reconstruct the path
	TArray<int> Path;
	int currentNode = Destination;
	while (currentNode != -1 && currentNode != Source) // Stop if no path or reached source
	{
		Path.Insert(currentNode, 0); // Add to front for correct order
		currentNode = parent[currentNode];
	}
	if (currentNode == Source)  // If source was reached
	{
		Path.Insert(Source, 0);
	}
	else
	{
		// No path found (destination unreachable from source)
		return {}; // Return empty path
	}

	return Path;
}

bool FindPolyline(const FDynamicGraph2d& Graph, const FLineInfo& LineInfo, TArray<int>& VIDs)
{
	if (LineInfo.VID_B == -1 && Graph.IsVertex(LineInfo.VID_A))
	{
		VIDs.Add(LineInfo.VID_A);
		return true;
	}

	TMap<int, TArray<TPair<int, double>>> Adj;
	for (int EID : Graph.EdgeIndices())
	{
		if (Graph.HasPolylineID(EID, LineInfo.PID))
		{
			const auto& Edge = Graph.GetEdgeRef(EID);
			double Len = Graph.GetEdgeSegment(EID).Length();
			Adj.FindOrAdd(Edge.A).Add({ Edge.B, Len });
			Adj.FindOrAdd(Edge.B).Add({ Edge.A, Len });
		}
	}

	if (!Adj.Contains(LineInfo.VID_A))
	{
		return false;
	}

	if (!Adj.Contains(LineInfo.VID_B))
	{
		return false;
	}

	if (LineInfo.IsLoop())
	{
		auto& NodeA = Adj[LineInfo.VID_A];
		for (auto& Edge: NodeA)
		{
			auto AdjCpy = Adj;
			AdjCpy[LineInfo.VID_A].RemoveAll([&Edge](const TPair<int, double>& It)
			{
				return It.Key == Edge.Key;
			});
			AdjCpy[Edge.Key].RemoveAll([&LineInfo](const TPair<int, double>& It)
			{
				return It.Key == LineInfo.VID_A;
			});
			VIDs = Dijkstra(AdjCpy, LineInfo.VID_A, Edge.Key);
			if (VIDs.Num() > 0)
			{
				VIDs.Add(LineInfo.VID_A);
				return true;
			}
		}
	}
	else
	{
		VIDs = Dijkstra(Adj, LineInfo.VID_A, LineInfo.VID_B);
	}

	return VIDs.Num() > 0;
}

} // namespace MetaRoad
