/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Utils/RoadSurfaceStamp.h"

#include "RoadProjector.h"

#include "CompGeom/Delaunay2.h"
#include "Curve/GeneralPolygon2.h"
#include "Curve/PolygonIntersectionUtils.h"

namespace MetaRoad
{
namespace StampInternal
{
	/**
	 * An edge reduced to a canonical order, so an intersection against it is a pure function of the UNORDERED
	 * pair of endpoints.
	 *
	 * THIS IS THE WHOLE CRACK-AVOIDANCE MECHANISM, and it is worth a sentence because it looks like tidiness.
	 * Two road triangles sharing an edge store it in opposite winding, and so do two region triangles sharing
	 * a Delaunay edge. Computing a crossing from the edge AS STORED gives the two neighbours subtly different
	 * doubles for the same point — Cross(A-B, X-B) is not the bitwise negation of Cross(B-A, X-A), because the
	 * subtractions differ. Ordering the pair first makes both neighbours run identical arithmetic on identical
	 * inputs and produce the identical point, with no tolerance and no welding decision.
	 */
	struct FCanonicalEdge
	{
		FVector2D P;
		FVector2D Q;

		static FCanonicalEdge Make(const FVector2D& A, const FVector2D& B)
		{
			const bool bOrdered = (A.X < B.X) || (A.X == B.X && A.Y <= B.Y);
			return bOrdered ? FCanonicalEdge{A, B} : FCanonicalEdge{B, A};
		}

		/** Twice the signed area of (P, Q, X) — positive to the left of P->Q. */
		double Side(const FVector2D& X) const
		{
			return (Q.X - P.X) * (X.Y - P.Y) - (Q.Y - P.Y) * (X.X - P.X);
		}

		/** Where segment E crosses this edge's infinite line, given the two endpoints' Side values. */
		FVector2D CrossingWith(const FCanonicalEdge& E, double D0, double D1) const
		{
			const double Denom = D0 - D1;
			const double T = FMath::IsNearlyZero(Denom, UE_DOUBLE_SMALL_NUMBER) ? 0.0 : D0 / Denom;
			return E.P + (E.Q - E.P) * T;
		}
	};

	/** One region's boundary, flattened for the distance query. */
	struct FRegionBorder
	{
		TArray<FVector2D> Starts;
		TArray<FVector2D> Ends;

		void AddRing(const TArray<FVector2D>& Ring)
		{
			const int32 Num = Ring.Num();
			for (int32 i = 0; i < Num; ++i)
			{
				Starts.Add(Ring[i]);
				Ends.Add(Ring[(i + 1) % Num]);
			}
		}

		double DistanceTo(const FVector2D& X) const
		{
			double Best = TNumericLimits<double>::Max();
			for (int32 i = 0; i < Starts.Num(); ++i)
			{
				const FVector2D A = Starts[i];
				const FVector2D B = Ends[i];
				const FVector2D AB = B - A;
				const double LenSq = AB.SizeSquared();
				const double T = (LenSq > UE_DOUBLE_SMALL_NUMBER)
					? FMath::Clamp(FVector2D::DotProduct(X - A, AB) / LenSq, 0.0, 1.0)
					: 0.0;
				Best = FMath::Min(Best, FVector2D::Distance(X, A + AB * T));
			}
			return (Best == TNumericLimits<double>::Max()) ? 0.0 : Best;
		}
	};

	/** Signed area x2 of a ring; positive when counter-clockwise. */
	double SignedArea2(const TArray<FVector2D>& Ring)
	{
		double Sum = 0.0;
		const int32 Num = Ring.Num();
		for (int32 i = 0; i < Num; ++i)
		{
			const FVector2D& A = Ring[i];
			const FVector2D& B = Ring[(i + 1) % Num];
			Sum += A.X * B.Y - B.X * A.Y;
		}
		return Sum;
	}

