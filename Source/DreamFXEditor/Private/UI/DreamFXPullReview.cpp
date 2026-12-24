#include "UI/DreamFXPullReview.h"

#include "Framework/Application/SlateApplication.h"
#include "Misc/Paths.h"
#include "NiagaraSystem.h"
#include "Styling/AppStyle.h"
#include "UI/DreamFXBuildLossReview.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "WriteBack/DreamFXPullSelection.h"

#define LOCTEXT_NAMESPACE "DreamFXPullReview"

namespace UE::DreamFX::Editor
{
	namespace PullReview
	{
		struct FRow
		{
			int32 Index = INDEX_NONE;
			FString Field;
			FString Context;
			FString Old;
			FString New;
		};
		using FItem = TSharedPtr<FRow>;

		FText Outcome(const FBuildLossReview& Report)
		{
			if (Report.Decision == TEXT("refused"))
			{
				return LOCTEXT("Refused", "Save refused. Changes below were proposed.");
			}
			if (Report.Decision == TEXT("backupFailed"))
			{
				return LOCTEXT("BackupFailed", "Backup failed. Save blocked.");
			}
			return Report.bSaveRecorded
				? LOCTEXT("Recorded", "Confirmed. A successful save was recorded for this run.")
				: LOCTEXT("Unverified", "Confirmed. No matching save record was found.");
		}

		FString KindLabel(const FString& Kind)
		{
			if (Kind == TEXT("missing")) { return LOCTEXT("Missing", "Removed").ToString(); }
			if (Kind == TEXT("suspected")) { return LOCTEXT("Suspected", "Possible loss").ToString(); }
			if (Kind == TEXT("deterministic")) { return LOCTEXT("Changed", "Changed").ToString(); }
			return Kind;
		}

		class SReview : public SCompoundWidget
		{
		public:
			SLATE_BEGIN_ARGS(SReview) {}
				SLATE_ARGUMENT(UNiagaraSystem*, System)
				SLATE_ARGUMENT(bool, LossHistory)
			SLATE_END_ARGS()

