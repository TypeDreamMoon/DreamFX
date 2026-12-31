#pragma once

#include "CoreMinimal.h"
#include "Misc/EngineVersionComparison.h"

class FJsonObject;
class UNiagaraSystem;

#if DREAMFX_HAS_NIAGARA_EXTERNAL_EDIT && !UE_VERSION_OLDER_THAN(5, 8, 0) && UE_VERSION_OLDER_THAN(5, 9, 0) && __has_include("Stateless/NiagaraStatelessDistribution.h")
#define DREAMFX_STATELESS_CREATE 1
#else
#define DREAMFX_STATELESS_CREATE 0
#endif

namespace UE::DreamFX::Editor::Stateless
{
	bool ReadTemplate(TArray<FString>& Modules);
	void CreationSchema(const TSharedRef<FJsonObject>& Result);
	bool Create(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, bool bSave,
		TFunctionRef<bool()> SourceUnchanged, FString& Error);
	UNiagaraSystem* ResolveSystem(const TSharedRef<FJsonObject>& Request, FString& Error);
	bool CopySample(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, bool bSave, FString& Error);
#if DREAMFX_STATELESS_CREATE
	bool StampSample(UNiagaraSystem& System, const TSharedRef<FJsonObject>& Spec, FString& Error);
	bool TargetAvailable(const FString& Target, FString& Error);
	bool SampleDependencies(UNiagaraSystem& System, FString& Revision, FString& Error);
#endif
	void DescribeSystem(UNiagaraSystem& System, const TSharedRef<FJsonObject>& Result);
}
