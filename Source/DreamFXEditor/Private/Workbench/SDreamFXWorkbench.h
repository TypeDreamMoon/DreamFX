#pragma once

#include "CoreMinimal.h"
#include "NiagaraSystem.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SCompoundWidget.h"
#include "Workbench/DreamFXTuning.h"

class SComboButton;
class SEditableTextBox;
class SScrollBox;
class STextBlock;

namespace UE::DreamFX::Editor
{
	class SDreamFXPreview;
	class SDreamFXReview;

	class SDreamFXWorkbench final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SDreamFXWorkbench) : _InitialSystem(nullptr) {}
			SLATE_ARGUMENT(UNiagaraSystem*, InitialSystem)
		SLATE_END_ARGS()

		void Construct(const FArguments& Args);
		bool ConfirmSwitch() const;
		FText WindowTitle() const;
		virtual FReply OnKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override;
		void Load(UNiagaraSystem* System, float PreviewSeconds = 0.f);

	private:
		FText Tr(const TCHAR* Chinese, const TCHAR* English) const;
		FText TemplateTitle(int32 Index) const;
		FText DisplayName() const;
		void Layout();
		void SelectTemplate(int32 Index);
		void CreateSystem();
		void Refresh();
		void Message(const FString& Text, bool bError = false);
		void RefreshState();
		void ToggleLanguage();
		TSharedRef<SWidget> Header();
		TSharedRef<SWidget> Library();
		TSharedRef<SWidget> AssetMenu();
		TSharedRef<SWidget> StagePanel();
		TSharedRef<SWidget> PresetMenu(FName Category);
		TSharedRef<SWidget> Transport();
		TSharedRef<SWidget> Inspector();
		TSharedRef<SWidget> ParameterRow(FTuningParameter& Row);
		void BuildRows();
		void ResetRow(FTuningParameter& Row);
		void PickColor(FTuningParameter& Row);
		void Apply();
		bool Visible(const FTuningParameter& Row) const;
		bool HasPreview() const;

		TStrongObjectPtr<UNiagaraSystem> Original;
		TSharedPtr<FWorkbenchTuning> Tuning = MakeShared<FWorkbenchTuning>();
		TSharedPtr<SDreamFXPreview> Preview;
		TSharedPtr<SDreamFXReview> Review;
		bool bReview = false;
		TSharedPtr<SScrollBox> Rows;
		TSharedPtr<SEditableTextBox> Name;
		TSharedPtr<SEditableTextBox> Filter;
		TSharedPtr<STextBlock> Status;
		TSharedPtr<SComboButton> Browse;
		TMap<FName, FString> Groups;
		TMap<FName, FString> Descriptions;
		FString Query;
		FString AutoName;
		bool bChinese = false;
		bool bChangedOnly = false;
		bool bMessageError = false;
		bool bSolo = false;
		bool bLibrary = true;
		bool bDraft = false;
		int32 Selected = 0;
	};
}
