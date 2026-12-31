#include "Workbench/DreamFXWorkbench.h"

#include "Workbench/SDreamFXWorkbench.h"
#include "Workbench/DreamFXTemplates.h"
#include "Workbench/SDreamFXLibraryArt.h"
#include "Workbench/SDreamFXPreview.h"
#include "Workbench/SDreamFXReview.h"
#include "AssetRegistry/AssetData.h"
#include "ContentBrowserModule.h"
#include "Framework/Application/SlateApplication.h"
#include "IContentBrowserSingleton.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Culture.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "NiagaraComponent.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UI/DreamFXAssetCommands.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"

#define WB(Chinese, English) Tr(TEXT(Chinese), TEXT(English))

namespace UE::DreamFX::Editor
{
	namespace Workbench
	{
		static TWeakPtr<SWindow> Live;
		static TOptional<bool> ChineseOverride;
		// Show three full cycles in the library. Existing assets keep their own editor playback range.
		constexpr float TemplateRange = 3.9f; // 3 x 1.3 s, rounded once to single precision.

		static FString SuggestedName(int32 Index)
		{
			const FString Base = FWorkbenchTemplates::All()[Index].Name;
			const FString Directory = FDreamFXPaths::GetProjectSourceDirectory() / TEXT("Effects");
			for (int32 Serial = 0; Serial < 1000; ++Serial)
			{
				const FString Candidate = Serial == 0 ? Base : Base + FString::Printf(TEXT("_%02d"), Serial);
				const FString Package = TEXT("/Game/Effects/") + Candidate;
				if (!FPaths::FileExists(Directory / (Candidate + TEXT(".dfs"))) &&
					!FindPackage(nullptr, *Package) && !FPackageName::DoesPackageExist(Package))
				{
					return Candidate;
				}
			}
			return Base + TEXT("_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);
		}
	}

	FText SDreamFXWorkbench::Tr(const TCHAR* Chinese, const TCHAR* English) const
	{
		return FText::FromString(bChinese ? Chinese : English);
	}

	FText SDreamFXWorkbench::WindowTitle() const
	{
		return WB("DreamFX 特效工作台", "DreamFX Workbench");
	}

	FReply SDreamFXWorkbench::OnKeyDown(const FGeometry& Geometry, const FKeyEvent& Event)
	{
		// Descendant fields, sliders and the timeline get first refusal. Leave editor shortcuts alone.
		if (HasPreview() && !Event.GetModifierKeys().AnyModifiersDown())
		{
			const FKey Key = Event.GetKey();
			if (Key == EKeys::SpaceBar)
			{
				if (!Event.IsRepeat()) { Preview->Play(!Preview->Playing()); }
				return FReply::Handled();
			}
			if (Key == EKeys::Left || Key == EKeys::Right)
			{
				Preview->Seek(Preview->Position() + (Key == EKeys::Left ? -1.f : 1.f) / 60.f);
				return FReply::Handled();
			}
		}
		return SCompoundWidget::OnKeyDown(Geometry, Event);
	}

	FText SDreamFXWorkbench::TemplateTitle(int32 Index) const
	{
		const auto& Item = FWorkbenchTemplates::All()[Index];
		if (!bChinese) { return Item.Label; }
		if (Item.Name == TEXT("NS_Cinder")) { return WB("焰火迸发", "Cinder burst"); }
		if (Item.Name == TEXT("NS_Tide")) { return WB("水波涟漪", "Tidal ring"); }
		if (Item.Name == TEXT("NS_Orbit")) { return WB("双轨螺旋", "Orbital helix"); }
		return Item.Label;
	}

	FText SDreamFXWorkbench::DisplayName() const
	{
		if (bDraft) { return TemplateTitle(Selected); }
		return Original ? FText::FromString(Original->GetName()) : WB("选择 Niagara 系统", "Select a Niagara system");
	}

	bool SDreamFXWorkbench::HasPreview() const
	{
		return Preview && Preview->Component() && Preview->Component()->GetAsset() != nullptr;
	}

