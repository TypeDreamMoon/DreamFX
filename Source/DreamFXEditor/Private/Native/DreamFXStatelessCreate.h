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
	void CreationSchema(const TSharedRef<FJsonObject>& Result);
	bool Create(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, bool bSave, FString& Error);
	void DescribeSystem(UNiagaraSystem& System, const TSharedRef<FJsonObject>& Result);
}
