#include "UI/DreamFXPullReview.h"

#include "Framework/Application/SlateApplication.h"
#include "Misc/Paths.h"
#include "NiagaraSystem.h"
#include "UI/DreamFXPullReviewSource.h"
#include "UI/DreamFXPullReviewStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"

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
			FString Kind;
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

		TSharedRef<SWidget> Icon(FName Name, FSlateColor Color, float Size = 16.f)
		{
			return SNew(SBox).WidthOverride(Size).HeightOverride(Size)
			[
				SNew(SImage).Image(FAppStyle::GetBrush(Name)).ColorAndOpacity(Color)
			];
		}

		class SReview : public SCompoundWidget
		{
		public:
			SLATE_BEGIN_ARGS(SReview) {}
			SLATE_END_ARGS()

			void Construct(const FArguments&, FSource InSource)
			{
				Source = MoveTemp(InSource);
				bHistory = !!Source.ReadHistory;
				ChildSlot
				[
					SNew(SBorder).BorderImage(&Theme.Canvas).Padding(FMargin(20, 16))
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight()[ TitleBar() ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 14, 0, 10)[ FilterBar() ]
						+ SVerticalBox::Slot().FillHeight(1)[ Table() ]
						+ SVerticalBox::Slot().AutoHeight()[ Diagnostics() ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 10, 0, 0)[ Notice() ]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 12, 0, 0)[ Actions() ]
					]
				];
				Refresh();
			}

		private:
			TSharedRef<SWidget> ActionLabel(FName Glyph, const FText& Label) const
			{
				return SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 7, 0)
					[ Icon(Glyph, FSlateColor::UseForeground(), 14) ]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[ SNew(STextBlock).Text(Label).Font(Theme.Strong).ColorAndOpacity(FSlateColor::UseForeground()) ];
			}

			TSharedRef<SWidget> TitleBar()
			{
				return SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 12, 0)
					[
						SNew(SBorder).BorderImage(&Theme.Tint).BorderBackgroundColor(Theme.Selected).Padding(10)
						[ Icon(bHistory ? "Icons.Lock" : "Icons.Edit", Theme.Mint, 20) ]
					]
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(0, 0, 14, 0)
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight()
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
							[
								SNew(STextBlock).Font(Theme.Title).ColorAndOpacity(Theme.Text)
								.Text(bHistory ? LOCTEXT("Safety", "Build Safety Report") : LOCTEXT("WriteBack", "Write Back to Source"))
							]
							+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(12, 0, 0, 0)
							[
								SNew(STextBlock).Font(Theme.Strong).ColorAndOpacity(Theme.Mint)
								.Text(FText::FromString(FPaths::GetCleanFilename(Source.Package)))
								.ToolTipText(FText::FromString(Source.Package)).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
							]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
						[
							SAssignNew(Path, STextBlock).Font(Theme.Caption).ColorAndOpacity(Theme.Muted)
							.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
						]
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[
						SNew(SButton).Tag(TEXT("DreamFX.Pull.Refresh")).ButtonStyle(&Theme.Secondary).ContentPadding(FMargin(12, 7))
						.ToolTipText(bHistory ? LOCTEXT("ReloadHistory", "Read the latest report for this system")
							: LOCTEXT("RefreshHint", "Read again and clear the selection"))
						.OnClicked_Lambda([this] { Refresh(); return FReply::Handled(); })
						[ ActionLabel("Icons.Refresh", LOCTEXT("Refresh", "Refresh")) ]
					];
			}

			TSharedRef<SWidget> FilterBar()
			{
				return SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(0, 0, 16, 0)
					[
						SAssignNew(Summary, STextBlock).AutoWrapText(true).Font(bHistory ? Theme.Strong : Theme.Body)
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[
						SNew(SBox).WidthOverride(248)
						[
							SNew(SSearchBox).Tag(TEXT("DreamFX.Pull.Search")).Style(&Theme.Search)
							.HintText(LOCTEXT("Search", "Filter fields or values"))
							.DelayChangeNotificationsWhileTyping(false)
							.OnTextChanged_Lambda([this](const FText& Text) { Query = Text.ToString(); Filter(); })
						]
					];
			}

			// Header and rows share the same column widths, including space for the direction icon.
			TSharedRef<SWidget> Columns(TSharedRef<SWidget> Field, TSharedRef<SWidget> Before, TSharedRef<SWidget> After) const
			{
				return SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(.44f).VAlign(VAlign_Center).Padding(0, 0, 16, 0)[ Field ]
					+ SHorizontalBox::Slot().FillWidth(.28f).VAlign(VAlign_Center)[ Before ]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(12, 0)
					[ Icon("Icons.ArrowRight", Theme.Muted, 14) ]
					+ SHorizontalBox::Slot().FillWidth(.28f).VAlign(VAlign_Center)[ After ];
			}

			TSharedRef<SWidget> Table()
			{
				const auto Headings = Columns(
					SNew(STextBlock).Font(Theme.Label).ColorAndOpacity(Theme.Muted).Text(LOCTEXT("Field", "Field")),
					SNew(STextBlock).Font(Theme.Label).ColorAndOpacity(Theme.Muted).AutoWrapText(true)
						.Text(bHistory ? LOCTEXT("Before", "Before build") : LOCTEXT("Source", "Source (.dfs)")),
					SNew(STextBlock).Font(Theme.Label).ColorAndOpacity(bHistory ? Theme.Amber : Theme.Mint).AutoWrapText(true)
						.Text(bHistory ? LOCTEXT("Proposed", "Proposed by build") : LOCTEXT("Asset", "Asset (new value)")));
				return SNew(SBorder).BorderImage(&Theme.Surface).Padding(0)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(SBorder).BorderImage(&Theme.Header).Padding(FMargin(14, 9, 26, 9))
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
							[
								SNew(SCheckBox).Tag(TEXT("DreamFX.Pull.SelectVisible")).Style(&Theme.Check).Padding(0)
								.Visibility(bHistory ? EVisibility::Collapsed : EVisibility::Visible)
								.ToolTipText(LOCTEXT("Toggle", "Select or clear visible rows"))
								.IsEnabled_Lambda([this] { return bCanSelect && !Visible.IsEmpty(); })
								.IsChecked(this, &SReview::AllChecked)
								.OnCheckStateChanged(this, &SReview::ToggleVisible)
							]
							+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(bHistory ? 0 : 12, 0, 0, 0)
							[ Headings ]
						]
					]
					+ SVerticalBox::Slot().FillHeight(1)
					[
						SNew(SOverlay)
						+ SOverlay::Slot()
						[
							SAssignNew(List, SListView<FItem>).ListViewStyle(&Theme.List)
							.ListItemsSource(&Visible).SelectionMode(ESelectionMode::None)
							.OnGenerateRow(this, &SReview::MakeRow)
						]
						+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
						[
							SNew(SVerticalBox).Tag(TEXT("DreamFX.Pull.Empty"))
							.Visibility_Lambda([this] { return Visible.IsEmpty() ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
							+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 10)
							[ Icon("Icons.Search", Theme.Muted, 22) ]
							+ SVerticalBox::Slot().AutoHeight()
							[
								SNew(STextBlock).Font(Theme.Strong).ColorAndOpacity(Theme.Muted)
								.Text_Lambda([this]
								{
									if (!Rows.IsEmpty()) { return LOCTEXT("NoMatch", "No matches. Clear the filter to see all changes."); }
									if (!bRead) { return LOCTEXT("Unavailable", "Review unavailable"); }
									return bHistory ? LOCTEXT("NoLoss", "No changes in this report") : LOCTEXT("NoEdits", "No writable differences");
								})
							]
						]
					]
				];
			}

			TSharedRef<SWidget> Diagnostics()
			{
				return SAssignNew(Details, SExpandableArea).InitiallyCollapsed(true)
					.BorderImage(&Theme.Surface).BodyBorderImage(&Theme.Surface)
					.HeaderPadding(FMargin(12, 7)).Padding(FMargin(14, 4, 14, 10))
					.HeaderContent()
					[
						SNew(STextBlock).Font(Theme.Label).ColorAndOpacity(Theme.Muted)
						.Text(LOCTEXT("Details", "Skipped changes and diagnostics"))
					]
					.BodyContent()
					[
						SNew(SBox).MaxDesiredHeight(104)
						[
							SNew(SScrollBox)
							+ SScrollBox::Slot()
							[
								SAssignNew(Reasons, STextBlock).Font(Theme.Caption).ColorAndOpacity(Theme.Text)
								.AutoWrapText(true).WrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping)
							]
						]
					];
			}

			TSharedRef<SWidget> Notice()
			{
				return SNew(SBorder).BorderImage(&Theme.Tint).Padding(FMargin(12, 9))
					.BorderBackgroundColor_Lambda([this] { return bWarning ? Theme.Caution : Theme.Panel; })
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Top).Padding(0, 0, 9, 0)
						[
							SNew(SImage).Image_Lambda([this] { return FAppStyle::GetBrush(bWarning ? "Icons.Warning" : "Icons.Info"); })
							.ColorAndOpacity_Lambda([this] { return bWarning ? Theme.Amber : Theme.Mint; })
						]
						+ SHorizontalBox::Slot().FillWidth(1)
						[
							SNew(SBox).MaxDesiredHeight(72)
							[
								SAssignNew(StatusScroll, SScrollBox)
								+ SScrollBox::Slot()
								[
									SAssignNew(Status, STextBlock).Tag(TEXT("DreamFX.Pull.Notice")).Font(Theme.Body)
									.ColorAndOpacity_Lambda([this] { return bWarning ? Theme.Amber : Theme.Text; })
									.AutoWrapText(true).WrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping)
								]
							]
						]
					];
			}

			TSharedRef<SWidget> Actions()
			{
				const auto Bar = SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(0, 0, 10, 0)
					[
						SAssignNew(Count, STextBlock).Tag(TEXT("DreamFX.Pull.Count")).Font(Theme.Body)
						.AutoWrapText(true)
					]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SButton).ButtonStyle(&Theme.Secondary).ContentPadding(FMargin(16, 8))
						.OnClicked_Lambda([this]
						{
							if (const auto Window = FSlateApplication::Get().FindWidgetWindow(AsShared()))
							{
								Window->RequestDestroyWindow();
							}
							return FReply::Handled();
						})
						[ SNew(STextBlock).Text(LOCTEXT("Close", "Close")).Font(Theme.Strong).ColorAndOpacity(FSlateColor::UseForeground()) ]
					];
				if (!bHistory)
				{
					Bar->AddSlot().AutoWidth().Padding(8, 0, 0, 0)
					[
						SNew(SButton).Tag(TEXT("DreamFX.Pull.Save")).ButtonStyle(&Theme.Primary).ContentPadding(FMargin(16, 8))
						.IsEnabled_Lambda([this] { return bCanSelect && !Selected.IsEmpty(); })
						.OnClicked(this, &SReview::Save)
						[ ActionLabel("Icons.Save", LOCTEXT("Save", "Write Selected to Source")) ]
					];
				}
				return Bar;
			}

			void SetNotice(const FText& Message, bool bWarn)
			{
				bWarning = bWarn;
				Status->SetText(Message);
				StatusScroll->ScrollToStart();
			}

			void Refresh()
			{
				Rows.Reset();
				Selected.Reset();
				Details->SetVisibility(EVisibility::Collapsed);
				FString Error;
				FBuildLossReview Report;
				bRead = bHistory ? Source.ReadHistory(Report, Error) : Source.ReadChanges(Review, Error);
				bCanSelect = bRead && !bHistory;
				if (!bRead)
				{
					Path->SetText(FText::FromString(Source.Package));
					Summary->SetColorAndOpacity(Theme.Amber);
					Summary->SetText(bHistory ? LOCTEXT("ReportUnavailable", "Could not read the latest report")
						: LOCTEXT("SourceUnavailable", "Could not compare the system and source"));
					SetNotice(FText::FromString(Error), true);
				}
				else if (bHistory) { ShowHistory(Report); }
				else { ShowChanges(); }
				Path->SetToolTipText(Path->GetText());
				Filter();
			}

			void ShowChanges()
			{
				const FPullResult& Result = Review.Preview;
				Path->SetText(FText::FromString(Review.Source.Path));
				Summary->SetColorAndOpacity(Theme.Muted);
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
				SetNotice(!Review.Baseline.bLoaded
					? LOCTEXT("First", "No previous write-back baseline. Check both values before choosing which source literals to replace.")
					: LOCTEXT("Values", "Only checked values will be written. Structural changes are report-only."), !Review.Baseline.bLoaded);
			}

			void ShowHistory(const FBuildLossReview& Report)
			{
				Path->SetText(FText::FromString(FPaths::ConvertRelativePathToFull(Report.ReportPath)));
				Summary->SetColorAndOpacity(Report.bSaveRecorded ? Theme.Mint : Theme.Amber);
				Summary->SetText(Outcome(Report));
				SetNotice(FText::Format(LOCTEXT("Historical", "Latest report from {0} UTC. The current asset may have changed since then."),
					FText::FromString(Report.Recorded.ToString())), false);
				for (const FBuildLossReview::FLoss& Loss : Report.Losses)
				{
					const auto Row = MakeShared<FRow>();
					Row->Field = Loss.Display;
					Row->Kind = KindLabel(Loss.Kind);
					Row->Context = Loss.Fact;
					Row->Old = Loss.OldValue;
					Row->New = Loss.Kind == TEXT("missing") ? Row->Kind : Loss.NewValue;
					Rows.Add(Row);
				}
			}

			void Filter()
			{
				Visible.Reset();
				for (const FItem& Row : Rows)
				{
					if (Query.IsEmpty() || Row->Field.Contains(Query) || Row->Context.Contains(Query)
						|| Row->Old.Contains(Query) || Row->New.Contains(Query) || Row->Kind.Contains(Query))
					{
						Visible.Add(Row);
					}
				}
				List->RequestListRefresh();
				List->ScrollToTop();
				UpdateCount();
			}

			void UpdateCount()
			{
				VisibleChecks = 0;
				for (const FItem& Item : Visible) { VisibleChecks += Selected.Contains(Item->Index); }
				const int32 Hidden = Selected.Num() - VisibleChecks;
				Count->SetColorAndOpacity(Hidden > 0 ? Theme.Amber : Selected.IsEmpty() ? Theme.Muted : Theme.Mint);
				if (bHistory)
				{
					Count->SetText(FText::Format(LOCTEXT("HistoryCount", "{0} of {1} changes shown   ·   Read only"),
						Visible.Num(), Rows.Num()));
				}
				else if (Hidden > 0)
				{
					Count->SetText(FText::Format(LOCTEXT("Hidden", "{0} of {1} shown   ·   {2} selected, including {3} hidden"),
						Visible.Num(), Rows.Num(), Selected.Num(), Hidden));
				}
				else
				{
					Count->SetText(FText::Format(LOCTEXT("Selection", "{0} of {1} shown   ·   {2} selected"),
						Visible.Num(), Rows.Num(), Selected.Num()));
				}
			}

			ECheckBoxState AllChecked() const
			{
				return VisibleChecks == 0 ? ECheckBoxState::Unchecked
					: (VisibleChecks == Visible.Num() ? ECheckBoxState::Checked : ECheckBoxState::Undetermined);
			}

			void SetSelected(const FItem& Item, ECheckBoxState State)
			{
				if (State == ECheckBoxState::Checked) { Selected.Add(Item->Index); }
				else { Selected.Remove(Item->Index); }
			}

			void ToggleVisible(ECheckBoxState State)
			{
				if (!bCanSelect) { return; }
				for (const FItem& Item : Visible) { SetSelected(Item, State); }
				UpdateCount();
			}

			TSharedRef<SWidget> Cell(const FString& Value, const FSlateFontInfo& Font, FLinearColor Color) const
			{
				const FText Text = FText::FromString(Value);
				return SNew(STextBlock).Text(Text).ToolTipText(Text).Font(Font).ColorAndOpacity(Color)
					.AutoWrapText(true).WrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping);
			}

			TSharedRef<ITableRow> MakeRow(FItem Item, const TSharedRef<STableViewBase>& Owner)
			{
				const auto Field = SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()[ Cell(Item->Field, Theme.Strong, Theme.Text) ]
					+ SVerticalBox::Slot().AutoHeight().Padding(0, 3, 0, 0)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Top)
						[
							SNew(STextBlock).Text(FText::FromString(Item->Kind)).Font(Theme.Label).ColorAndOpacity(Theme.Amber)
							.Visibility(bHistory ? EVisibility::Visible : EVisibility::Collapsed)
						]
						+ SHorizontalBox::Slot().FillWidth(1).Padding(bHistory ? 8 : 0, 0, 0, 0)
						[ Cell(Item->Context, Theme.Caption, Theme.Muted) ]
					];
				TSharedRef<SWidget> Content = Columns(Field, Cell(Item->Old, Theme.Body, Theme.Text),
					Cell(Item->New, Theme.Strong, bHistory ? Theme.Amber : Theme.Mint));
				if (!bHistory)
				{
					Content = SNew(SCheckBox).Tag(TEXT("DreamFX.Pull.Row")).Style(&Theme.Check)
						.CheckBoxContentUsesAutoWidth(false).CheckBoxImageVAlign(VAlign_Center).Padding(FMargin(12, 0, 0, 0))
						.IsEnabled_Lambda([this] { return bCanSelect; })
						.IsChecked_Lambda([this, Item]
						{
							return Selected.Contains(Item->Index) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
						})
						.OnCheckStateChanged_Lambda([this, Item](ECheckBoxState State)
						{
							if (!bCanSelect || !Rows.IsValidIndex(Item->Index) || Rows[Item->Index] != Item) { return; }
							SetSelected(Item, State);
							UpdateCount();
						})
						[ Content ];
				}
				return SNew(STableRow<FItem>, Owner).Style(&Theme.Row).Padding(0)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(SBorder).BorderImage(&Theme.Flat).Padding(FMargin(14, 10))
						.BorderBackgroundColor_Lambda([this, Item]() -> FSlateColor
						{
							return Selected.Contains(Item->Index) ? Theme.Selected : FLinearColor::Transparent;
						})
						[ Content ]
					]
					+ SVerticalBox::Slot().AutoHeight()
					[ SNew(SBox).HeightOverride(1)[ SNew(SImage).Image(&Theme.Flat).ColorAndOpacity(Theme.Line) ] ]
				];
			}

			FReply Save()
			{
				if (!bCanSelect || Selected.IsEmpty()) { return FReply::Handled(); }
				FString Backup, Message;
				const int32 Written = Selected.Num();
				if (Review.Apply(Source.System.Get(), Selected, Backup, Message))
				{
					Refresh();
					const FText Result = FText::Format(LOCTEXT("Saved", "Wrote {0} values. Backup saved at {1}  {2}"),
						Written, FText::FromString(Backup), FText::FromString(Message));
					SetNotice(bRead ? Result : FText::Format(LOCTEXT("AfterWrite", "{0}\n{1}"), Result, Status->GetText()),
						!Message.IsEmpty() || !bRead);
				}
				else
				{
					Selected.Reset();
					bCanSelect = false;
					UpdateCount();
					SetNotice(FText::Format(LOCTEXT("ReviewAgain", "Write blocked. Refresh before selecting again.\n{0}"),
						FText::FromString(Message)), true);
				}
				return FReply::Handled();
			}

			FTheme Theme;
			FSource Source;
			bool bHistory = false;
			bool bRead = false;
			bool bCanSelect = false;
			bool bWarning = false;
			int32 VisibleChecks = 0;
			FPullSelection Review;
			TArray<FItem> Rows;
			TArray<FItem> Visible;
			TSet<int32> Selected;
			FString Query;
			TSharedPtr<SListView<FItem>> List;
			TSharedPtr<STextBlock> Path, Summary, Status, Reasons, Count;
			TSharedPtr<SScrollBox> StatusScroll;
			TSharedPtr<SExpandableArea> Details;
		};

		TSharedRef<SWidget> CreatePanel(FSource Source)
		{
			return SNew(SReview, MoveTemp(Source));
		}
	}

	TSharedRef<SWidget> FDreamFXPullReview::CreateContent(UNiagaraSystem* System, bool bLossHistory)
	{
		PullReview::FSource Source;
		Source.System = System;
		Source.Package = IsValid(System) ? System->GetOutermost()->GetName() : FString();
		if (bLossHistory)
		{
			Source.ReadHistory = [Weak = Source.System](FBuildLossReview& Report, FString& Error)
			{
				if (!Weak.IsValid()) { Error = LOCTEXT("Closed", "The system is no longer available.").ToString(); return false; }
				return Report.ReadLatest(FPaths::ProjectSavedDir() / TEXT("DreamFX/BuildSafety"),
					Weak->GetOutermost()->GetName(), Error);
			};
		}
		else
		{
			Source.ReadChanges = [Weak = Source.System](FPullSelection& Review, FString& Error)
			{
				if (!Weak.IsValid()) { Error = LOCTEXT("Closed", "The system is no longer available.").ToString(); return false; }
				return Review.Read(Weak.Get(), Error);
			};
		}
		return PullReview::CreatePanel(MoveTemp(Source));
	}

	void FDreamFXPullReview::Open(UNiagaraSystem* System, bool bLossHistory)
	{
		if (!IsValid(System)) { return; }
		const auto Window = SNew(SWindow)
			.Title(bLossHistory ? LOCTEXT("HistoryTitle", "DreamFX · Latest Build Safety Report")
				: LOCTEXT("Title", "DreamFX · Write Back to Source"))
			.ClientSize(FVector2D(990, 620)).MinWidth(680).MinHeight(460)
			.SupportsMinimize(false).SupportsMaximize(true)
			[ CreateContent(System, bLossHistory) ];
		FSlateApplication::Get().AddModalWindow(Window, nullptr);
	}
}

#undef LOCTEXT_NAMESPACE