	void SDreamFXWorkbench::Construct(const FArguments& Args)
	{
		bChinese = Workbench::ChineseOverride.Get(
			FInternationalization::Get().GetCurrentLanguage()->GetTwoLetterISOLanguageName() == TEXT("zh"));
		Preview = SNew(SDreamFXPreview).Tag("Preview");
		Review = SNew(SDreamFXReview)
			.OnClose(FSimpleDelegate::CreateSPLambda(this, [this]{ bReview = false; }))
			.OnResult(SDreamFXReview::FOnReviewResult::CreateSPLambda(this, [this](UNiagaraSystem* Draft)
			{
				if (Draft)
				{
					const float Position = Preview->Position();
					const bool bPlaying = Preview->Playing();
					Preview->Load(Draft, EPreviewSource::ProjectAsset, Preview->PlaybackDuration());
					Preview->Seek(Position);
					Preview->Play(bPlaying);
				}
				RefreshState();
			}));
		Layout();
		if (Args._InitialSystem) { Load(Args._InitialSystem); }
		else { SelectTemplate(0); }
	}

	void SDreamFXWorkbench::Layout()
	{
		using namespace Workbench;
		auto& T = Skin();
		const FText SavedName = Name ? Name->GetText() : FText::GetEmpty();
		ChildSlot[SNullWidget::NullWidget];
		Review->SetLanguage(bChinese);
		ChildSlot
		[
			SNew(SBorder).BorderImage(&T.Flat).BorderBackgroundColor(T.Canvas).Padding(0)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()[Header()]
				+ SVerticalBox::Slot().FillHeight(1).Padding(10, 0, 10, 0)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SBox).WidthOverride(248).Padding(0, 0, 10, 0)
						.Visibility_Lambda([this] { return bLibrary && !bSolo ? EVisibility::Visible : EVisibility::Collapsed; })
						[Library()]
					]
					+ SHorizontalBox::Slot().FillWidth(1)[StagePanel()]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SBox).WidthOverride(330).Padding(10, 0, 0, 0)
						.Visibility_Lambda([this] { return bSolo || bReview ? EVisibility::Collapsed : EVisibility::Visible; })
						[Inspector()]
					]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SBox).WidthOverride(402).Padding(10, 0, 0, 0)
						.Visibility_Lambda([this] { return bSolo || !bReview ? EVisibility::Collapsed : EVisibility::Visible; })
						[Review.ToSharedRef()]
					]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(18, 9, 18, 10)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[
						SNew(SImage).DesiredSizeOverride(FVector2D(14, 14))
						.Image_Lambda([this]{ return Skin().Icon(bMessageError ? "Error" : "Dot"); })
						.ColorAndOpacity_Lambda([this]{ return bMessageError ? Skin().Warning : Skin().Accent; })
					]
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(6, 0, 18, 0)
					[ SAssignNew(Status, STextBlock).Font(FTheme::Font(9)).OverflowPolicy(ETextOverflowPolicy::Ellipsis) ]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[ Label(WB("空格  播放 / 暂停     ·     ←  →  逐帧", "Space  Play / pause     ·     ←  →  Step"), T.Muted, 9) ]
				]
			]
		];
		if (!SavedName.IsEmpty()) { Name->SetText(SavedName); }
	}

	void SDreamFXWorkbench::ToggleLanguage()
	{
		bChinese = !bChinese;
		Workbench::ChineseOverride = bChinese;
		if (const auto Window = Workbench::Live.Pin()) { Window->SetTitle(WindowTitle()); }
		const FText Prior = Status->GetText();
		const bool bHadError = bMessageError;
		Layout();
		BuildRows();
		if (bHadError) { Message(Prior.ToString(), true); }
		else { RefreshState(); }
	}

	TSharedRef<SWidget> SDreamFXWorkbench::Header()
	{
		using namespace Workbench;
		auto& T = Skin();
		auto Reload = Press("Reload", "Reload", FText::GetEmpty(), [this]{ Refresh(); }, T.Plain);
		Reload->SetToolTipText(WB("重新加载当前系统或模板", "Reload this system or template"));
		auto Source = Press("OpenSource", "Source", WB("打开源码", "Open source"), [this]
		{
			if (Original && !bDraft) { FDreamFXCommands::OpenSource(Original.Get()); }
		}, T.Subtle, TAttribute<bool>::CreateLambda([this]{ return Original && !bDraft && FDreamFXCommands::HasProvenance(Original.Get()); }));
		Source->SetToolTipText(WB("打开此系统的 .dfs 原文件", "Open this system's .dfs file"));
		auto ReviewButton = Press("Review", "Layers", WB("审查", "Review"), [this]
		{
			bReview = bSolo || !bReview;
			bSolo = false;
			if (bReview) { Review->Open(); }
		}, T.Subtle);
		ReviewButton->SetToolTipText(WB("查看编辑器能力与系统检查结果", "Inspect editor capabilities and system checks"));
		auto Language = Press("Language", "Globe", WB("EN", "中文"), [this]{ ToggleLanguage(); }, T.Plain);
		Language->SetToolTipText(WB("切换工作台语言", "Switch workbench language"));
		auto Toggle = Press("Library", "Collapse", FText::GetEmpty(), [this]
		{
			bLibrary = bSolo || !bLibrary;
			bSolo = false;
		}, T.Plain);
		Toggle->SetToolTipText(WB("展开或收起模板库", "Show or hide the template library"));
		return SNew(SBox).HeightOverride(64).Padding(FMargin(18, 0))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[Glyph("Mark", 30, FStyleColors::PrimaryHover)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0, 0, 1).VAlign(VAlign_Center)
			[ Label(FText::FromString(TEXT("Dream")), T.Text, 15, true) ]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0,0,14,1)
			[ Label(FText::FromString(TEXT("FX")), T.Accent, 15, true) ]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[ Label(WB("特效工作台", "Workbench"), T.Muted, 10) ]
			+ SHorizontalBox::Slot().AutoWidth().Padding(12,0,12,0).VAlign(VAlign_Center)[ Toggle ]
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
			[
				SNew(SBox).MaxDesiredWidth(520)
				[
					SAssignNew(Browse, SComboButton).Tag("Browse").HasDownArrow(false).ButtonStyle(&T.Subtle)
					.ContentPadding(FMargin(12,0)).OnGetMenuContent(this, &SDreamFXWorkbench::AssetMenu)
					.ToolTipText(WB("选择一个 Niagara 系统，在副本上预览", "Browse Niagara systems and preview a private copy"))
					.ButtonContent()
					[
						SNew(SBox).HeightOverride(34)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[ Glyph("Folder", 17, T.Soft) ]
							+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(10,0)
							[ Label(TAttribute<FText>::CreateSP(this, &SDreamFXWorkbench::DisplayName), T.Text, 10, true) ]
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4,0,12,0)
							[ Label(WB("选择系统", "Browse"), T.Muted, 9) ]
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[ Glyph("Open", 13, T.Soft) ]
						]
					]
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8,0)[ Reload ]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0,0,8,0)[ Source ]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0,0,8,0)[ ReviewButton ]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[ Language ]
		];
	}

	TSharedRef<SWidget> SDreamFXWorkbench::AssetMenu()
	{
		FAssetPickerConfig Config;
		Config.Filter.ClassPaths.Add(UNiagaraSystem::StaticClass()->GetClassPathName());
		Config.SelectionMode = ESelectionMode::Single;
		Config.InitialAssetViewType = EAssetViewType::List;
		Config.bAllowNullSelection = false;
		Config.bFocusSearchBoxWhenOpened = true;
		Config.OnAssetSelected = FOnAssetSelected::CreateSPLambda(this, [this](const FAssetData& Asset)
		{
			if (!Asset.IsValid()) { return; }
			Browse->SetIsOpen(false);
			if (ConfirmSwitch())
			{
				if (auto* System = Cast<UNiagaraSystem>(Asset.GetAsset())) { Load(System); }
			}
		});
		auto& Browser = FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser").Get();
		return SNew(SBox).WidthOverride(480).HeightOverride(425)[ Browser.CreateAssetPicker(Config) ];
	}

	TSharedRef<SWidget> SDreamFXWorkbench::Library()
	{
		using namespace Workbench;
		auto& T = Skin();
		TSharedRef<SScrollBox> Cards = SNew(SScrollBox).ScrollBarThickness(FVector2D(4, 4));
		const auto Catalog = FWorkbenchTemplates::All();
		for (int32 I = 0; I < Catalog.Num(); ++I)
		{
			const auto& Entry = Catalog[I];
			const FText Detail = I == 0 ? WB("冲击火花", "Impact") : I == 1 ? WB("径向扩散", "Radial") : WB("循环轨迹", "Loop");
			Cards->AddSlot().Padding(0, 0, 0, 10)
			[
				SNew(SButton).Tag(FName(*Entry.Name)).ButtonStyle(&T.Plain).ContentPadding(0)
				.HAlign(HAlign_Fill).VAlign(VAlign_Fill)
				.OnClicked_Lambda([this, I]
				{
					if ((!bDraft || I != Selected) && ConfirmSwitch()) { SelectTemplate(I); }
					return FReply::Handled();
				})
				.ToolTipText(!bChinese ? Entry.Description : FText::FromString(I == 0 ? TEXT("调整火花数量、速度和重力") :
					I == 1 ? TEXT("调整水波半径、扭转和寿命") : TEXT("调整发射速率、圈数和高度")))
				[
					SNew(SBorder).Padding(2)
					.BorderImage_Lambda([this, I] { return Selected == I && bDraft ? &Skin().ActiveCard : &Skin().Card; })
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight()
						[
							SNew(SOverlay)
							+ SOverlay::Slot()[ SNew(SLibraryArt).Index(I) ]
							+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Top).Padding(8)
							[
								SNew(SBorder).Padding(3).BorderImage(&T.Badge).BorderBackgroundColor(FStyleColors::Select)
								.Visibility_Lambda([this, I] { return bDraft && I == Selected ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
								[ Glyph("Check", 12, FStyleColors::ForegroundHover) ]
							]
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(10, 9, 10, 10)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
							[ Label(TemplateTitle(I), T.Text, 11, true) ]
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
							[ Label(Detail, T.Muted, 9) ]
						]
					]
				]
			];
		}

		auto Create = Press("CreateSystem", "Plus", WB("创建系统", "Create system"), [this]{ CreateSystem(); },
			T.Action, TAttribute<bool>::CreateLambda([this]{ return bDraft && Name && !Name->GetText().IsEmpty() && HasPreview(); }), 36);
		Create->SetToolTipText(WB("将当前模板和调好的参数保存为新的 .dfs 和 Niagara 系统", "Create a new .dfs and system with the current template values"));
		return SNew(SBorder).BorderImage(&T.SoftRound).BorderBackgroundColor(T.Surface).Padding(14)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(1, 3, 1, 15)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[Glyph("Library", 17, T.Accent)]
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(8,0)
				[Label(WB("特效模板","Templates"), T.Text, 12, true)]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[Label(FText::AsNumber(Catalog.Num()), T.Muted, 10, true)]
			]
			+ SVerticalBox::Slot().FillHeight(1)[Cards]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 1)
			[
				SNew(SVerticalBox).Visibility_Lambda([this]{ return bDraft ? EVisibility::Visible : EVisibility::Collapsed; })
				+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,7)
				[ Label(WB("新系统名称","New system name"), T.Soft, 9, true) ]
				+ SVerticalBox::Slot().AutoHeight()
				[ SNew(SBox).HeightOverride(33)[SAssignNew(Name, SEditableTextBox).Tag("NewName").Style(&T.Edit)] ]
				+ SVerticalBox::Slot().AutoHeight().Padding(0,6,0,14)
				[ Label(FText::FromString(TEXT("/Game/Effects/")), T.Muted, 9) ]
				+ SVerticalBox::Slot().AutoHeight()[Create]
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(STextBlock).Font(FTheme::Font(9)).ColorAndOpacity(T.Muted).AutoWrapText(true)
				.Visibility_Lambda([this]{ return bDraft ? EVisibility::Collapsed : EVisibility::Visible; })
				.Text(WB("选择模板，试调后创建新系统。","Pick a template to start another system."))
			]
		];
	}

	bool SDreamFXWorkbench::ConfirmSwitch() const
	{
		if (!Review->ConfirmSwitch()) { return false; }
		return Tuning->CountChanges() == 0 || FMessageDialog::Open(EAppMsgType::YesNo,
			WB("放弃当前未应用的参数改动？", "Discard the unapplied preview changes?")) == EAppReturnType::Yes;
	}

	void SDreamFXWorkbench::SelectTemplate(int32 Index)
	{
		if (!FWorkbenchTemplates::All().IsValidIndex(Index)) { return; }
		auto Next = MakeShared<FWorkbenchTuning>();
		FString Error;
		UNiagaraSystem* System = FWorkbenchTemplates::Preview(Index, *Next, Error);
		if (!System) { Message(Error, true); return; }
		Selected = Index;
		Original.Reset(System);
		Tuning = Next;
		bDraft = true;
		Review->SetTarget(System, bDraft, Tuning);
		const FString PriorName = Name->GetText().ToString();
		const bool bAuto = PriorName.IsEmpty() || PriorName == AutoName;
		AutoName = Workbench::SuggestedName(Index);
		if (bAuto) { Name->SetText(FText::FromString(AutoName)); }
		Preview->Load(System, EPreviewSource::PrivateTemplate, Workbench::TemplateRange);
		bChangedOnly = false;
		Filter->SetText(FText::GetEmpty());
		Query.Reset();
		BuildRows();
		RefreshState();
	}

	void SDreamFXWorkbench::Load(UNiagaraSystem* System, float PreviewSeconds)
	{
		if (!IsValid(System)) { Message(WB("无法载入系统", "Could not load the system.").ToString(), true); return; }
		Original.Reset(System);
		bDraft = false;
		Name->SetText(FText::GetEmpty());
		Preview->Load(System, EPreviewSource::ProjectAsset, PreviewSeconds);
		Tuning = MakeShared<FWorkbenchTuning>();
		Tuning->Read(System);
		Review->SetTarget(System, bDraft, Tuning);
		bChangedOnly = false;
		Filter->SetText(FText::GetEmpty());
		Query.Reset();
		BuildRows();
		RefreshState();
	}

	void SDreamFXWorkbench::Refresh()
	{
		if (!ConfirmSwitch()) { return; }
		if (bDraft || !Original) { SelectTemplate(Selected); }
		else { Load(Original.Get()); }
	}

	void SDreamFXWorkbench::CreateSystem()
	{
		if (!bDraft || !HasPreview()) { return; }
		FString Path, Error;
		UNiagaraSystem* NewSystem = FWorkbenchTemplates::Create(Selected, Name->GetText().ToString(), Path, Error, Tuning.Get());
		if (NewSystem) { Load(NewSystem, Workbench::TemplateRange); }
		else { Message(Error, true); }
	}

	void SDreamFXWorkbench::Message(const FString& Text, bool bError)
	{
		bMessageError = bError;
		Status->SetColorAndOpacity(bError ? Workbench::Skin().Warning : Workbench::Skin().Muted);
		Status->SetText(FText::FromString(Text));
		Status->SetToolTipText(FText::FromString(Text));
	}

	void SDreamFXWorkbench::RefreshState()
	{
		if (!HasPreview()) { Message(WB("没有可播放的发射器", "No playable emitter. Check the system and try again.").ToString(), true); return; }
		if (bDraft) { Message(WB("模板预览    ·    创建系统前不会写入文件", "Template preview    ·    No files written until you create a system").ToString()); }
		else if (!Tuning->ReadOnlyReason.IsEmpty()) { Message(Tuning->ReadOnlyReason); }
		else
		{
			FString Relative = Tuning->Source.Path;
			FPaths::MakePathRelativeTo(Relative, *FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()));
			Message(Relative);
		}
	}

	TSharedRef<SWindow> FDreamFXWorkbench::Open(UNiagaraSystem* System)
	{
		if (TSharedPtr<SWindow> Existing = Workbench::Live.Pin())
		{
			Existing->BringToFront(true);
			const auto Body = StaticCastSharedRef<SDreamFXWorkbench>(Existing->GetContent());
			if (System && Body->ConfirmSwitch()) { Body->Load(System); }
			return Existing.ToSharedRef();
		}
		const auto Body = SNew(SDreamFXWorkbench).InitialSystem(System);
		TSharedRef<SWindow> Window = SNew(SWindow).Title(Body->WindowTitle())
			.ClientSize(FVector2D(1380, 780)).MinWidth(1080).MinHeight(530)[Body];
		Window->SetRequestDestroyWindowOverride(FRequestDestroyWindowOverride::CreateLambda(
			[Weak = TWeakPtr<SDreamFXWorkbench>(Body)](const TSharedRef<SWindow>& W)
			{
				const auto Panel = Weak.Pin();
				if (!Panel || IsEngineExitRequested() || Panel->ConfirmSwitch())
				{
					FSlateApplication::Get().RequestDestroyWindow(W);
				}
			}));
		Workbench::Live = Window;
		FSlateApplication::Get().AddWindow(Window);
		return Window;
	}

	void FDreamFXWorkbench::Shutdown()
	{
		if (TSharedPtr<SWindow> Existing = Workbench::Live.Pin())
		{
			Existing->SetRequestDestroyWindowOverride(FRequestDestroyWindowOverride());
			Existing->RequestDestroyWindow();
		}
		Workbench::Live.Reset();
	}
}

#undef WB
