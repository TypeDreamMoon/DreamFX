#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class FJsonObject;
class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	class FWorkbenchTuning;

	/** The panel survives a language switch. Fetch evidence only on an explicit action. */
	class SDreamFXReview final : public SCompoundWidget
	{
	public:
		DECLARE_DELEGATE_OneParam(FOnReviewResult, UNiagaraSystem*);

		SLATE_BEGIN_ARGS(SDreamFXReview) {}
			SLATE_EVENT(FOnReviewResult, OnResult)
			SLATE_EVENT(FSimpleDelegate, OnClose)
		SLATE_END_ARGS()

		void Construct(const FArguments& Args);
		void Open();
		void SetTarget(UNiagaraSystem* System, bool bTemplate, const TSharedPtr<FWorkbenchTuning>& InTuning);
		bool ConfirmSwitch() const;
		void SetLanguage(bool bInChinese);

	private:
		FText Tr(const TCHAR* Chinese, const TCHAR* English) const;
		void Layout();
		void Capabilities();
		void Compile(bool bStrictGpu);
		FString CompileSummary() const;
		TSharedRef<SWidget> ReportView();

		void Outline(bool bSource, int32 Offset = 0);
		void ReadScope(const FString& Path, const FString& Revision);
		bool SendScope(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result);
		TSharedRef<SWidget> ScopeView();
		TSharedRef<SWidget> ScopeList();
		TSharedRef<SWidget> ScopeDetails();
		void InspectFields();
		TSharedRef<SWidget> FieldList();
		TSharedRef<SWidget> ChangeSummary();
		TSharedRef<SWidget> EditValue();
		void PreviewValue();
		bool CanPublish() const;
		void PublishValue();
		void RestoreSource(bool bUndo);
		void BuildSource();
		void SaveNative();
		TSharedRef<SWidget> NativeResult();
		void AcceptResult(const TSharedRef<FJsonObject>& Request);
		TSharedRef<SWidget> EditResult();
		TSharedRef<FJsonObject> ValueRequest(const TCHAR* Action) const;

		struct FSelection
		{
			bool bSource = false;
			FString Location;
			int32 Offset = 0;
			TSharedPtr<FJsonObject> Page;
			TSharedPtr<FJsonObject> Detail;
			TSharedPtr<FJsonObject> Schema;
			FString Problem;
			FString Original;
			FString Proposed;
			bool bNativeTransaction = false;
			TSharedPtr<FJsonObject> Proposal;
			bool bRawProposal = false;
			TSharedPtr<FJsonObject> Receipt;
			bool bBuilt = false;
		};
		TWeakPtr<FWorkbenchTuning> Tuning;
		bool bBusy = false;
		FSelection Selection;
		bool bShowScopes = false;
		bool bProjectAsset = false;
		FString SourceFile;

		FSimpleDelegate OnClose;
		FOnReviewResult OnResult;
		bool bChinese = false;
		TWeakObjectPtr<UNiagaraSystem> Target;
		TSharedPtr<FJsonObject> Report;
		FString Error;
	};
}