	/**
	 * Welds vertices of ONE region by position, through a hash grid.
	 *
	 * PER REGION, never across: two abutting patches that shared a vertex would become one connected
	 * component and therefore one identity, which is exactly the merge this primitive exists to avoid.
	 *
	 * Three dimensions, not two: the kerb is a vertical discontinuity of some 15 cm and the two sides must
	 * stay apart.
	 *
	 * THE EPSILON IS LOAD-BEARING ACROSS A SCOPE SEAM, AND ONLY THERE — measured, because the first version of
	 * this comment claimed its whole range gave identical output and that is FALSE. Inside one scope the
	 * canonical edge ordering makes two copies of a shared vertex bit-identical, so any epsilon down to zero
	 * welds them. Two BUTT-JOINED SCOPES are two independent triangulations whose shared row merely COINCIDES,
	 * and their vertices are NOT bit-identical: mutating this comparison to exact equality leaves the seam as
	 * a stranded boundary through the middle of the patch, which MetaRoad.Surface.StampCrossesAScopeSeam
	 * measures at 200.0000 cm of border distance against 0.000000 cm here.
	 *
	 * It stays a fixed constant rather than a setting all the same: 1e-4 cm cannot bridge the 15 cm kerb it
	 * must not bridge, and nothing a user could type would be better informed than that.
	 */
	class FVertexWelder
	{
	public:
		explicit FVertexWelder(TArray<FVector>& InPositions)
			: Positions(InPositions)
		{
		}

		int32 Add(const FVector& P)
		{
			const FIntVector Cell = ToCell(P);
			for (int32 dx = -1; dx <= 1; ++dx)
			{
				for (int32 dy = -1; dy <= 1; ++dy)
				{
					for (int32 dz = -1; dz <= 1; ++dz)
					{
						const TArray<int32>* Bucket = Grid.Find(Cell + FIntVector(dx, dy, dz));
						if (!Bucket)
						{
							continue;
						}
						for (const int32 Index : *Bucket)
						{
							if (FVector::DistSquared(Positions[Index], P) <= EpsilonCm * EpsilonCm)
							{
								return Index;
							}
						}
					}
				}
			}

			const int32 NewIndex = Positions.Add(P);
			Grid.FindOrAdd(Cell).Add(NewIndex);
			return NewIndex;
		}

	private:
		static constexpr double EpsilonCm = 1.0e-4;

		FIntVector ToCell(const FVector& P) const
		{
			return FIntVector(
				FMath::FloorToInt32(P.X / EpsilonCm),
				FMath::FloorToInt32(P.Y / EpsilonCm),
				FMath::FloorToInt32(P.Z / EpsilonCm));
		}

		TArray<FVector>& Positions;
		TMap<FIntVector, TArray<int32>> Grid;
	};

	/**
	 * Triangulates one region into convex pieces.
	 *
	 * The house idiom: FDelaunay2 with the rings as constrained edges, filled by NON-ZERO WINDING so the
	 * clockwise holes subtract. Same call the road's own surface is built with.
	 *
	 * bValidateEdges is left at its default (true) and the result is CHECKED. A constrained edge that did not
	 * survive is not cosmetic here any more than it is in the build: the winding fill leaks across the gap and
	 * whole regions come out with the wrong winding, so the region silently loses area or gains it.
	 */
	template <typename RegionType>
	bool TriangulateRegion(const RegionType& Region,
	                       TArray<FVector2D>& OutVertices,
	                       TArray<UE::Geometry::FIndex3i>& OutTriangles)
	{
		using namespace UE::Geometry;

		OutVertices.Reset();
		OutTriangles.Reset();

		if (Region.Outer.Num() < 3)
		{
			return false;
		}

		TArray<FVector2d> Vertices;
		TArray<FIndex2i> Edges;

		auto AppendRing = [&Vertices, &Edges](const TArray<FVector2D>& Ring)
		{
			const int32 Base = Vertices.Num();
			for (const FVector2D& V : Ring)
			{
				Vertices.Add(FVector2d(V.X, V.Y));
			}
			for (int32 i = 0; i < Ring.Num(); ++i)
			{
				Edges.Add(FIndex2i(Base + i, Base + (i + 1) % Ring.Num()));
			}
		};

		AppendRing(Region.Outer);
		for (const TArray<FVector2D>& Hole : Region.Holes)
		{
			if (Hole.Num() >= 3)
			{
				AppendRing(Hole);
			}
		}

		FDelaunay2 Delaunay;
		if (!Delaunay.Triangulate(Vertices, Edges))
		{
			return false; // a constrained edge did not survive; see the note above — do not fill anyway
		}

		TArray<FIndex3i> Triangles;
		if (!Delaunay.GetFilledTriangles(Triangles, Edges, FDelaunay2::EFillMode::NonZeroWinding))
		{
			return false;
		}

		OutVertices.Reserve(Vertices.Num());
		for (const FVector2d& V : Vertices)
		{
			OutVertices.Add(FVector2D(V.X, V.Y));
		}
		OutTriangles = MoveTemp(Triangles);
		return !OutTriangles.IsEmpty();
	}

