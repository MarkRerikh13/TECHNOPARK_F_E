/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/Utils/MeshUtils.h"
#include "Algo/MaxElement.h"
#include "DynamicMeshEditor.h"
#include "DynamicMesh/MeshNormals.h"

void MeshUtils::AppendMesh(FDynamicMesh3& Dst, FDynamicMesh3& Src)
{
	Src.CompactInPlace();
	FDynamicMeshEditor MeshEditor(&Dst);
	FMeshIndexMappings IndexMaps;
	MeshEditor.AppendMesh(&Src, IndexMaps);
}

void MeshUtils::RecomputeNormals(FDynamicMesh3& Mesh, const TMap<int32, FVector3f>* SeamNormals)
{
	FMeshNormals::QuickComputeVertexNormals(Mesh);
	FMeshNormals::InitializeOverlayToPerVertexNormals(Mesh.Attributes()->PrimaryNormals(), true);
	FMeshNormals::QuickRecomputeOverlayNormals(Mesh);

	if (SeamNormals == nullptr || SeamNormals->IsEmpty())
	{
		return;
	}

	// LAST, and to the OVERLAY as well as the per-vertex channel. All three calls above derive a normal from
	// this mesh's own triangles; a seam vertex's neighbour surface is in a different mesh entirely, so the
	// agreed answer has to be written after them or it is immediately recomputed away. The overlay is what
	// ships -- WriteLayerMesh reads it -- and QuickRecomputeOverlayNormals has just refilled every element
	// from the geometry, so the per-vertex write alone would be invisible.
	for (const TPair<int32, FVector3f>& It : *SeamNormals)
	{
		if (Mesh.IsVertex(It.Key) && Mesh.HasVertexNormals())
		{
			Mesh.SetVertexNormal(It.Key, It.Value);
		}
	}
	if (FDynamicMeshNormalOverlay* Overlay = Mesh.Attributes()->PrimaryNormals())
	{
		for (int32 ElementID : Overlay->ElementIndicesItr())
		{
			if (const FVector3f* Normal = SeamNormals->Find(Overlay->GetParentVertex(ElementID)))
			{
				Overlay->SetElement(ElementID, *Normal);
			}
		}
	}
}

void MeshUtils::EnableDefaultAttributes(FDynamicMesh3& DynamicMesh, bool bNormals, bool bColors, bool bMaterialIDs, bool bTriangleGroups, int NumUVs)
{
	DynamicMesh.EnableAttributes();

	if (bTriangleGroups)
	{
		DynamicMesh.EnableTriangleGroups();
	}

	if (bNormals)
	{
		DynamicMesh.EnableVertexNormals(FVector3f::ZAxisVector);
	}

	if (bColors)
	{
		DynamicMesh.EnableVertexColors(FVector3f::ZeroVector);
		DynamicMesh.Attributes()->EnablePrimaryColors();
	}

	if (NumUVs)
	{
		DynamicMesh.EnableVertexUVs(FVector2f::Zero());
		DynamicMesh.Attributes()->SetNumUVLayers(NumUVs);
	}

	if (bMaterialIDs)
	{
		DynamicMesh.Attributes()->EnableMaterialID();
	}
}

TArray<int32> MeshUtils::GetGroupTries(const FDynamicMesh3& Mesh, int GroupID)
{
	TArray<int32> TIDs;
	TIDs.SetNum(0, EAllowShrinking::No);
	for (int32 TID = 0; TID < Mesh.MaxTriangleID(); ++TID)
	{
		if (Mesh.IsTriangle(TID) && Mesh.GetTriangleGroup(TID) == GroupID)
		{
			TIDs.Add(TID);
		}
	}
	return TIDs;
}

int MeshUtils::FindMeshSections(const FDynamicMesh3& Mesh, const TArray<int32>& TargetTIDs, TArray<int32>& OutSections)
{
	int32 MaxTID = 0;
	for (int32 TID : TargetTIDs)
	{
		MaxTID = FMath::Max(MaxTID, TID);
	}

	TArray<int32> TID2Section;
	TID2Section.SetNum(MaxTID + 1);
	for (int32& It : TID2Section) It = -1;
	for (int32 TID : TargetTIDs) TID2Section[TID] = 0;

	int32 SectionID = 0;
	for (int32 ProbeTID : TargetTIDs)
	{
		if (TID2Section[ProbeTID] == 0)
		{
			++SectionID;
			TID2Section[ProbeTID] = SectionID;

			bool bWasAdded = true;
			while (bWasAdded)
			{
				bWasAdded = false;
				for (int32 TID : TargetTIDs)
				{
					if (Mesh.IsTriangle(TID) && TID2Section[TID] == SectionID)
					{
						for (int j = 0; j < 3; ++j)
						{
							const int32 NeighbourTri = Mesh.GetTriNeighbourTris(TID)[j];
							if (NeighbourTri != -1 && NeighbourTri <= MaxTID && TID2Section[NeighbourTri] == 0)
							{
								TID2Section[NeighbourTri] = SectionID;
								bWasAdded = true;
							}
						}
					}
				}
			}
		}
	}


	OutSections.SetNum(TargetTIDs.Num());
	for (int i = 0; i < TargetTIDs.Num(); ++i)
	{
		OutSections[i] = TID2Section[TargetTIDs[i]] - 1;
	}

	return SectionID;
}

