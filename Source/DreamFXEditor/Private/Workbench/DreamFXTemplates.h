#pragma once

#include "CoreMinimal.h"

class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	struct FWorkbenchTemplate
	{
		FString Name;
		FText Label;
		FText Description;
		FLinearColor Tint;
	};

	/** A template expands into one ordinary project source. Never build a package that already exists. */
	class FWorkbenchTemplates
	{
	public:
		static TConstArrayView<FWorkbenchTemplate> All();
		static bool Expand(int32 Index, const FString& Name, FString& Text, FString& Error);
		static UNiagaraSystem* Create(int32 Index, const FString& Name, FString& SourceFile, FString& Error);
	};
}
