#pragma once

#include "Native/DreamFXSupportInternal.h"

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "NiagaraParameterCollection.h"

namespace UE::DreamFX::Editor::Support::Collection
{
	using FVariables = TArray<FNiagaraVariable>;

	bool PlanInstance(const FString& Path, const FObject& Declaration, FPlan& Plan, FString& Error);
	bool InspectInstance(UNiagaraParameterCollectionInstance* Asset, const FObject& Snapshot, FString& Error);
	bool PlanCollection(const FString& Path, const FObject& Declaration, FPlan& Plan, FString& Error);
	bool InspectCollection(UNiagaraParameterCollection* Asset, const FObject& Snapshot, FString& Error);
	bool ParseVariables(const FValues& Rows, FVariables& Variables, FString& Error);
	FObject DescribeVariable(const FNiagaraVariable& Variable);
	bool ReadVariables(UNiagaraParameterCollection* Parent, UNiagaraParameterCollectionInstance* Instance,
		FVariables& Variables, FValues& Gaps, FString& Error);
}
#endif
