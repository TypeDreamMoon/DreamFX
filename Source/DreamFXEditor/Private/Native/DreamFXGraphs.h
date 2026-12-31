#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

class UNiagaraGraph;
class UNiagaraScript;
class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	/** Hooks used only by the scoped consumer import/export. No process-global script aliases. */
	bool UsesGraphScripts();
	UNiagaraScript* ResolveGraphScript(const FString& Name, bool bDynamicInput, FString& Error);
	FString GraphScriptName(const UNiagaraScript* Script);
	UNiagaraSystem* NewGraphProbeSystem();

	/** Inspect original graph objects. Read success does not imply that an asset can be rebuilt. */
	bool ReadScriptGraph(UNiagaraScript& Script, const FString& Owner,
		const TSharedRef<FJsonObject>& Result, FString& Error);

	/** Only complete, semantically equal graphs may reuse a previous standalone extraction. */
	bool CompareMaterializedScript(UNiagaraScript& Original, UNiagaraScript& Existing, FString& Error);

	/** Bare system and emitter graphs are for inspection only. */
	bool SerializeGraph(const UNiagaraGraph& Graph, const TSharedRef<FJsonObject>& Result, FString& Error);

	bool ReadScratchGraphs(UNiagaraSystem& System, const TSharedRef<FJsonObject>& Result,
		FString& Error, bool bOutline = false, bool bLayout = false);

	/** Accepts the full ReadScriptGraph document. Never replaces an existing script source. */
	bool RestoreScriptGraph(UNiagaraScript& NewScript, const TSharedRef<FJsonObject>& Document, FString& Error);

	bool RunGraphAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error);
}