TSet<int> MeshUtils::GetAllGroups(const FDynamicMesh3& Mesh)
{
	TSet<int> Groups;
	for (int32 TID = 0; TID < Mesh.MaxTriangleID(); ++TID)
	{
		if (Mesh.IsTriangle(TID))
		{
			int GroupID = Mesh.GetTriangleGroup(TID);
			if (GroupID >= 0)
			{
				Groups.Add(GroupID);
			}
		}
	}
	return Groups;
}

double MeshUtils::GetGroupArea(const FDynamicMesh3& Mesh, int GroupID)
{
	double Area = 0;
	for (int32 TID = 0; TID < Mesh.MaxTriangleID(); ++TID)
	{
		if (Mesh.IsTriangle(TID) && Mesh.GetTriangleGroup(TID) == GroupID)
		{
			Area += Mesh.GetTriArea(TID);
		}
	}
	return Area;
}

TSet<int> MeshUtils::GetGroupNeighbours(const FDynamicMesh3& Mesh, int GroupID, const TArray<int32>& TIDs)
{
	TSet<int> NeighbourGroups;
	for (int32 TID : TIDs)
	{
		if (Mesh.IsTriangle(TID))
		{
			for (int j = 0; j < 3; ++j)
			{
				const int NeighbourTID = Mesh.GetTriNeighbourTris(TID)[j];
				if (NeighbourTID != FDynamicMesh3::InvalidID)
				{
					int NeighbourGroupID = Mesh.GetTriangleGroup(NeighbourTID);
					if (NeighbourGroupID != GroupID)
					{
						NeighbourGroups.Add(NeighbourGroupID);
					}
				}
			}
		}
	}
	return NeighbourGroups;
}

int MeshUtils::FindMinAreaGroupNeighbour(const FDynamicMesh3& Mesh, int GroupID, const TArray<int32>& TIDs)
{
	int MinNeighbourGroupID = -1;
	double MinNeighbourGroupArea = 0;
	for (int NeighbourGroupID : GetGroupNeighbours(Mesh, GroupID, TIDs))
	{
		double Area = GetGroupArea(Mesh, NeighbourGroupID);
		if (MinNeighbourGroupID == -1 || Area < MinNeighbourGroupArea)
		{
			MinNeighbourGroupID = NeighbourGroupID;
			MinNeighbourGroupArea = Area;
		}
	}
	return MinNeighbourGroupID;
}

void MeshUtils::ChangeGroup(FDynamicMesh3& Mesh, int OldGroupId, int NewGroupID)
{
	for (int32 TID = 0; TID < Mesh.MaxTriangleID(); ++TID)
	{
		if (Mesh.IsTriangle(TID))
		{
			int GroupID = Mesh.GetTriangleGroup(TID);
			if (GroupID == OldGroupId)
			{
				Mesh.SetTriangleGroup(TID, NewGroupID);
			}
		}
	}
}

void MeshUtils::MergeGroupByArea(FDynamicMesh3& Mesh, double MergeSectionsAreaThreshold)
{
	bool bWasChanged = true;
	while (bWasChanged)
	{
		bWasChanged = false;
		TSet<int> Groups = MeshUtils::GetAllGroups(Mesh);
		for (int GroupID : Groups)
		{
			const TArray<int32> TIDs = MeshUtils::GetGroupTries(Mesh, GroupID);
			if (MeshUtils::GetGroupArea(Mesh, GroupID) < MergeSectionsAreaThreshold)
			{
				const int NeighbourGroupID = MeshUtils::FindMinAreaGroupNeighbour(Mesh, GroupID, TIDs);
				if (NeighbourGroupID >= 0)
				{
					MeshUtils::ChangeGroup(Mesh, GroupID, NeighbourGroupID);
					bWasChanged = true;
					break;
				}
			}
		}
	}
}

int MeshUtils::SplitMeshGroupsBySections(FDynamicMesh3& Mesh)
{
	TSet<int> Groups = MeshUtils::GetAllGroups(Mesh);
	if (Groups.Num())
	{
		int MaxGroupID = *Algo::MaxElement(Groups);
		for (int GroupID : Groups)
		{
			TArray<int32> TIDs = MeshUtils::GetGroupTries(Mesh, GroupID);
			TArray<int32> Sections;
			int NumSections = MeshUtils::FindMeshSections(Mesh, TIDs, Sections);
			if (NumSections > 1)
			{
				for (int i = 0; i < TIDs.Num(); ++i)
				{
					int TID = TIDs[i];
					int NewGroupID = MaxGroupID + Sections[i] + 1;
					Mesh.SetTriangleGroup(TID, NewGroupID);
				}
			}
			MaxGroupID += NumSections + 1;
		}
		return MaxGroupID;
	}
	return -1;
}
