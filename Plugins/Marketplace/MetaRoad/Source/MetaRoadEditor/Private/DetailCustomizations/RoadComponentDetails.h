/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "IDetailCustomization.h"
#include "Templates/SharedPointer.h"

class IDetailLayoutBuilder;

/**
 * FRoadComponentDetails
 *
 * The SubGroup editor shared by EVERY IRoadComponent implementation (road splines, magnetic splines and
 * their leaves, crosswalks — and anything added later): an editable text field plus a dropdown of the
 * sub-group names already in use on the owning actor(s), so a name is picked rather than retyped.
 *
 * Registered automatically by FMetaRoadEditorModule::RegisterDetailCustomizations for each class that
 * INTRODUCES IRoadComponent — see the comment there for why it must not also be registered on subclasses.
 * Supports multi-selection: the property handle writes to every selected component in one transaction.
 */
class FRoadComponentDetails : public IDetailCustomization
{
public:
	/** Makes a new instance of this detail layout class for a specific detail view requesting it */
	static TSharedRef<IDetailCustomization> MakeInstance();

	/** IDetailCustomization interface */
	virtual void CustomizeDetails(IDetailLayoutBuilder& DetailBuilder) override;
};
