#include "Native/DreamFXGraphsInternal.h"

#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemFactoryNew.h"

namespace UE::DreamFX::Editor
{
	namespace ScratchGraphs
	{
		// All reads and writes of this pointer are confined to the game thread. Nesting
		// is explicitly rejected so an inner request cannot borrow an outer declaration.
		static const FScriptScope* CurrentScope = nullptr;

		FScriptScope::FScriptScope(const TMap<FString, UNiagaraScript*>& InScripts) : Scripts(InScripts)
		{
			if (IsInGameThread() && !CurrentScope)
			{
				CurrentScope = this;
				bActive = true;
			}
		}

		FScriptScope::~FScriptScope()
		{
			if (bActive) { CurrentScope = nullptr; }
		}
	}

	bool UsesGraphScripts()
	{
		return IsInGameThread() && ScratchGraphs::CurrentScope != nullptr;
	}

	UNiagaraScript* ResolveGraphScript(const FString& Name, bool bDynamicInput, FString& Error)
	{
		UNiagaraScript* Script = UsesGraphScripts() ? ScratchGraphs::CurrentScope->Scripts.FindRef(Name) : nullptr;
		if (!Script || (bDynamicInput ? !(Script->IsDynamicInputScript() || Script->IsFunctionScript()) : !Script->IsModuleScript()))
		{
			Error = TEXT("Missing or wrong-usage private script: ") + Name;
			return nullptr;
		}
		return Script;
	}

	FString GraphScriptName(const UNiagaraScript* Script)
	{
		if (UsesGraphScripts() && Script)
		{
			for (const auto& Pair : ScratchGraphs::CurrentScope->Scripts)
			{
				if (Pair.Value == Script) { return TEXT("`") + Pair.Key + TEXT("`"); }
			}
		}
		return FString();
	}

	UNiagaraSystem* NewGraphProbeSystem()
	{
		if (!UsesGraphScripts()) { return nullptr; }
		UNiagaraSystem* Probe = NewObject<UNiagaraSystem>(GetTransientPackage(), NAME_None, RF_Transient);
		UNiagaraSystemFactoryNew::InitializeSystem(Probe, true);
		return Probe;
	}
}