	/**
	 * Clips the road triangle by one region triangle. Convex against convex, so Sutherland-Hodgman is exact.
	 *
	 * SUBJECT IS THE ROAD TRIANGLE, and the direction matters. Clipping this way puts the road triangle's own
	 * corners into the output as the very same doubles its neighbour holds, so the two fragments meet there
	 * with nothing to reconcile. Clipping the other way round would produce those corners as line-line
	 * crossings, differently in each neighbour.
	 */
	void ClipTriangleByTriangle(const FVector2D (&Subject)[3], const FVector2D (&Clip)[3],
	                            TArray<FVector2D>& OutPolygon)
	{
		TArray<FVector2D, TInlineAllocator<8>> Current;
		Current.Append(Subject, 3);

		TArray<FVector2D, TInlineAllocator<8>> Next;

		for (int32 e = 0; e < 3 && Current.Num() > 0; ++e)
		{
			const FCanonicalEdge Edge = FCanonicalEdge::Make(Clip[e], Clip[(e + 1) % 3]);

			// Which side is inside is read off the opposite corner rather than assumed from a winding the
			// triangulator never promised.
			const double InsideSign = Edge.Side(Clip[(e + 2) % 3]);
			if (FMath::IsNearlyZero(InsideSign, UE_DOUBLE_SMALL_NUMBER))
			{
				continue; // degenerate clip triangle; the remaining edges still bound it
			}
			const double Orient = (InsideSign > 0.0) ? 1.0 : -1.0;

			Next.Reset();
			const int32 Num = Current.Num();
			for (int32 i = 0; i < Num; ++i)
			{
				const FVector2D& A = Current[i];
				const FVector2D& B = Current[(i + 1) % Num];

				const double DA = Edge.Side(A) * Orient;
				const double DB = Edge.Side(B) * Orient;
				const bool bAIn = (DA >= 0.0);
				const bool bBIn = (DB >= 0.0);

				if (bAIn)
				{
					Next.Add(A);
				}
				if (bAIn != bBIn)
				{
					// Canonical on BOTH sides: the crossing is a function of the two unordered edges only.
					const FCanonicalEdge SubjectEdge = FCanonicalEdge::Make(A, B);
					const double D0 = Edge.Side(SubjectEdge.P);
					const double D1 = Edge.Side(SubjectEdge.Q);
					Next.Add(Edge.CrossingWith(SubjectEdge, D0, D1));
				}
			}

			Current = Next;
		}

		OutPolygon.Reset();
		OutPolygon.Append(Current.GetData(), Current.Num());
	}
}

#include "RoadSurfaceStampOverlap.inl"

void FRoadSurfacePatchMesh::Reset()
{
	Positions.Reset();
	Triangles.Reset();
	TriangleRegion.Reset();
	UV0.Reset();
	BorderDistanceCm.Reset();
	AreaCm2 = 0.0;
	RequestedAreaCm2 = 0.0;
	NumDroppedFragments = 0;
	NumRefusedHoles = 0;
	NumTrianglesOutsideZBand = 0;
	NumTrianglesOutsideZoneFilter = 0;
	MinCandidateZ = 0.0;
	MaxCandidateZ = 0.0;
}

namespace
{
	/** IRoadSurfaceSource over a built snapshot's index. Four forwards and nothing else — the projector already
	 *  answers all four, kerb lift included (it bakes it into the corners at ingest). */
	class FProjectorSurfaceSource final : public IRoadSurfaceSource
	{
	public:
		explicit FProjectorSurfaceSource(const FRoadProjector& InProjector)
			: Projector(InProjector)
		{}

		virtual bool HasSurface() const override { return Projector.HasSurface(); }

		virtual void QueryTriangles(const FBox2D& Bounds, TArray<int32>& OutIndices) const override
		{
			Projector.QuerySurfaceTriangles(Bounds, OutIndices);
		}

		virtual void GetTriangle(int32 Index, FVector& A, FVector& B, FVector& C) const override
		{
			Projector.GetSurfaceTriangle(Index, A, B, C);
		}

		virtual const FRoadZoneType& GetZone(int32 Index) const override
		{
			return Projector.GetSurfaceTriangleZone(Index);
		}

