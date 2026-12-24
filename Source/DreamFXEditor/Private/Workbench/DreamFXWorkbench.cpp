#include "Workbench/DreamFXWorkbench.h"

#include "Framework/Application/SlateApplication.h"
#include "Misc/MessageDialog.h"
#include "NiagaraSystem.h"
#include "PropertyCustomizationHelpers.h"
#include "SourceFiles/DreamFXPaths.h"
#include "Styling/AppStyle.h"
#include "UI/DreamFXAssetCommands.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Workbench/DreamFXTemplates.h"
#include "Workbench/DreamFXTuning.h"
#include "Workbench/SDreamFXPreview.h"
#include "Workspace/DreamFXSourceWatcher.h"

#define LOCTEXT_NAMESPACE "DreamFXWorkbench"

namespace UE::DreamFX::Editor
{
	namespace Workbench
	{
		static TWeakPtr<SWindow> Live;
		const FLinearColor Accent(.15f, .79f, .83f);
		const FLinearColor Muted(.50f, .55f, .64f);
		const FLinearColor Panel(.033f, .04f, .055f);
		const FLinearColor Raised(.055f, .065f, .083f);

		TSharedRef<STextBlock> Heading(FText Text)
		{
			return SNew(STextBlock).Text(Text).ColorAndOpacity(Accent).Font(FAppStyle::GetFontStyle("BoldFont"));
		}

		TSharedRef<SButton> Button(FName Tag, TAttribute<FText> Label, TFunction<void()> Action, bool bAccent = false, TAttribute<bool> Enabled = true)
		{
			return SNew(SButton).Tag(Tag).IsEnabled(Enabled).HAlign(HAlign_Center).VAlign(VAlign_Center)
				.ContentPadding(FMargin(9, 5)).ButtonColorAndOpacity(bAccent ? FLinearColor(.04f, .5f, .62f) : FLinearColor::White)
				.OnClicked_Lambda([Action = MoveTemp(Action)] { Action(); return FReply::Handled(); })
				[SNew(STextBlock).Text(Label)];
		}
	}

