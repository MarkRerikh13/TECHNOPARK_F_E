/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadSurfaceNoise.h"

namespace
{
	/**
	 * Where octave K starts, in that octave's own units.
	 *
	 * Without it every octave is the SAME noise merely scaled, so their features coincide at the world origin
	 * and stay correlated along the axes radiating from it -- a knot at (0,0) and self-similar streaks out of
	 * it. Offsetting each octave decorrelates them.
	 *
	 * Bounded to +/-4096 deliberately. FMath::PerlinNoise2D narrows its argument to float, so the offset is
	 * added to the scaled world position at full magnitude and eats mantissa bits the POSITION needs; a large
	 * offset would coarsen the field everywhere to buy decorrelation that 4096 already provides (the
	 * permutation table repeats every 256 units, so this is sixteen full periods).
	 */
	FVector2D OctaveOffset(int32 Seed, int32 OctaveIndex)
	{
		FRandomStream Stream(static_cast<int32>(HashCombine(GetTypeHash(Seed), GetTypeHash(OctaveIndex))));
		return FVector2D(Stream.FRandRange(-4096.0, 4096.0), Stream.FRandRange(-4096.0, 4096.0));
	}
}

double FRoadSurfaceNoiseField::Eval(const FVector2D& WorldXY) const
{
	const int32 NumOctaves = FMath::Clamp(Octaves, 1, 8);
	const double Lac = FMath::Max(Lacunarity, 1.01);
	const double Pers = FMath::Clamp(Persistence, 0.0, 1.0);

	double Wavelength = FMath::Max(Scale, 1.0);
	double Weight = 1.0;
	double Sum = 0.0;
	double WeightSum = 0.0;

	for (int32 K = 0; K < NumOctaves; ++K)
	{
		// EVERY OCTAVE IS ALSO ROTATED, and that is not decoration. Perlin noise is built on an axis-aligned
		// integer lattice and its value is exactly zero at every lattice POINT, so stacking octaves that share
		// that lattice keeps those zeros aligned and leaves a faint rectangular grid across the surface. On a
		// road -- whose own geometry is full of long straight edges running with and across the carriageway --
		// a grid like that reads as a defect in the mesh rather than as noise. A turn per octave leaves no two
		// lattices parallel; 37 degrees is simply a value with no small integer ratio to 90.
		const double Angle = FMath::DegreesToRadians(37.0 * K);
		const double CosA = FMath::Cos(Angle);
		const double SinA = FMath::Sin(Angle);

		const double X = (WorldXY.X * CosA - WorldXY.Y * SinA) / Wavelength;
		const double Y = (WorldXY.X * SinA + WorldXY.Y * CosA) / Wavelength;

		const FVector2D Offset = OctaveOffset(Seed, K);
		Sum += Weight * FMath::PerlinNoise2D(FVector2D(X + Offset.X, Y + Offset.Y));

		WeightSum += Weight;
		Weight *= Pers;
		Wavelength /= Lac;
	}

	// Normalised by the weights actually used, so the field spans [-1, 1] whatever the octave count and the
	// AMPLITUDE stays the one number that means centimetres -- add an octave and the road gains detail, not
	// height. Persistence 0 collapses to a single octave here rather than dividing by zero.
	return (WeightSum > 0.0) ? (Sum / WeightSum) : 0.0;
}

double FRoadSurfaceNoiseField::FinestWavelength() const
{
	const int32 NumOctaves = FMath::Clamp(Octaves, 1, 8);
	const double Lac = FMath::Max(Lacunarity, 1.01);
	return FMath::Max(Scale, 1.0) / FMath::Pow(Lac, static_cast<double>(NumOctaves - 1));
}