	private:
		const FRoadProjector& Projector;
	};
}

bool StampRegionsOnRoadSurface(const FRoadProjector& Projector,
                               TConstArrayView<FRoadSurfaceRegion> Regions,
                               const FRoadSurfaceStampOptions& Options,
                               FRoadSurfacePatchMesh& Out)
{
	const FProjectorSurfaceSource Source(Projector);
	return StampRegionsOnRoadSurface(Source, Regions, Options, Out);
}

bool StampRegionsOnRoadSurface(const IRoadSurfaceSource& Surface,
                               TConstArrayView<FRoadSurfaceRegion> Regions,
                               const FRoadSurfaceStampOptions& Options,
                               FRoadSurfacePatchMesh& Out)
{
	using namespace StampInternal;
	using namespace UE::Geometry;

	Out.Reset();

	if (!Surface.HasSurface() || Regions.IsEmpty())
	{
		return false;
	}

	// Overlap is decided ONCE, in 2D, before a single road triangle is touched — one Clipper call per
	// region at most, each with its own bounding box, which is the only place that normalisation is safe.
	TArray<FResolvedRegion> Resolved;
	int32 RefusedHoles = 0;
	ResolveOverlaps(Regions, Options.OverlapMode, Resolved, RefusedHoles);
	Out.NumRefusedHoles = RefusedHoles;

	bool bAnyCandidate = false;
	TArray<int32> Candidates;
	TArray<FVector2D> RegionVertices;
	TArray<FIndex3i> RegionTriangles;
	TArray<FVector2D> Fragment;

	for (const FResolvedRegion& Region : Resolved)
	{
		const int32 RegionIndex = Region.SourceIndex;

		if (!TriangulateRegion(Region, RegionVertices, RegionTriangles))
		{
			continue;
		}

		// The RESOLVED area, not the caller's: a region cut back by a later one did not "lose" that area to
		// the road, it was never asked for. Measuring the input here would make every overlap look like a
		// patch that fell off the kerb.
		Out.RequestedAreaCm2 += FMath::Abs(SignedArea2(Region.Outer)) * 0.5;
		for (const TArray<FVector2D>& Hole : Region.Holes)
		{
			if (Hole.Num() >= 3)
			{
				Out.RequestedAreaCm2 -= FMath::Abs(SignedArea2(Hole)) * 0.5;
			}
		}

		FRegionBorder Border;
		Border.AddRing(Region.Outer);
		for (const TArray<FVector2D>& Hole : Region.Holes)
		{
			if (Hole.Num() >= 3)
			{
				Border.AddRing(Hole);
			}
		}

		// The UV frame: the region's own axis, its extent measured on the outer ring. A degenerate axis falls
		// back to world X rather than producing NaNs downstream.
		FVector2D UAxis = Region.UAxis;
		if (!UAxis.Normalize())
		{
			UAxis = FVector2D(1.0, 0.0);
		}
		const FVector2D VAxis(-UAxis.Y, UAxis.X);

		FBox2D RegionBounds(ForceInit);
		double MinU = TNumericLimits<double>::Max(), MaxU = -TNumericLimits<double>::Max();
		double MinV = TNumericLimits<double>::Max(), MaxV = -TNumericLimits<double>::Max();
		for (const FVector2D& V : Region.Outer)
		{
			RegionBounds += V;
			const double U = FVector2D::DotProduct(V, UAxis);
			const double W = FVector2D::DotProduct(V, VAxis);
			MinU = FMath::Min(MinU, U); MaxU = FMath::Max(MaxU, U);
			MinV = FMath::Min(MinV, W); MaxV = FMath::Max(MaxV, W);
		}
		const double SpanU = FMath::Max(MaxU - MinU, UE_DOUBLE_SMALL_NUMBER);
		const double SpanV = FMath::Max(MaxV - MinV, UE_DOUBLE_SMALL_NUMBER);

		Surface.QueryTriangles(RegionBounds, Candidates);
		if (Candidates.IsEmpty())
		{
			continue;
		}

		// Welded per region, so the identity channel below means what it says.
		FVertexWelder Welder(Out.Positions);

		for (const int32 CandidateIndex : Candidates)
		{
			// Zone BEFORE geometry: the cheapest rejection there is, and it has to come first or a patch
			// gets cut against ground it is not allowed on and the work is thrown away afterwards.
			if (!Options.ZoneTypeFilter.IsEmpty()
				&& !Options.ZoneTypeFilter.Contains(Surface.GetZone(CandidateIndex).GetName()))
			{
				++Out.NumTrianglesOutsideZoneFilter;
				continue;
			}

			FVector A, B, C;
			Surface.GetTriangle(CandidateIndex, A, B, C);

			const double MeanZ = (A.Z + B.Z + C.Z) / 3.0;
			if (!bAnyCandidate)
			{
				Out.MinCandidateZ = Out.MaxCandidateZ = MeanZ;
				bAnyCandidate = true;
			}
			else
			{
				Out.MinCandidateZ = FMath::Min(Out.MinCandidateZ, MeanZ);
				Out.MaxCandidateZ = FMath::Max(Out.MaxCandidateZ, MeanZ);
			}

			if (Options.bUseReferenceZ && FMath::Abs(MeanZ - Options.ReferenceZ) > Options.ReferenceZBandCm)
			{
				++Out.NumTrianglesOutsideZBand;
				continue;
			}

			const FVector2D A2(A), B2(B), C2(C);
			const double Denom = (B2.Y - C2.Y) * (A2.X - C2.X) + (C2.X - B2.X) * (A2.Y - C2.Y);
			if (FMath::IsNearlyZero(Denom, UE_DOUBLE_SMALL_NUMBER))
			{
				continue; // vertical sliver: no area in XY, so it can carry no patch
			}

			const FVector2D Subject[3] = {A2, B2, C2};

			for (const FIndex3i& RegionTri : RegionTriangles)
			{
				const FVector2D Clip[3] = {
					RegionVertices[RegionTri.A], RegionVertices[RegionTri.B], RegionVertices[RegionTri.C]};

				ClipTriangleByTriangle(Subject, Clip, Fragment);
				if (Fragment.Num() < 3)
				{
					continue;
				}

				// Height from the SOURCE triangle's own corners: exact, and already carrying that triangle's
				// kerb lift, so the step across a kerb survives without anything here knowing about kerbs.
				auto Emit = [&](const FVector2D& P) -> int32
				{
					const double U = ((B2.Y - C2.Y) * (P.X - C2.X) + (C2.X - B2.X) * (P.Y - C2.Y)) / Denom;
					const double V = ((C2.Y - A2.Y) * (P.X - C2.X) + (A2.X - C2.X) * (P.Y - C2.Y)) / Denom;
					const double W = 1.0 - U - V;
					const double Z = U * A.Z + V * B.Z + W * C.Z + Options.ZOffsetCm;

					const int32 Index = Welder.Add(FVector(P.X, P.Y, Z));
					if (Index >= Out.UV0.Num())
					{
						Out.UV0.SetNum(Index + 1);
						Out.BorderDistanceCm.SetNum(Index + 1);
						Out.UV0[Index] = FVector2D(
							(FVector2D::DotProduct(P, UAxis) - MinU) / SpanU,
							(FVector2D::DotProduct(P, VAxis) - MinV) / SpanV);
						Out.BorderDistanceCm[Index] = static_cast<float>(Border.DistanceTo(P));
					}
					return Index;
				};

				// Fan from vertex 0: the fragment is convex, so the fan is a valid triangulation of it.
				const int32 I0 = Emit(Fragment[0]);
				for (int32 k = 1; k + 1 < Fragment.Num(); ++k)
				{
					const FVector2D& P1 = Fragment[k];
					const FVector2D& P2 = Fragment[k + 1];

					const double Area2 = FMath::Abs(
						(P1.X - Fragment[0].X) * (P2.Y - Fragment[0].Y) -
						(P2.X - Fragment[0].X) * (P1.Y - Fragment[0].Y));
					if (Area2 * 0.5 < Options.MinFragmentAreaCm2)
					{
						++Out.NumDroppedFragments;
						continue;
					}

					const int32 I1 = Emit(P1);
					const int32 I2 = Emit(P2);
					if (I0 == I1 || I1 == I2 || I2 == I0)
					{
						++Out.NumDroppedFragments;
						continue; // the weld collapsed it; a degenerate triple is not a triangle
					}

					Out.Triangles.Add(FIntVector(I0, I1, I2));
					Out.TriangleRegion.Add(RegionIndex);
					Out.AreaCm2 += Area2 * 0.5;
				}
			}
		}
	}

	// Both per-vertex channels are grown by Emit at the moment the welder allocates a vertex, so they cannot
	// drift from Positions — a fragment dropped after its first vertex was emitted keeps the vertex and its
	// two entries alike. Asserted at the boundary rather than hoped for.
	check(Out.UV0.Num() == Out.Positions.Num());
	check(Out.BorderDistanceCm.Num() == Out.Positions.Num());

	return !Out.Triangles.IsEmpty();
}
}
