/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/MetaRoadBuildSettingsBase.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MetaRoadBuildSettingsBase)

#if WITH_EDITOR
void UMetaRoadBuildSettingsBase::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// THE MEMBER PROPERTY, not the leaf, and that is what lets a setting live inside a STRUCT.
	//
	// The subscriber matches rebuild tags with Property.HasMetaData(Tag) (FRoadComputePipeline::
	// HandlePropertyModified). For a struct member the panel reports the leaf in `Property` and the class's own
	// property in `MemberProperty` -- so broadcasting the leaf hands over a property carrying no tag at all,
	// and the layer simply never rebuilds. Silent: the value changes, the panel looks right, and the mesh does
	// not move until something else invalidates the road.
	//
	// For a plain property the two are the same object, so nothing else changes. MemberProperty can be null
	// when the event is synthesised rather than raised by the details panel.
	const FProperty* Changed = PropertyChangedEvent.MemberProperty
		? PropertyChangedEvent.MemberProperty
		: PropertyChangedEvent.Property;
	OnModified.Broadcast(this, const_cast<FProperty*>(Changed));
}
#endif