	class SDreamFXWorkbench final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SDreamFXWorkbench) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& Args)
		{
			using namespace Workbench;
			ChildSlot
			[
				SNew(SBorder).BorderImage(FAppStyle::GetBrush("WhiteBrush"))
				.BorderBackgroundColor(Panel).Padding(14)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 12)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 22, 0)
						[ Heading(LOCTEXT("Title", "DREAMFX   /   WORKBENCH")) ]
						+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
						[
							SNew(SObjectPropertyEntryBox).AllowedClass(UNiagaraSystem::StaticClass())
							.DisplayThumbnail(false).AllowCreate(false).AllowClear(false)
							.ObjectPath_Lambda([this] { return Original ? Original->GetPathName() : FString(); })
							.OnObjectChanged_Lambda([this](const FAssetData& Asset)
							{
								if (ConfirmSwitch()) { Load(Cast<UNiagaraSystem>(Asset.GetAsset())); }
							})
						]
						+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0, 0, 0)
						[ Button("Reload", LOCTEXT("Reload", "Reload"), [this] { if (ConfirmSwitch()) { Load(Original.Get()); } }, false, TAttribute<bool>::CreateLambda([this] { return Original.IsValid(); })) ]
						+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0, 0, 0)
						[ Button("OpenSource", LOCTEXT("Source", "Open .dfs"), [this] { FDreamFXCommands::OpenSource(Original.Get()); }, false, TAttribute<bool>::CreateLambda([this] { return Original && FDreamFXCommands::HasProvenance(Original.Get()); })) ]
					]
					+ SVerticalBox::Slot().FillHeight(1)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 12, 0)
						[ SNew(SBox).WidthOverride(212)[TemplatePanel()] ]
						+ SHorizontalBox::Slot().FillWidth(1)[StagePanel()]
						+ SHorizontalBox::Slot().AutoWidth().Padding(12, 0, 0, 0)
						[ SNew(SBox).WidthOverride(306)[ParameterPanel()] ]
					]
					+ SVerticalBox::Slot().AutoHeight().MaxHeight(88).Padding(0, 12, 0, 0)
					[
						SNew(SScrollBox)
						+ SScrollBox::Slot()[ SAssignNew(Status, STextBlock).AutoWrapText(true)]
					]
				]
			];
			Load(nullptr);
		}

		bool ConfirmSwitch() const
		{
			return Tuning->CountChanges() == 0 || FMessageDialog::Open(EAppMsgType::YesNo,
				LOCTEXT("Discard", "Discard preview overrides and load a fresh copy?")) == EAppReturnType::Yes;
		}

		void Load(UNiagaraSystem* System)
		{
			Original.Reset(System);
			Preview->Load(System);
			Rows->ClearChildren();
			Tuning = MakeShared<FWorkbenchTuning>();
			Tuning->Read(System);
			for (FTuningParameter& Row : Tuning->Parameters)
			{
				Rows->AddSlot().Padding(0, 0, 0, 6)[ParameterRow(Row)];
			}
			if (Tuning->Parameters.IsEmpty())
			{
				Rows->AddSlot()[ SNew(STextBlock).ColorAndOpacity(Workbench::Muted).AutoWrapText(true)
					.Text(System ? LOCTEXT("NoParams", "No exposed User parameters on this system.") :
						LOCTEXT("NoSelection", "Choose a Niagara system or create one from a template.")) ];
			}
			Message(!System ? FDreamFXPaths::GetProjectSourceDirectory() :
				!Tuning->ReadOnlyReason.IsEmpty() ? Tuning->ReadOnlyReason : Tuning->Source.Path);
		}

	private:
		void Message(const FString& Text, bool bError = false)
		{
			Status->SetColorAndOpacity(bError ? FLinearColor(1.f, .42f, .18f) : Workbench::Muted);
			Status->SetText(FText::FromString(Text));
			Status->SetToolTipText(FText::FromString(Text));
		}

		TSharedRef<SWidget> TemplatePanel()
		{
			using namespace Workbench;
			TSharedRef<SVerticalBox> Cards = SNew(SVerticalBox);
			for (int32 I = 0; I < FWorkbenchTemplates::All().Num(); ++I)
			{
				const FWorkbenchTemplate& Entry = FWorkbenchTemplates::All()[I];
				Cards->AddSlot().AutoHeight().Padding(0, 0, 0, 7)
				[
					SNew(SButton).Tag(FName(*Entry.Name)).ContentPadding(0)
					.OnClicked_Lambda([this, I]
					{
						const bool bDefault = Name->GetText().ToString() == FWorkbenchTemplates::All()[Selected].Name;
						Selected = I;
						if (bDefault) { Name->SetText(FText::FromString(FWorkbenchTemplates::All()[I].Name)); }
						return FReply::Handled();
					})
					[
						SNew(SBorder).BorderImage(FAppStyle::GetBrush("WhiteBrush")).Padding(10)
						.BorderBackgroundColor_Lambda([this, I] { return Selected == I ? Raised * 2.f : Raised; })
						[
							SNew(SVerticalBox)
							+ SVerticalBox::Slot().AutoHeight()
							[ SNew(STextBlock).Text(Entry.Label).ColorAndOpacity(Entry.Tint).Font(FAppStyle::GetFontStyle("BoldFont")) ]
							+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0)
							[ SNew(STextBlock).Text(Entry.Description).AutoWrapText(true) ]
						]
					]
				];
			}
			return SNew(SScrollBox)
				+ SScrollBox::Slot().Padding(0, 3, 0, 12)[Heading(LOCTEXT("Templates", "TEMPLATES"))]
				+ SScrollBox::Slot()[ Cards ]
				+ SScrollBox::Slot().Padding(0, 12, 0, 5)
				[ SNew(STextBlock).ColorAndOpacity(Muted).Text(LOCTEXT("Dest", "New system in /Game/Effects")) ]
				+ SScrollBox::Slot()
				[ SAssignNew(Name, SEditableTextBox).Tag("NewName").Text(FText::FromString(FWorkbenchTemplates::All()[0].Name)) ]
				+ SScrollBox::Slot().Padding(0, 8, 0, 0)
				[ Button("CreateSystem", LOCTEXT("Create", "Create + preview"), [this]
				{
					if (!ConfirmSwitch()) { return; }
					FString SourceFile, Error;
					if (UNiagaraSystem* NewAsset = FWorkbenchTemplates::Create(Selected, Name->GetText().ToString(), SourceFile, Error))
					{
						Load(NewAsset);
					}
					else { Message(Error, true); }
				}, true) ];
		}

		TSharedRef<SWidget> StagePanel()
		{
			using namespace Workbench;
			return SNew(SVerticalBox)
				+ SVerticalBox::Slot().FillHeight(1)
				[
					SNew(SOverlay)
					+ SOverlay::Slot()[ SAssignNew(Preview, SDreamFXPreview).Tag("Preview") ]
					+ SOverlay::Slot().Padding(12).HAlign(HAlign_Left).VAlign(VAlign_Top)
					[ SNew(STextBlock).Visibility(EVisibility::HitTestInvisible).ColorAndOpacity(Accent)
						.ShadowOffset(FVector2D(1, 1)).ShadowColorAndOpacity(FLinearColor::Black)
						.Text_Lambda([this] { return Preview->Metrics(); }) ]
					+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
					[ SNew(STextBlock).Text(LOCTEXT("Empty", "Select a system above or create a template"))
						.ColorAndOpacity(Muted).Visibility_Lambda([this] { return Original ? EVisibility::Collapsed : EVisibility::HitTestInvisible; }) ]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 10, 0, 6)
				[
					SNew(SHorizontalBox).IsEnabled_Lambda([this] { return Original.IsValid(); })
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
					[ SNew(SSlider).Tag("Timeline").MinValue(0).MaxValue(SDreamFXPreview::Duration)
						.Value_Lambda([this] { return Preview->Position(); }).SliderHandleColor(Accent)
						.OnValueChanged_Lambda([this](float V) { Preview->Seek(V); }) ]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0)
					[ SNew(STextBlock).Text_Lambda([this] { return FText::FromString(FString::Printf(TEXT("%.2f / %.0f s"),
						Preview->Position(), SDreamFXPreview::Duration)); }) ]
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SHorizontalBox).IsEnabled_Lambda([this] { return Original.IsValid(); })
					+ SHorizontalBox::Slot().AutoWidth()
					[ Button("Replay", LOCTEXT("Replay", "Replay"), [this] { Preview->Replay(); }) ]
					+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)
					[ Button("PlayPause", TAttribute<FText>::CreateLambda([this]
						{ return Preview->Playing() ? LOCTEXT("Pause", "Pause") : LOCTEXT("Play", "Play"); }),
						[this] { Preview->Play(!Preview->Playing()); }, true) ]
					+ SHorizontalBox::Slot().AutoWidth()
					[ Button("Step", LOCTEXT("Step", "+1 frame"), [this] { Preview->Seek(Preview->Position() + 1.f / 60.f); }) ]
					+ SHorizontalBox::Slot().FillWidth(1)[SNullWidget::NullWidget]
					+ SHorizontalBox::Slot().AutoWidth()
					[ Button("Frame", LOCTEXT("Frame", "Frame"), [this] { Preview->Frame(); }) ]
					+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)
					[ Button("Grid", LOCTEXT("Grid", "Grid"), [this] { Preview->ToggleGrid(); }) ]
					+ SHorizontalBox::Slot().AutoWidth()
					[ Button("Inspect", LOCTEXT("Inspect", "Bounds + stats"), [this] { Preview->ToggleBounds(); }) ]
				];
		}

		TSharedRef<SWidget> ParameterPanel()
		{
			using namespace Workbench;
			return SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 3, 0, 12)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1)[Heading(LOCTEXT("Params", "USER PARAMETERS"))]
					+ SHorizontalBox::Slot().AutoWidth()
					[ SNew(STextBlock).ColorAndOpacity(Muted).Text_Lambda([this]
						{ return FText::Format(LOCTEXT("Edited", "{0} changed"), Tuning->CountChanges()); }) ]
				]
				+ SVerticalBox::Slot().FillHeight(1)[ SAssignNew(Rows, SScrollBox) ]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 8)
				[ SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(Muted)
					.Text(LOCTEXT("Overrides", "Preview changes stay on a private copy. Apply writes changed defaults to the project source.")) ]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SHorizontalBox).IsEnabled_Lambda([this] { return Tuning->CountChanges() != 0; })
					+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
					[ Button("ResetAll", LOCTEXT("ResetAll", "Reset all"), [this]
						{ for (FTuningParameter& Row : Tuning->Parameters) { ResetRow(Row); } }) ]
					+ SHorizontalBox::Slot().FillWidth(1)
					[ Button("Apply", LOCTEXT("Apply", "Apply to .dfs..."), [this] { Apply(); }, true, TAttribute<bool>::CreateLambda([this] { return Tuning->ReadOnlyReason.IsEmpty(); })) ]
				];
		}

		void ResetRow(FTuningParameter& Row)
		{
			if (!Row.Changed()) { return; }
			Row.Value = Row.Default;
			Preview->Update(Row);
		}

		TSharedRef<SWidget> ParameterRow(FTuningParameter& Row)
		{
			using namespace Workbench;
			TSharedRef<SHorizontalBox> Controls = SNew(SHorizontalBox);
			const TSharedPtr<FWorkbenchTuning> Session = Tuning;
			if (Row.Value.IsEmpty())
			{
				Controls->AddSlot()[ SNew(STextBlock).ColorAndOpacity(Muted).Text(LOCTEXT("Unsupported", "Read only")) ];
			}
			else if (Row.Type == TEXT("bool"))
			{
				Controls->AddSlot()[ SNew(SCheckBox).Tag(Row.Name)
					.IsChecked_Lambda([Session, &Row] { return Row.Value[0] ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this, Session, &Row](ECheckBoxState State)
					{
						if (Tuning == Session)
						{
							Row.Value[0] = State == ECheckBoxState::Checked;
							Preview->Update(Row);
						}
					}) ];
			}
			else
			{
				const bool bInteger = Row.Type == TEXT("int");
				if (Row.Type == TEXT("Color"))
				{
					Controls->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 4, 0)
					[ SNew(SColorBlock).Size(FVector2D(23, 20)).Color_Lambda([Session, &Row]
						{ return FLinearColor(Row.Value[0], Row.Value[1], Row.Value[2], Row.Value[3]); }) ];
				}
				for (int32 I = 0; I < Row.Value.Num(); ++I)
				{
					const double Range = FMath::Max(1., FMath::Abs(Row.Default[I]) * 3.);
					Controls->AddSlot().FillWidth(1).Padding(1, 0)
					[
						SNew(SSpinBox<double>).Tag(Row.Name).MinValue(bInteger ? double(MIN_int32) : -double(MAX_flt))
						.MaxValue(bInteger ? double(MAX_int32) : double(MAX_flt))
						.MinSliderValue(-Range).MaxSliderValue(Range).Delta(bInteger ? 1. : .001)
						.MaxFractionalDigits(bInteger ? 0 : 4).Value_Lambda([Session, &Row, I] { return Row.Value[I]; })
						.OnValueChanged_Lambda([this, Session, &Row, I, bInteger](double Value)
						{
							if (Tuning != Session || !FMath::IsFinite(Value)) { return; }
							Row.Value[I] = bInteger ? FMath::RoundToDouble(Value) : double(float(Value));
							Preview->Update(Row);
						})
					];
				}
			}
			return SNew(SBorder).BorderImage(FAppStyle::GetBrush("WhiteBrush")).BorderBackgroundColor(Raised).Padding(8)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 5)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
					[ SNew(STextBlock).Text(FText::FromName(Row.Name)).AutoWrapText(true)
						.ColorAndOpacity_Lambda([Session, &Row] { return Row.Changed() ? Accent : FLinearColor::White; }) ]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0)
					[ SNew(STextBlock).Text(FText::FromString(Row.Type)).ColorAndOpacity(Muted) ]
					+ SHorizontalBox::Slot().AutoWidth()
					[ Button("ResetRow", LOCTEXT("Reset", "Reset"), [this, Session, &Row] { if (Session == Tuning) { ResetRow(Row); } }, false, TAttribute<bool>::CreateLambda([Session, &Row] { return Row.Changed(); })) ]
				]
				+ SVerticalBox::Slot().AutoHeight()[Controls]
			];
		}

		void Apply()
		{
			FString Backup, Error, Summary;
			for (const FTuningParameter& Row : Tuning->Parameters)
			{
				if (!Row.Changed()) { continue; }
				Summary += TEXT("\n") + Row.Name.ToString();
				for (int32 I = 0; I < Row.Value.Num(); ++I)
				{
					if (Row.Value[I] != Row.Default[I])
					{
						Summary += FString::Printf(TEXT("   [%d] %.9g -> %.9g"), I, Row.Default[I], Row.Value[I]);
					}
				}
			}
			if (FMessageDialog::Open(EAppMsgType::YesNo,
				FText::Format(LOCTEXT("Confirm", "Apply these changes to {0} and queue a rebuild?\n{1}\n\nA backup will be saved under Saved/DreamFX/Workbench."),
					FText::FromString(Tuning->Source.Path), FText::FromString(Summary))) != EAppReturnType::Yes) { return; }
			if (!Tuning->Apply(Original.Get(), Backup, Error)) { Message(Error, true); return; }
			FSourceWatcher::QueueFile(Tuning->Source.Path, true);
			Tuning->ReadOnlyReason = TEXT("Source saved. Reload after the build.");
			Message(Tuning->ReadOnlyReason + TEXT(" Backup: ") + Backup);
		}

		TStrongObjectPtr<UNiagaraSystem> Original;
		TSharedPtr<FWorkbenchTuning> Tuning = MakeShared<FWorkbenchTuning>();
		TSharedPtr<SDreamFXPreview> Preview;
		TSharedPtr<SScrollBox> Rows;
		TSharedPtr<SEditableTextBox> Name;
		TSharedPtr<STextBlock> Status;
		int32 Selected = 0;
	};

	TSharedRef<SWindow> FDreamFXWorkbench::Open(UNiagaraSystem* System)
	{
		if (TSharedPtr<SWindow> Existing = Workbench::Live.Pin())
		{
			Existing->BringToFront(true);
			const TSharedRef<SDreamFXWorkbench> Body = StaticCastSharedRef<SDreamFXWorkbench>(Existing->GetContent());
			if (System && Body->ConfirmSwitch()) { Body->Load(System); }
			return Existing.ToSharedRef();
		}
		TSharedRef<SDreamFXWorkbench> Body = SNew(SDreamFXWorkbench);
		if (System) { Body->Load(System); }
		TSharedRef<SWindow> Window = SNew(SWindow).Title(LOCTEXT("Window", "DreamFX Workbench"))
			.ClientSize(FVector2D(1240, 690)).MinWidth(1060).MinHeight(490)[Body];
		Workbench::Live = Window;
		FSlateApplication::Get().AddWindow(Window);
		return Window;
	}

	void FDreamFXWorkbench::Shutdown()
	{
		if (TSharedPtr<SWindow> Existing = Workbench::Live.Pin())
		{
			Existing->RequestDestroyWindow();
		}
		Workbench::Live.Reset();
	}
}

#undef LOCTEXT_NAMESPACE
