#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class FJsonValue;
class FProperty;

namespace UE::DreamFX::Editor
{
	enum class ESettingOwner : uint8 { System, Emitter, Handle };
	enum class ESettingKind : uint8 { Bool, Integer, Float, Enum, Box, EffectType, Mask, PlatformSet, SystemOverrides, EmitterOverrides };
	enum class ESettingAccess : uint8 { RoundTrip, ReadOnly, GenerateOnly };

	/** One Settings spelling and the field it owns. No implicit fallback to a UPROPERTY name. */
	struct FSettingMapping
	{
		const TCHAR* SourceName;
		const TCHAR* PropertyName;
		ESettingOwner Owner;
		ESettingKind Kind;
		/** Null-terminated pairs of source spelling and native enum token. */
		const TCHAR* const* ValueAliases = nullptr;
		/** Writing this field also enables that property unless its value was declared explicitly. */
		const TCHAR* CompanionBool = nullptr;
		ESettingAccess Access = ESettingAccess::RoundTrip;
		/** A newly supported property may already hold an artist edit in a legacy package. */
		bool bReviewImplicitReset = false;

		bool IsRecord() const { return Kind == ESettingKind::PlatformSet || IsOverrides(); }
		bool IsOverrides() const { return Kind == ESettingKind::SystemOverrides || Kind == ESettingKind::EmitterOverrides; }
		bool IsPlatform() const { return Kind == ESettingKind::Mask || Kind == ESettingKind::PlatformSet; }
		bool CanExport() const { return Access != ESettingAccess::GenerateOnly; }
		bool CanGenerate() const { return Access != ESettingAccess::ReadOnly; }
		const FProperty* ResolveProperty(FString& Why) const;
		bool CheckExtensionValue(const TSharedPtr<FJsonValue>& Value, FString& Why) const;
		TSharedPtr<FJsonValue> Read(const TSharedPtr<FJsonObject>& Properties) const;
		FString ToNativeToken(const FString& Token) const;
		bool RenderValue(const TSharedPtr<FJsonValue>& Value, FString& OutSource, FString& OutWhy) const;
	};

	TArrayView<const FSettingMapping> GetSettingMappings(bool bSystemScope);
	const FSettingMapping* FindSettingMapping(const FString& SettingName, bool bSystemScope);

	/** Read-only reflection inventory for this engine. Does not instantiate a probe system. */
	bool RunSettingsAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error);
}
