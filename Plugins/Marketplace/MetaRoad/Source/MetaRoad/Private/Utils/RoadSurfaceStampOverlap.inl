// Copyright (c) 2026 Ivan Zhukov. All Rights Reserved. Email: ivzhuk7@gmail.com
//
// Overlap resolution for RoadSurfaceStamp.cpp. Kept in its own file because it is the ONE part of the stamp
// that talks to Clipper, and the separation is the reminder: the per-triangle clip must never route through
// it. Clipper normalises each call to that call's own bounding box, which is harmless here — one call, one
// box, every input sharing it — and is exactly what would put a hairline between two fragments if it were
// used per (road triangle, region) pair.

namespace StampInternal
{
	/** A region after overlap resolution, still pointing back at the input it came from. */
	struct FResolvedRegion
	{
		TArray<FVector2D> Outer;
		TArray<TArray<FVector2D>> Holes;
		FVector2D UAxis = FVector2D(1.0, 0.0);

		/** Index into the CALLER's regions, which is what FRoadSurfacePatchMesh::TriangleRegion carries. */
		int32 SourceIndex = 0;
	};

	UE::Geometry::FPolygon2d ToPolygon(const TArray<FVector2D>& Ring)
	{
		UE::Geometry::FPolygon2d Polygon;
		for (const FVector2D& V : Ring)
		{
			Polygon.AppendVertex(FVector2d(V.X, V.Y));
		}
		return Polygon;
	}

	UE::Geometry::FGeneralPolygon2d ToGeneralPolygon(const FRoadSurfaceRegion& Region, int32& OutRefusedHoles)
	{
		UE::Geometry::FGeneralPolygon2d General(ToPolygon(Region.Outer));
		for (const TArray<FVector2D>& Hole : Region.Holes)
		{
			if (Hole.Num() < 3)
			{
				continue;
			}
			// Checked, and the refusal COUNTED rather than swallowed: a hole the library rejects means the
			// polygon is solid exactly where the caller drew a void, which is the one failure this conversion
			// can produce and the only one worth a number.
			if (!General.AddHole(ToPolygon(Hole), /*bCheckContainment=*/true, /*bCheckOrientation=*/true))
			{
				++OutRefusedHoles;
			}
		}
		return General;
	}

	void AppendResolved(const UE::Geometry::FGeneralPolygon2d& General, const FVector2D& UAxis,
	                    int32 SourceIndex, TArray<FResolvedRegion>& Out)
	{
		if (General.GetOuter().VertexCount() < 3)
		{
			return;
		}

		FResolvedRegion& Region = Out.AddDefaulted_GetRef();
		Region.UAxis = UAxis;
		Region.SourceIndex = SourceIndex;

		// Back to the module's own convention on the way out — outer counter-clockwise, holes clockwise —
		// so the triangulator downstream sees what FRoadSurfaceRegion promises whatever Clipper handed back.
		UE::Geometry::FPolygon2d Outer = General.GetOuter();
		if (Outer.IsClockwise())
		{
			Outer.Reverse();
		}
		for (const FVector2d& V : Outer.GetVertices())
		{
			Region.Outer.Add(FVector2D(V.X, V.Y));
		}

		for (const UE::Geometry::FPolygon2d& HoleIn : General.GetHoles())
		{
			UE::Geometry::FPolygon2d Hole = HoleIn;
			if (!Hole.IsClockwise())
			{
				Hole.Reverse();
			}
			TArray<FVector2D>& Ring = Region.Holes.AddDefaulted_GetRef();
			for (const FVector2d& V : Hole.GetVertices())
			{
				Ring.Add(FVector2D(V.X, V.Y));
			}
		}
	}

	FBox2D RegionBounds2D(const TArray<FVector2D>& Ring)
	{
		FBox2D Bounds(ForceInit);
		for (const FVector2D& V : Ring)
		{
			Bounds += V;
		}
		return Bounds;
	}

