/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Components/RoadSplineComponent.h"
// GetThreeVectors() below calls OpUtils::AngleBetweenNormals. Without this the header only compiles for a
// translation unit that happened to include OpUtils first, which every existing consumer does -- so the
// omission was invisible until something included this header on its own.
#include "MetaRoadMeshBuild/Utils/OpUtils.h"

namespace MetaRoad
{
	/** How TryAppend is asking two polylines to be joined: which end of which one meets which.
	 *  There is deliberately no "both reversed" mode -- TryAppend never needs it, because reversing BOTH sides
	 *  of a join is the same join as Normal seen from the other direction. It existed, was handled here, and
	 *  was unreachable from every caller. */
	enum class EAppendMode
	{
		Normal,
		OtherRevers,
		SelfRevers
	};

	/*
	 * TRoadLanePolyline
	 */
	template <typename TPosition, typename TSelf>
	struct TRoadLanePolyline
	{

		TRoadLanePolyline() = default;
		TRoadLanePolyline(const TArray<TPosition>& Vertices)
			: Vertices(Vertices)
		{
		}

		TRoadLanePolyline(TArray<TPosition>&& Vertices)
			: Vertices(MoveTemp(Vertices))
		{
		}

		virtual ~TRoadLanePolyline() {}

		const TPosition& operator[] (int i) const
		{
			return Vertices[i];
		}

		inline TPosition& operator[] (int i)
		{
			return Vertices[i];
		}

		inline int Num() const { return Vertices.Num(); }

		virtual bool CanAppend(const TSelf& Other, EAppendMode AppendMode, double Tolerance) const
		{
			// Every branch reads a second vertex from each side (Vertices[1] / Vertices[Num-2] and the Other twins) to
			// take a direction, so both polylines need >= 2 vertices. Callers only ever insert >= 2-vertex runs today,
			// but guard it so a degenerate 1-vertex polyline returns "don't append" instead of reading out of bounds.
			if (Vertices.Num() < 2 || Other.Vertices.Num() < 2)
			{
				return false;
			}
			if (AppendMode == EAppendMode::Normal)
			{
				double Dist = FVector::Distance(Vertices.Last().Location, Other.Vertices[0].Location);
				if (FMath::IsNearlyZero(Dist, Tolerance))
				{
					const auto DirA = (Vertices[Vertices.Num() - 1].Location - Vertices[Vertices.Num() - 2].Location).GetSafeNormal();
					const auto DirB = (Other.Vertices[1].Location - Other.Vertices[0].Location).GetSafeNormal();
					if ((DirA | DirB) > 0) 
					{
						return true;
					}
				}
			}
			else if (AppendMode == EAppendMode::OtherRevers)
			{
				double Dist = FVector::Distance(Vertices.Last().Location, Other.Vertices.Last().Location);
				if (FMath::IsNearlyZero(Dist, Tolerance))
				{
					const auto DirA = (Vertices[Vertices.Num() - 1].Location - Vertices[Vertices.Num() - 2].Location).GetSafeNormal();
					const auto DirB = (Other.Vertices[Other.Vertices.Num() - 2].Location - Other.Vertices[Other.Vertices.Num() - 1].Location).GetSafeNormal();
					if ((DirA | DirB) > 0)
					{
						return true;
					}
				}
			}
			else if (AppendMode == EAppendMode::SelfRevers)
			{
				double Dist = FVector::Distance(Vertices[0].Location, Other.Vertices[0].Location);
				if (FMath::IsNearlyZero(Dist, Tolerance))
				{
					const auto DirA = (Vertices[0].Location - Vertices[1].Location).GetSafeNormal();
					const auto DirB = (Other.Vertices[1].Location - Other.Vertices[0].Location).GetSafeNormal();
					if ((DirA | DirB) > 0)
					{
						return true;
					}
				}
			}
			return false;
		};

		virtual void Append(TArray<TPosition>&& Other)
		{
			Vertices.RemoveAt(Vertices.Num() - 1, EAllowShrinking::No);
			Vertices.Append(MoveTemp(Other));
		};

		virtual void Reverse()
		{
			Algo::Reverse(Vertices);
		}

		TArray<TPosition> Vertices;
	};


