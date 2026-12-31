#pragma once

#include "Schema/DreamFXSettings.h"

namespace UE::DreamFX { struct FValue; }
namespace UE::DreamFX::Editor { struct FStackAddress; }

namespace UE::DreamFX::Editor::SettingsRecords
{
	bool Matches(const FProperty* Property, ESettingKind Kind);
	void Describe(const FSettingMapping& Field, const TSharedRef<FJsonObject>& Row);
	bool Lower(const FSettingMapping& Field, const FValue& Source, TSharedPtr<FJsonValue>& Out, FString& Error);
	bool Render(const FSettingMapping& Field, const TSharedPtr<FJsonValue>& Value, FString& Out, FString& Error);
	/** Apply using the normal Niagara adapter, then check nested records on the owner. */
	bool Apply(const FStackAddress& Address, bool bSystemScope, const FString& Json, TArray<FString>& Errors);
	bool NeedsFullPlatform(const TSharedPtr<FJsonObject>& Settings);
}