	/**
	 * Turns the caller's regions into the ones that will actually be stamped.
	 *
	 * Cut is the default because it is the only mode that keeps BOTH identities while leaving no coincident
	 * coplanar sheet. Later wins, which matches how a scatter reads: the last patch placed is the one on top.
	 */
	void ResolveOverlaps(TConstArrayView<FRoadSurfaceRegion> Regions,
	                     ERoadSurfaceOverlapMode Mode,
	                     TArray<FResolvedRegion>& Out,
	                     int32& OutRefusedHoles)
	{
		using namespace UE::Geometry;

		Out.Reset();
		OutRefusedHoles = 0;

		if (Mode == ERoadSurfaceOverlapMode::Keep)
		{
			for (int32 i = 0; i < Regions.Num(); ++i)
			{
				FResolvedRegion& Region = Out.AddDefaulted_GetRef();
				Region.Outer = Regions[i].Outer;
				Region.Holes = Regions[i].Holes;
				Region.UAxis = Regions[i].UAxis;
				Region.SourceIndex = i;
			}
			return;
		}

		TArray<FGeneralPolygon2d> Generals;
		TArray<FBox2D> Bounds;
		Generals.Reserve(Regions.Num());
		Bounds.Reserve(Regions.Num());
		for (const FRoadSurfaceRegion& Region : Regions)
		{
			if (Region.Outer.Num() < 3)
			{
				Generals.AddDefaulted();
				Bounds.Add(FBox2D(ForceInit));
				continue;
			}
			Generals.Add(ToGeneralPolygon(Region, OutRefusedHoles));
			Bounds.Add(RegionBounds2D(Region.Outer));
		}

		if (Mode == ERoadSurfaceOverlapMode::Union)
		{
			TArray<FGeneralPolygon2d> Merged;
			if (!PolygonsUnion(Generals, Merged, /*bCopyInputOnFailure=*/true))
			{
				// The union failed; the copy fallback left the inputs, which is Keep. Say nothing here — the
				// caller sees the same regions it passed and nothing silently vanished.
			}
			for (int32 i = 0; i < Merged.Num(); ++i)
			{
				// The merged piece has no axis of its own. The first input whose bounds it touches lends its
				// one, which is exact for the ordinary case (one patch, nothing merged) and arbitrary but
				// stable for a genuine merge.
				FVector2D UAxis(1.0, 0.0);
				const FBox2D MergedBounds = RegionBounds2D(
					[&Merged, i]
					{
						TArray<FVector2D> Ring;
						for (const FVector2d& V : Merged[i].GetOuter().GetVertices())
						{
							Ring.Add(FVector2D(V.X, V.Y));
						}
						return Ring;
					}());
				for (int32 j = 0; j < Regions.Num(); ++j)
				{
					if (Bounds[j].bIsValid && MergedBounds.Intersect(Bounds[j]))
					{
						UAxis = Regions[j].UAxis;
						break;
					}
				}
				AppendResolved(Merged[i], UAxis, i, Out);
			}
			return;
		}

		// Cut: subtract everything placed after this region. Only the ones whose bounds actually meet it —
		// a scatter's patches overlap rarely, so this stays linear in practice while the worst case is the
		// quadratic it has to be.
		for (int32 i = 0; i < Regions.Num(); ++i)
		{
			if (Regions[i].Outer.Num() < 3)
			{
				continue;
			}

			TArray<FGeneralPolygon2d> Later;
			for (int32 j = i + 1; j < Regions.Num(); ++j)
			{
				if (Regions[j].Outer.Num() >= 3 && Bounds[i].bIsValid && Bounds[j].bIsValid
					&& Bounds[i].Intersect(Bounds[j]))
				{
					Later.Add(Generals[j]);
				}
			}

			if (Later.IsEmpty())
			{
				AppendResolved(Generals[i], Regions[i].UAxis, i, Out);
				continue;
			}

			TArray<FGeneralPolygon2d> Remaining;
			if (!PolygonsDifference({ Generals[i] }, Later, Remaining))
			{
				// The difference failed. Keeping the region whole is the safe reading: a patch that is too
				// big is visible, a patch silently deleted is not.
				AppendResolved(Generals[i], Regions[i].UAxis, i, Out);
				continue;
			}

			for (const FGeneralPolygon2d& Piece : Remaining)
			{
				AppendResolved(Piece, Regions[i].UAxis, i, Out);
			}
		}
	}
}