			void Construct(const FArguments& Args)
			{
				System = Args._System;
				bHistory = Args._LossHistory;
				const EVisibility EditOnly = bHistory ? EVisibility::Collapsed : EVisibility::Visible;
				ChildSlot.Padding(16)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 5)
					[
						SNew(STextBlock).Text(FText::FromString(System.IsValid() ? System->GetOutermost()->GetName() : FString()))
						.Font(FAppStyle::GetFontStyle("BoldFont"))
					]
					+ SVerticalBox::Slot().AutoHeight()
					[
						SAssignNew(Path, STextBlock).AutoWrapText(true)
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0, 8)
					[
						SAssignNew(Summary, STextBlock).AutoWrapText(true)
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 8)
					[
						SNew(SSearchBox)
						.HintText(LOCTEXT("Search", "Filter fields or values"))
						.OnTextChanged_Lambda([this](const FText& Text) { Query = Text.ToString(); Filter(); })
					]
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(SBorder).Padding(6)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 10, 0)
							[
								SNew(SCheckBox).Tag(TEXT("DreamFX.Pull.SelectVisible")).Visibility(EditOnly)
								.ToolTipText(LOCTEXT("Toggle", "Select or clear visible rows"))
								.IsEnabled_Lambda([this] { return !Visible.IsEmpty(); })
								.IsChecked(this, &SReview::AllChecked)
								.OnCheckStateChanged(this, &SReview::ToggleVisible)
							]
							+ SHorizontalBox::Slot().FillWidth(0.44f)
							[
								SNew(STextBlock).Text(LOCTEXT("Field", "Field"))
							]
							+ SHorizontalBox::Slot().FillWidth(0.28f)
							[
								SNew(STextBlock).Text(bHistory ? LOCTEXT("Before", "Before build") : LOCTEXT("Source", "Source (.dfs)"))
							]
							+ SHorizontalBox::Slot().FillWidth(0.28f)
							[
								SNew(STextBlock).Text(bHistory ? LOCTEXT("Proposed", "Proposed by build") : LOCTEXT("Asset", "Asset (new value)"))
							]
						]
					]
					+ SVerticalBox::Slot().FillHeight(1)
					[
						SAssignNew(List, SListView<FItem>)
						.ListItemsSource(&Visible)
						.SelectionMode(ESelectionMode::None)
						.OnGenerateRow(this, &SReview::MakeRow)
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0, 5)
					[
						SAssignNew(Details, SExpandableArea)
						.InitiallyCollapsed(true)
						.HeaderContent()[ SNew(STextBlock).Text(LOCTEXT("Details", "Skipped changes and diagnostics")) ]
						.BodyContent()
						[
							SNew(SBox).MaxDesiredHeight(124)
							[
								SNew(SScrollBox)
								+ SScrollBox::Slot()[ SAssignNew(Reasons, STextBlock).AutoWrapText(true) ]
							]
						]
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0, 5)
					[
						SNew(SBox).MaxDesiredHeight(85)
						[
							SNew(SScrollBox)
							+ SScrollBox::Slot()[ SAssignNew(Status, STextBlock).AutoWrapText(true) ]
						]
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0, 8, 0, 0)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
						[
							SNew(STextBlock).Text_Lambda([this]
							{
								if (bHistory)
								{
									return FText::Format(LOCTEXT("HistoryCount", "{0} of {1} changes shown   ·   Read only"),
										FText::AsNumber(Visible.Num()), FText::AsNumber(Rows.Num()));
								}
								return FText::Format(LOCTEXT("Count", "{0} of {1} changes shown   ·   {2} selected across all rows"),
									FText::AsNumber(Visible.Num()), FText::AsNumber(Rows.Num()), FText::AsNumber(Selected.Num()));
							})
						]
						+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)
						[
							SNew(SButton).Tag(TEXT("DreamFX.Pull.Refresh")).Text(LOCTEXT("Refresh", "Refresh"))
							.ToolTipText(LOCTEXT("RefreshHint", "Read again and clear the selection"))
							.OnClicked_Lambda([this] { Refresh(); return FReply::Handled(); })
						]
						+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)
						[
							SNew(SButton).Tag(TEXT("DreamFX.Pull.Save")).Visibility(EditOnly)
							.ButtonStyle(FAppStyle::Get(), "PrimaryButton")
							.Text(LOCTEXT("Save", "Write Selected to Source"))
							.IsEnabled_Lambda([this] { return !Selected.IsEmpty(); })
							.OnClicked(this, &SReview::Save)
						]
						+ SHorizontalBox::Slot().AutoWidth()
						[
							SNew(SButton).Text(LOCTEXT("Close", "Close"))
							.OnClicked_Lambda([this]
							{
								if (const auto Window = FSlateApplication::Get().FindWidgetWindow(AsShared()))
								{
									Window->RequestDestroyWindow();
								}
								return FReply::Handled();
							})
						]
					]
				];
				Refresh();
			}

		private:
			void Refresh()
			{
				Rows.Reset();
				Selected.Reset();
				Status->SetText(FText::GetEmpty());
				Summary->SetText(FText::GetEmpty());
				Path->SetText(FText::GetEmpty());
				Details->SetVisibility(EVisibility::Collapsed);
				if (!System.IsValid())
				{
					Status->SetText(LOCTEXT("Closed", "The system is no longer available."));
				}
				else if (bHistory) { LoadHistory(); }
				else { LoadChanges(); }
				Filter();
			}

			void LoadChanges()
			{
				FString Error;
				if (!Review.Read(System.Get(), Error))
				{
					Status->SetText(FText::FromString(Error));
					return;
				}
				const FPullResult& Result = Review.Preview;
				Path->SetText(FText::FromString(Review.Source.Path));
				Summary->SetText(FText::Format(LOCTEXT("Summary",
					"{0} writable   ·   {1} kept from source   ·   {2} undeclared   ·   {3} unsupported   ·   {4} skipped stacks"),
					Result.Changes.Num(), Result.Withheld, Result.Undeclared, Result.Unwritable,
					Result.Unaddressable + Result.StructureRefused));
				for (const FPullChange& Change : Result.Changes)
				{
					const auto Row = MakeShared<FRow>();
					Row->Index = Rows.Num();
					Row->Field = Change.Address;
					Row->Context = FString::Printf(TEXT("%d:%d   %s"), Change.Location.Line, Change.Location.Column, *Change.Scope);
					Row->Old = Change.Old;
					Row->New = Change.Text;
					Rows.Add(Row);
				}
				TArray<FString> Messages;
				for (const FDiagnostic& Diagnostic : Review.Diagnostics.GetDiagnostics())
				{
					if (Diagnostic.Code != TEXT("DFX7116") && Diagnostic.Code != TEXT("DFX7107"))
					{
						Messages.Add(FString::Printf(TEXT("%d:%d   %s   %s"), Diagnostic.Location.Line,
							Diagnostic.Location.Column, *Diagnostic.Code, *Diagnostic.Message));
					}
				}
				if (!Messages.IsEmpty())
				{
					Reasons->SetText(FText::FromString(FString::Join(Messages, TEXT("\n"))));
					Details->SetVisibility(EVisibility::Visible);
				}
				Status->SetText(!Review.Baseline.bLoaded
					? LOCTEXT("First", "No previous write-back baseline. Check both values before choosing which source literals to replace.")
					: LOCTEXT("Values", "Only checked values will be written. Structural changes are report-only."));
			}

			void LoadHistory()
			{
				FBuildLossReview Report;
				FString Error;
				if (!Report.ReadLatest(FPaths::ProjectSavedDir() / TEXT("DreamFX/BuildSafety"),
					System->GetOutermost()->GetName(), Error))
				{
					Status->SetText(FText::FromString(Error));
					return;
				}
				Path->SetText(FText::FromString(FPaths::ConvertRelativePathToFull(Report.ReportPath)));
				Summary->SetText(Outcome(Report));
				Status->SetText(FText::Format(LOCTEXT("Historical", "Latest report from {0} UTC. The current asset may have changed since then."),
					FText::FromString(Report.Recorded.ToString())));
				for (const FBuildLossReview::FLoss& Loss : Report.Losses)
				{
					const auto Row = MakeShared<FRow>();
					Row->Field = Loss.Display;
					Row->Context = KindLabel(Loss.Kind) + TEXT("   ") + Loss.Fact;
					Row->Old = Loss.OldValue;
					Row->New = Loss.Kind == TEXT("missing") ? KindLabel(Loss.Kind) : Loss.NewValue;
					Rows.Add(Row);
				}
			}

			void Filter()
			{
				Visible.Reset();
				for (const FItem& Row : Rows)
				{
					if (Query.IsEmpty() || Row->Field.Contains(Query) || Row->Context.Contains(Query)
						|| Row->Old.Contains(Query) || Row->New.Contains(Query))
					{
						Visible.Add(Row);
					}
				}
				if (List.IsValid()) { List->RequestListRefresh(); }
			}

			ECheckBoxState AllChecked() const
			{
				int32 Count = 0;
				for (const FItem& Item : Visible) { Count += Selected.Contains(Item->Index); }
				return Count == 0 ? ECheckBoxState::Unchecked
					: (Count == Visible.Num() ? ECheckBoxState::Checked : ECheckBoxState::Undetermined);
			}

			void ToggleVisible(ECheckBoxState State)
			{
				for (const FItem& Item : Visible)
				{
					if (State == ECheckBoxState::Checked) { Selected.Add(Item->Index); }
					else { Selected.Remove(Item->Index); }
				}
			}

			TSharedRef<ITableRow> MakeRow(FItem Item, const TSharedRef<STableViewBase>& Owner)
			{
				auto Value = [](const FString& Text)
				{
					return SNew(STextBlock).Text(FText::FromString(Text)).ToolTipText(FText::FromString(Text))
						.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
				};
				return SNew(STableRow<FItem>, Owner).Padding(6)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 10, 0)
					[
						SNew(SCheckBox).Visibility(bHistory ? EVisibility::Collapsed : EVisibility::Visible)
						.IsChecked_Lambda([this, Item]
						{
							return Selected.Contains(Item->Index) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
						})
						.OnCheckStateChanged_Lambda([this, Item](ECheckBoxState State)
						{
							if (State == ECheckBoxState::Checked) { Selected.Add(Item->Index); }
							else { Selected.Remove(Item->Index); }
						})
					]
					+ SHorizontalBox::Slot().FillWidth(0.44f).Padding(0, 0, 10, 0)
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight()[ Value(Item->Field) ]
						+ SVerticalBox::Slot().AutoHeight()
						[
							SNew(STextBlock).Text(FText::FromString(Item->Context))
							.ToolTipText(FText::FromString(Item->Context))
							.ColorAndOpacity(FSlateColor::UseSubduedForeground()).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
						]
					]
					+ SHorizontalBox::Slot().FillWidth(0.28f).VAlign(VAlign_Center).Padding(0, 0, 10, 0)[ Value(Item->Old) ]
					+ SHorizontalBox::Slot().FillWidth(0.28f).VAlign(VAlign_Center)[ Value(Item->New) ]
				];
			}

			FReply Save()
			{
				FString Backup, Message;
				const int32 Count = Selected.Num();
				if (Review.Apply(System.Get(), Selected, Backup, Message))
				{
					Refresh();
					Status->SetText(FText::Format(LOCTEXT("Saved", "Wrote {0} values. Backup saved at {1}  {2}"),
						Count, FText::FromString(Backup), FText::FromString(Message)));
				}
				else
				{
					Selected.Reset();
					Status->SetText(FText::FromString(Message));
				}
				return FReply::Handled();
			}

			TWeakObjectPtr<UNiagaraSystem> System;
			bool bHistory = false;
			FPullSelection Review;
			TArray<FItem> Rows;
			TArray<FItem> Visible;
			TSet<int32> Selected;
			FString Query;
			TSharedPtr<SListView<FItem>> List;
			TSharedPtr<STextBlock> Path, Summary, Status, Reasons;
			TSharedPtr<SExpandableArea> Details;
		};
	}

	TSharedRef<SWidget> FDreamFXPullReview::CreateContent(UNiagaraSystem* System, bool bLossHistory)
	{
		return SNew(PullReview::SReview).System(System).LossHistory(bLossHistory);
	}

	void FDreamFXPullReview::Open(UNiagaraSystem* System, bool bLossHistory)
	{
		if (!IsValid(System)) { return; }
		const auto Window = SNew(SWindow)
			.Title(bLossHistory ? LOCTEXT("HistoryTitle", "DreamFX · Latest Build Safety Report")
				: LOCTEXT("Title", "DreamFX · Write Back to Source"))
			.ClientSize(FVector2D(920, 570)).MinWidth(660).MinHeight(390)
			.SupportsMinimize(false).SupportsMaximize(true)
			[ CreateContent(System, bLossHistory) ];
		FSlateApplication::Get().AddModalWindow(Window, nullptr);
	}
}

#undef LOCTEXT_NAMESPACE
