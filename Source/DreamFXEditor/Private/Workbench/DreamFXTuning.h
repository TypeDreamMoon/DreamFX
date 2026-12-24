#pragma once

#include "CoreMinimal.h"
#include "WriteBack/DreamFXReviewedSource.h"

class UNiagaraComponent;
class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	/** Values come from the exposed store, even for a system with no DreamFX source. */
	struct FTuningParameter
	{
		FName Name;
		FString Type;
		TArray<double> Default;
		TArray<double> Value;
		bool Changed() const { return Value != Default; }
		void SetPreview(UNiagaraComponent& Component) const;
	};

	class FWorkbenchTuning
	{
	public:
		void Read(UNiagaraSystem* System);
		TArray<FTuningParameter> Parameters;
		FReviewedSource Source;
		FString ReadOnlyReason;

		int32 CountChanges() const;
		bool Rewrite(FString& Text, FString& Error) const;
		bool Apply(UNiagaraSystem* System, FString& Backup, FString& Error) const;

	private:
		FString DigestAtOpen;
		TWeakObjectPtr<UNiagaraSystem> Original;
	};
}