	/*
	 * TRoadLanePolylineArrangement
	 */
	template <typename TPolyline>
	struct TRoadLanePolylineArrangement
	{
		virtual ~TRoadLanePolylineArrangement() {}

		TArray<TPolyline> Polylines;

		void Insert(TPolyline&& Polyline, double Tolerance)
		{
			if (Polylines.Num() == 0)
			{
				Polylines.Add(MoveTemp(Polyline));
				return;
			}

			const int AppendIndex = TryAppend(MoveTemp(Polyline), INDEX_NONE, Tolerance);
			if (AppendIndex != INDEX_NONE)
			{
				const int AppendIndex2 = TryAppend(MoveTemp(Polylines[AppendIndex]), AppendIndex, Tolerance);
				if (AppendIndex2 != INDEX_NONE)
				{
					Polylines.RemoveAt(AppendIndex);
				}
			}
			else
			{
				Polylines.Add(MoveTemp(Polyline));
			}
		}

		int TryAppend(TPolyline&& Polyline, int SkipIndex, double Tolerance)
		{
			for (int i = 0; i < Polylines.Num(); ++i)
			{
				if (i == SkipIndex)
				{
					continue;
				}
				auto& It = Polylines[i];
				if (It.CanAppend(Polyline, EAppendMode::Normal, Tolerance))
				{
					It.Append(MoveTemp(Polyline.Vertices));
					return i;
				}
				else if (It.CanAppend(Polyline, EAppendMode::OtherRevers, Tolerance))
				{
					Polyline.Reverse();
					It.Append(MoveTemp(Polyline.Vertices));
					return i;
				}
				else if (Polyline.CanAppend(It, EAppendMode::Normal, Tolerance))
				{
					Polyline.Append(MoveTemp(It.Vertices));
					It.Vertices = MoveTemp(Polyline.Vertices);
					return i;
				}
				else if (Polyline.CanAppend(It, EAppendMode::SelfRevers, Tolerance))
				{
					Polyline.Reverse();
					Polyline.Append(MoveTemp(It.Vertices));
					It.Vertices = MoveTemp(Polyline.Vertices);
					return i;
				}
			}
			return INDEX_NONE;
		}
	};

	template <typename TPosition>
	void GetThreeVectors(const TArray<TPosition>& Vertices, int Index, FVector& OutRightVector, FVector& OutUpVector, FVector& OutForwardVector, double& OutSinA)
	{
		check(Vertices.Num() > 1);

		OutUpVector = Vertices[Index].Quat.GetUpVector();

		if (Index == 0)
		{
			auto& PtB = Vertices[Index].Location;
			auto& PtC = Vertices[Index + 1].Location;
			FVector ForwardVector1 = (PtC - PtB).GetSafeNormal();
			OutRightVector = FVector::CrossProduct(OutUpVector, ForwardVector1).GetSafeNormal();
			OutForwardVector = ForwardVector1;
			OutSinA = 1.0;

		}
		else if (Index == Vertices.Num() - 1)
		{
			auto& PtA = Vertices[Index - 1].Location;
			auto& PtB = Vertices[Index].Location;
			FVector ForwardVector0 = (PtB - PtA).GetSafeNormal();
			OutRightVector = FVector::CrossProduct(OutUpVector, ForwardVector0).GetSafeNormal();
			OutForwardVector = ForwardVector0;
			OutSinA = 1.0;
		}
		else
		{
			auto& PtA = Vertices[Index - 1].Location;
			auto& PtB = Vertices[Index].Location;
			auto& PtC = Vertices[Index + 1].Location;
			FVector ForwardVector0 = (PtB - PtA).GetSafeNormal();
			FVector ForwardVector1 = (PtC - PtB).GetSafeNormal();
			OutSinA = FMath::Sin(OpUtils::AngleBetweenNormals(-ForwardVector0, ForwardVector1) * 0.5);
			OutForwardVector = (ForwardVector0 + ForwardVector1).GetSafeNormal();

			//check(FMath::Abs(SinA) > 0.1);

			FVector RightVector0 = FVector::CrossProduct(OutUpVector, ForwardVector0).GetSafeNormal();
			FVector RightVector1 = FVector::CrossProduct(OutUpVector, ForwardVector1).GetSafeNormal();
			OutRightVector = (RightVector1 + RightVector0).GetSafeNormal();
		}
	}

} // MetaRoad
