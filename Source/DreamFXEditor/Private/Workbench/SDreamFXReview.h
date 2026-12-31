#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class FJsonObject;
class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	/** The panel survives a language switch. Fetch evidence only on an explicit action. */
	class SDreamFXReview final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SDreamFXReview) {}
			SLATE_EVENT(FSimpleDelegate, OnClose)
		SLATE_END_ARGS()

		void Construct(const FArguments& Args);
		void Open();
		void SetTarget(UNiagaraSystem* System);
		void SetLanguage(bool bInChinese);

	private:
		FText Tr(const TCHAR* Chinese, const TCHAR* English) const;
		void Layout();
		void Capabilities();
		void Compile(bool bStrictGpu);
		FString CompileSummary() const;
		TSharedRef<SWidget> ReportView();

		FSimpleDelegate OnClose;
		bool bChinese = false;
		TWeakObjectPtr<UNiagaraSystem> Target;
		TSharedPtr<FJsonObject> Report;
		FString Error;
	};
}
