#include "UI/DreamFXPullReview.h"

#include "Framework/Application/SlateApplication.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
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

		FText ReviewText(const FText& Default, const TCHAR* Chinese)
		{
			return FInternationalization::Get().GetCurrentLanguage()->GetTwoLetterISOLanguageName() == TEXT("zh")
				? FText::AsCultureInvariant(Chinese) : Default;
		}

		FText WindowTitle(bool bHistory)
		{
			return bHistory
				? ReviewText(LOCTEXT("HistoryTitle", "DreamFX · Latest Build Safety Report"), TEXT("DreamFX · 最新构建安全报告"))
				: ReviewText(LOCTEXT("Title", "DreamFX · Write Back to Source"), TEXT("DreamFX · 写回源文件"));
		}

		FText Outcome(const FBuildLossReview& Report)
		{
			if (Report.Decision == TEXT("refused"))
			{
				return ReviewText(LOCTEXT("Refused", "Save refused. Changes below were proposed."), TEXT("已阻止保存。下方更改未写入资产。"));
			}
			if (Report.Decision == TEXT("backupFailed"))
			{
				return ReviewText(LOCTEXT("BackupFailed", "Backup failed. Save blocked."), TEXT("备份失败，已阻止保存。"));
			}
			return Report.bSaveRecorded
				? ReviewText(LOCTEXT("Recorded", "Confirmed. A successful save was recorded for this run."), TEXT("已确认更改，记录显示本次保存成功。"))
				: ReviewText(LOCTEXT("Unverified", "Confirmed. No matching save record was found."), TEXT("已确认更改，但未找到匹配的保存记录。"));
		}

		FString KindLabel(const FString& Kind)
		{
			if (Kind == TEXT("missing")) { return ReviewText(LOCTEXT("Missing", "Removed"), TEXT("移除")).ToString(); }
			if (Kind == TEXT("suspected")) { return ReviewText(LOCTEXT("Suspected", "Possible loss"), TEXT("可能丢失")).ToString(); }
			if (Kind == TEXT("deterministic")) { return ReviewText(LOCTEXT("Changed", "Changed"), TEXT("值变更")).ToString(); }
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
						[ Icon(bHistory ? "Icons.Lock" : "Icons.Edit", Theme.Accent, 20) ]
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
								.Text(bHistory
									? ReviewText(LOCTEXT("Safety", "Build Safety Report"), TEXT("构建安全报告"))
									: ReviewText(LOCTEXT("WriteBack", "Write Back to Source"), TEXT("写回源文件")))
							]
							+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(12, 0, 0, 0)
							[
								SNew(STextBlock).Font(Theme.Strong).ColorAndOpacity(Theme.Accent)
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
						.ToolTipText(bHistory ? ReviewText(LOCTEXT("ReloadHistory", "Read the latest report for this system"), TEXT("重新读取此系统的最新报告"))
							: ReviewText(LOCTEXT("RefreshHint", "Read again and clear the selection"), TEXT("重新比较并清空选择")))
						.OnClicked_Lambda([this] { Refresh(); return FReply::Handled(); })
						[ ActionLabel("Icons.Refresh", ReviewText(LOCTEXT("Refresh", "Refresh"), TEXT("刷新"))) ]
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
							.HintText(ReviewText(LOCTEXT("Search", "Filter fields or values"), TEXT("按字段或值筛选")))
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
					SNew(STextBlock).Font(Theme.Label).ColorAndOpacity(Theme.Muted).Text(ReviewText(LOCTEXT("Field", "Field"), TEXT("字段"))),
					SNew(STextBlock).Font(Theme.Label).ColorAndOpacity(Theme.Muted).AutoWrapText(true)
						.Text(bHistory
							? ReviewText(LOCTEXT("Before", "Before build"), TEXT("构建前"))
							: ReviewText(LOCTEXT("Source", "Source (.dfs)"), TEXT("源文件（.dfs）"))),
					SNew(STextBlock).Font(Theme.Label).ColorAndOpacity(bHistory ? Theme.Warning : Theme.Accent).AutoWrapText(true)
						.Text(bHistory
							? ReviewText(LOCTEXT("Proposed", "Proposed by build"), TEXT("构建拟写入的值"))
							: ReviewText(LOCTEXT("Asset", "Asset (new value)"), TEXT("资产新值"))));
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
								.ToolTipText(ReviewText(LOCTEXT("Toggle", "Select or clear visible rows"), TEXT("全选或取消选择当前可见项")))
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
									if (!Rows.IsEmpty())
									{
										return ReviewText(LOCTEXT("NoMatch", "No matches. Clear the filter to see all changes."), TEXT("没有匹配项，清空筛选即可查看全部更改。"));
									}
									if (!bRead) { return ReviewText(LOCTEXT("Unavailable", "Review unavailable"), TEXT("暂时无法查看")); }
									return bHistory
										? ReviewText(LOCTEXT("NoLoss", "No changes in this report"), TEXT("此报告没有变更记录"))
										: ReviewText(LOCTEXT("NoEdits", "No writable differences"), TEXT("没有可写回的差异"));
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
						.Text(ReviewText(LOCTEXT("Details", "Skipped changes and diagnostics"), TEXT("已跳过的更改与诊断")))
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
							.ColorAndOpacity_Lambda([this] { return bWarning ? Theme.Warning : Theme.Accent; })
						]
						+ SHorizontalBox::Slot().FillWidth(1)
						[
							SNew(SBox).MaxDesiredHeight(72)
							[
								SAssignNew(StatusScroll, SScrollBox)
								+ SScrollBox::Slot()
								[
									SAssignNew(Status, STextBlock).Tag(TEXT("DreamFX.Pull.Notice")).Font(Theme.Body)
									.ColorAndOpacity_Lambda([this] { return bWarning ? Theme.Warning : Theme.Text; })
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
						[ SNew(STextBlock).Text(ReviewText(LOCTEXT("Close", "Close"), TEXT("关闭")))
							.Font(Theme.Strong).ColorAndOpacity(FSlateColor::UseForeground()) ]
					];
				if (!bHistory)
				{
					Bar->AddSlot().AutoWidth().Padding(8, 0, 0, 0)
					[
						SNew(SButton).Tag(TEXT("DreamFX.Pull.Save")).ButtonStyle(&Theme.Primary).ContentPadding(FMargin(16, 8))
						.IsEnabled_Lambda([this] { return bCanSelect && !Selected.IsEmpty(); })
						.OnClicked(this, &SReview::Save)
						[ ActionLabel("Icons.Save", ReviewText(LOCTEXT("Save", "Write Selected to Source"), TEXT("将所选项写回源文件"))) ]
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
					Summary->SetColorAndOpacity(Theme.Warning);
					Summary->SetText(bHistory ? ReviewText(LOCTEXT("ReportUnavailable", "Could not read the latest report"), TEXT("无法读取最新报告"))
						: ReviewText(LOCTEXT("SourceUnavailable", "Could not compare the system and source"), TEXT("无法比较系统与源文件")));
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
				Summary->SetText(FText::Format(ReviewText(LOCTEXT("Summary",
					"{0} writable   ·   {1} kept from source   ·   {2} undeclared   ·   {3} unsupported   ·   {4} skipped stacks"),
						TEXT("可写回 {0}   ·   保留源值 {1}   ·   未声明 {2}   ·   不支持 {3}   ·   跳过 {4} 个堆栈")),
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
					? ReviewText(LOCTEXT("First", "No previous write-back baseline. Check both values before choosing which source literals to replace."),
						TEXT("暂无写回基线。请先核对两列数值，再勾选要写回的项。"))
					: ReviewText(LOCTEXT("Values", "Only checked values will be written. Structural changes are report-only."),
						TEXT("只写回勾选的值。结构变更仅供查看。")), !Review.Baseline.bLoaded);
			}

			void ShowHistory(const FBuildLossReview& Report)
			{
				Path->SetText(FText::FromString(FPaths::ConvertRelativePathToFull(Report.ReportPath)));
				Summary->SetColorAndOpacity(Report.bSaveRecorded ? Theme.Accent : Theme.Warning);
				Summary->SetText(Outcome(Report));
				SetNotice(FText::Format(ReviewText(LOCTEXT("Historical", "Latest report from {0} UTC. The current asset may have changed since then."),
					TEXT("最新报告生成于 {0} UTC。此后资产可能已有变化。")),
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
				Count->SetColorAndOpacity(Hidden > 0 ? Theme.Warning : Selected.IsEmpty() ? Theme.Muted : Theme.Accent);
				if (bHistory)
				{
					Count->SetText(FText::Format(ReviewText(LOCTEXT("HistoryCount", "{0} of {1} changes shown   ·   Read only"),
						TEXT("显示 {0} / {1} 项   ·   只读")),
						Visible.Num(), Rows.Num()));
				}
				else if (Hidden > 0)
				{
					Count->SetText(FText::Format(ReviewText(LOCTEXT("Hidden", "{0} of {1} shown   ·   {2} selected, including {3} hidden"),
						TEXT("显示 {0} / {1} 项   ·   已选 {2} 项，其中 {3} 项已隐藏")),
						Visible.Num(), Rows.Num(), Selected.Num(), Hidden));
				}
				else
				{
					Count->SetText(FText::Format(ReviewText(LOCTEXT("Selection", "{0} of {1} shown   ·   {2} selected"),
						TEXT("显示 {0} / {1} 项   ·   已选 {2} 项")),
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

			TSharedRef<SWidget> Cell(const FString& Value, const FSlateFontInfo& Font, FSlateColor Color) const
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
							SNew(STextBlock).Text(FText::FromString(Item->Kind)).Font(Theme.Label).ColorAndOpacity(Theme.Warning)
							.Visibility(bHistory ? EVisibility::Visible : EVisibility::Collapsed)
						]
						+ SHorizontalBox::Slot().FillWidth(1).Padding(bHistory ? 8 : 0, 0, 0, 0)
						[ Cell(Item->Context, Theme.Caption, Theme.Muted) ]
					];
				TSharedRef<SWidget> Content = Columns(Field, Cell(Item->Old, Theme.Body, Theme.Text),
					Cell(Item->New, Theme.Strong, bHistory ? Theme.Warning : Theme.Accent));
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
							return Selected.Contains(Item->Index) ? Theme.Selected : FSlateColor(FLinearColor::Transparent);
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
					const FText Result = FText::Format(ReviewText(LOCTEXT("Saved", "Wrote {0} values. Backup saved at {1}  {2}"),
						TEXT("已写回 {0} 项。备份位置为 {1}  {2}")),
						Written, FText::FromString(Backup), FText::FromString(Message));
					SetNotice(bRead ? Result : FText::Format(LOCTEXT("AfterWrite", "{0}\n{1}"), Result, Status->GetText()),
						!Message.IsEmpty() || !bRead);
				}
				else
				{
					Selected.Reset();
					bCanSelect = false;
					UpdateCount();
					SetNotice(FText::Format(ReviewText(LOCTEXT("ReviewAgain", "Write blocked. Refresh before selecting again.\n{0}"),
						TEXT("已阻止写回。请刷新后重新选择。\n{0}")),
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
				if (!Weak.IsValid())
				{
					Error = PullReview::ReviewText(LOCTEXT("Closed", "The system is no longer available."), TEXT("此系统已不可用。")).ToString();
					return false;
				}
				return Report.ReadLatest(FPaths::ProjectSavedDir() / TEXT("DreamFX/BuildSafety"),
					Weak->GetOutermost()->GetName(), Error);
			};
		}
		else
		{
			Source.ReadChanges = [Weak = Source.System](FPullSelection& Review, FString& Error)
			{
				if (!Weak.IsValid())
				{
					Error = PullReview::ReviewText(LOCTEXT("Closed", "The system is no longer available."), TEXT("此系统已不可用。")).ToString();
					return false;
				}
				return Review.Read(Weak.Get(), Error);
			};
		}
		return PullReview::CreatePanel(MoveTemp(Source));
	}

	void FDreamFXPullReview::Open(UNiagaraSystem* System, bool bLossHistory)
	{
		if (!IsValid(System)) { return; }
		const auto Window = SNew(SWindow)
			.Title(PullReview::WindowTitle(bLossHistory))
			.ClientSize(FVector2D(990, 620)).MinWidth(680).MinHeight(460)
			.SupportsMinimize(false).SupportsMaximize(true)
			[ CreateContent(System, bLossHistory) ];
		FSlateApplication::Get().AddModalWindow(Window, nullptr);
	}
}

#undef LOCTEXT_NAMESPACE
