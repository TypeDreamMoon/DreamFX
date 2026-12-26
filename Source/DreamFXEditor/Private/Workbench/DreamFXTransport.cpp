#include "Workbench/SDreamFXWorkbench.h"

#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitterHandle.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SOverlay.h"
#include "Workbench/SDreamFXTimeline.h"

#define WB(Chinese, English) Tr(TEXT(Chinese), TEXT(English))

namespace UE::DreamFX::Editor
{
	TSharedRef<SWidget> SDreamFXWorkbench::PresetMenu(FName Category)
	{
		FMenuBuilder Menu(true, nullptr);
		auto Item = [&](FText Text, bool bSelected, TFunction<void()> Action)
		{
			Menu.AddMenuEntry(Text, FText::GetEmpty(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [Fn = MoveTemp(Action)] { Fn(); }),
					FCanExecuteAction(), FIsActionChecked::CreateLambda([bSelected]{ return bSelected; })),
				NAME_None, EUserInterfaceActionType::RadioButton);
		};
		if (Category == "Speed")
		{
			for (float Rate : {.25f, .5f, 1.f, 1.5f, 2.f})
			{
				Item(FText::FromString(FString::Printf(TEXT("%g×"), Rate)), Preview->PlaybackRate() == Rate,
					[this, Rate]{ Preview->SetPlaybackRate(Rate); });
			}
		}
		else if (Category == "Camera")
		{
			for (auto Mode : {EPreviewCamera::Perspective, EPreviewCamera::Front, EPreviewCamera::Top})
			{
				Item(Mode == EPreviewCamera::Perspective ? WB("透视","Perspective") :
					Mode == EPreviewCamera::Front ? WB("正面","Front") : WB("顶部","Top"),
					Preview->Camera() == Mode, [this, Mode]{ Preview->SetCamera(Mode); });
			}
		}
		else
		{
			for (auto Mode : {EPreviewBackdrop::Studio, EPreviewBackdrop::Black, EPreviewBackdrop::Slate})
			{
				Item(Mode == EPreviewBackdrop::Studio ? WB("深蓝影棚","Studio") :
					Mode == EPreviewBackdrop::Black ? WB("纯黑","Black") : WB("灰色","Slate"),
					Preview->Backdrop() == Mode, [this, Mode]{ Preview->SetBackdrop(Mode); });
			}
		}
		return Menu.MakeWidget();
	}

	namespace Workbench
	{
		static TSharedRef<SWidget> Popup(FName Tag, FName Icon, TAttribute<FText> LabelText,
			FOnGetContent Content, FText Hint)
		{
			auto& T = Skin();
			auto Box = SNew(SHorizontalBox);
			if (!Icon.IsNone())
			{
				Box->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0,0,6,0)[Glyph(Icon, 16, T.Soft)];
			}
			Box->AddSlot().AutoWidth().VAlign(VAlign_Center)[ Label(LabelText, T.Text, 9, true) ];
			Box->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(5,0,0,0)[Glyph("Open", 12, T.Muted)];
			return SNew(SComboButton).Tag(Tag).HasDownArrow(false).ButtonStyle(&T.Plain)
				.ContentPadding(FMargin(8, 0)).OnGetMenuContent(Content).ToolTipText(Hint)
				.ButtonContent()[SNew(SBox).HeightOverride(30).VAlign(VAlign_Center)[Box]];
		}

		static TSharedRef<SButton> Tool(FName Tag, FName Icon, FText Tip, TFunction<void()> Action,
			TFunction<bool()> Active = {})
		{
			return SNew(SButton).Tag(Tag).ButtonStyle(&Skin().Plain).ContentPadding(0).ToolTipText(Tip)
				.OnClicked_Lambda([Fn = MoveTemp(Action)]{ Fn(); return FReply::Handled(); })
				[
					SNew(SBox).WidthOverride(30).HeightOverride(30)
					[
						SNew(SBorder).BorderImage(&Skin().Round).Padding(6)
						.BorderBackgroundColor_Lambda([Active]{ return Active && Active() ? Skin().Selection : FSlateColor(FLinearColor::Transparent); })
						[ SNew(SImage).Image(Skin().Icon(Icon)).ColorAndOpacity_Lambda(
							[Active]{ return Active && Active() ? Skin().Accent : Skin().Soft; }) ]
					]
				];
		}
	}

	TSharedRef<SWidget> SDreamFXWorkbench::StagePanel()
	{
		using namespace Workbench;
		const auto& T = Skin();
		const auto CameraName = TAttribute<FText>::CreateLambda([this]
		{
			return Preview->Camera() == EPreviewCamera::Perspective ? WB("透视","Perspective") :
				Preview->Camera() == EPreviewCamera::Front ? WB("正面","Front") : WB("顶部","Top");
		});
		const auto ThemeName = TAttribute<FText>::CreateLambda([this]
		{
			return Preview->Backdrop() == EPreviewBackdrop::Studio ? WB("影棚","Studio") :
				Preview->Backdrop() == EPreviewBackdrop::Black ? WB("纯黑","Black") : WB("灰色","Slate");
		});
		return SNew(SBorder).BorderImage(&T.SoftRound).BorderBackgroundColor(T.Surface).Padding(0)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(7, 7)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()
				[ Popup("Camera", "Camera", CameraName, FOnGetContent::CreateSP(this, &SDreamFXWorkbench::PresetMenu, FName("Camera")),
					WB("切换视角", "Choose a view")) ]
				+ SHorizontalBox::Slot().AutoWidth()
				[ Popup("Backdrop", "Backdrop", ThemeName, FOnGetContent::CreateSP(this, &SDreamFXWorkbench::PresetMenu, FName("Backdrop")),
					WB("切换背景", "Choose a backdrop")) ]
				+ SHorizontalBox::Slot().FillWidth(1)[ SNullWidget::NullWidget ]
				+ SHorizontalBox::Slot().AutoWidth()
				[ Tool("Grid", "Grid", WB("地面网格", "Floor grid"), [this]{ Preview->ToggleGrid(); }, [this]{ return Preview->GridVisible(); }) ]
				+ SHorizontalBox::Slot().AutoWidth().Padding(3,0)
				[ Tool("Inspect", "Bounds", WB("包围盒与粒子统计","Bounds and statistics"), [this]{ Preview->ToggleBounds(); },
					[this]{ return Preview->BoundsVisible(); }) ]
				+ SHorizontalBox::Slot().AutoWidth()
				[ Tool("Frame", "Frame", WB("居中显示当前特效","Frame current bounds"), [this]{ Preview->Frame(); }) ]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6,0)
				[ SNew(SBox).WidthOverride(1).HeightOverride(16)[SNew(SImage).Image(&T.Flat).ColorAndOpacity(T.Edge)] ]
				+ SHorizontalBox::Slot().AutoWidth()
				[ Tool("Solo", "Focus", WB("专注预览，隐藏两侧面板","Focus preview and hide side panels"), [this]{ bSolo = !bSolo; }, [this]{ return bSolo; }) ]
			]
			+ SVerticalBox::Slot().FillHeight(1)
			[
				SNew(SOverlay)
				+ SOverlay::Slot()[Preview.ToSharedRef()]
				+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Top).Padding(15)
				[
					SNew(SBorder).BorderImage(&T.Round).BorderBackgroundColor(FStyleColors::Panel)
					.Visibility_Lambda([this] { return Preview->BoundsVisible() && Preview->ParticleCount() >= 0 ?
						EVisibility::HitTestInvisible : EVisibility::Collapsed; }).Padding(FMargin(11, 8))
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight()
						[
							SNew(STextBlock).Font(FTheme::Font(10, true)).ColorAndOpacity(T.Accent).Text_Lambda([this]
							{
								const FText Count = FText::AsNumber(Preview->ParticleCount());
								return FText::Format(Preview->HasGpuParticles() ? WB("约 {0} 个粒子","~{0} particles") :
									WB("{0} 个粒子","{0} particles"), Count);
							})
						]
						+ SVerticalBox::Slot().AutoHeight().Padding(0,3,0,0)
						[
							SNew(STextBlock).Font(FTheme::Font(9)).ColorAndOpacity(T.Soft).Text_Lambda([this]
							{
								FString Dims, Rest;
								Preview->Metrics().ToString().Split(TEXT("\n"), &Dims, &Rest);
								// The stats sample may precede the transport by a frame.
								const int32 Separator = Dims.Find(TEXT("|"));
								if (Separator != INDEX_NONE) { Dims.RightChopInline(Separator + 1); Dims.TrimStartInline(); }
								return FText::FromString(Dims);
							})
						]
					]
				]
				+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
				[
					SNew(STextBlock).ColorAndOpacity(T.Muted).Text(WB("选择系统或模板开始预览","Choose a system or template"))
					.Visibility_Lambda([this]{ return HasPreview() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
				]
				+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Bottom).Padding(14)
				[
					SNew(STextBlock).ColorAndOpacity(T.Muted).Font(FTheme::Font(9))
					.ToolTipText_Lambda([this]{ return Preview->Metrics(); })
					.Text_Lambda([this]
					{
						if (!Original) { return FText::GetEmpty(); }
						return FText::Format(WB("{0} 个发射器","Emitters   {0}"), FText::AsNumber(Original->GetEmitterHandles().Num()));
					})
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(15, 11, 15, 12)[Transport()]
		];
	}

	TSharedRef<SWidget> SDreamFXWorkbench::Transport()
	{
		using namespace Workbench;
		const auto& T = Skin();
		return SNew(SVerticalBox).IsEnabled_Lambda([this]{ return HasPreview(); })
			+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,8)
			[ SNew(STimeline).Tag("Timeline").Stage(Preview).ToolTipText(WB("拖动定位，方向键逐帧，空格播放或暂停","Scrub, step with arrows or press Space to play")) ]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
				[
					SNew(STextBlock).Font(FTheme::Font(10,true)).ColorAndOpacity(T.Soft)
					.Text_Lambda([this]{ return FText::FromString(FString::Printf(TEXT("%.2f  /  %.2f s"), Preview->Position(), Preview->PlaybackDuration())); })
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[ Tool("Replay", "Loop", WB("从头播放","Restart"), [this]{ Preview->Replay(); }) ]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4,0,10,0)
				[ Tool("Back", "Prev", WB("后退一帧","Previous frame"), [this]{ Preview->Seek(Preview->Position() - 1.f/60.f); }) ]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SButton).Tag("PlayPause").ButtonStyle(&T.Play).ContentPadding(0)
					.ToolTipText_Lambda([this]{ return Preview->Playing() ? WB("暂停","Pause") : WB("播放","Play"); })
					.OnClicked_Lambda([this]{ Preview->Play(!Preview->Playing()); return FReply::Handled(); })
					[
						SNew(SBox).WidthOverride(38).HeightOverride(38).Padding(9)
						[ SNew(SImage).Image_Lambda([this]{ return Skin().Icon(Preview->Playing() ? "Pause" : "Play"); }).ColorAndOpacity(FSlateColor::UseForeground()) ]
					]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(10,0,38,0)
				[ Tool("Step", "Next", WB("前进一帧","Next frame"), [this]{ Preview->Seek(Preview->Position() + 1.f/60.f); }) ]
				+ SHorizontalBox::Slot().FillWidth(1).HAlign(HAlign_Right).VAlign(VAlign_Center)
				[
					Popup("Speed", NAME_None, TAttribute<FText>::CreateLambda([this]
						{ return FText::FromString(FString::Printf(TEXT("%g×"), Preview->PlaybackRate())); }),
						FOnGetContent::CreateSP(this, &SDreamFXWorkbench::PresetMenu, FName("Speed")), WB("播放速度","Playback speed"))
				]
			];
	}
}

#undef WB
