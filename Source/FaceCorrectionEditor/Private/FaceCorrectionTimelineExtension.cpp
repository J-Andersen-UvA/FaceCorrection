#if WITH_HANDPOSE_TIMELINE

#include "FaceCorrectionTimelineExtension.h"
#include "FaceCorrectionPreviewBuilder.h"
#include "FaceCorrectionRuleSet.h"

#include "Algo/MaxElement.h"
#include "Animation/AnimCurveTypes.h"
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequenceBase.h"
#include "AssetRegistry/AssetData.h"
#include "ContentBrowserModule.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "DragAndDrop/DecoratedDragDropOp.h"
#include "IContentBrowserSingleton.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/MessageDialog.h"
#include "PropertyCustomizationHelpers.h"
#include "Rendering/DrawElements.h"
#include "Styling/AppStyle.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#if WITH_PIPER_TTS
#include "PiperBlueprintLibrary.h"
#include "PiperTTSTypes.h"
#endif

namespace
{
const TCHAR* configSection = TEXT("FaceCorrectionTimeline");
const TCHAR* configKey = TEXT("LastConfigAsset");
const TCHAR* enabledKey = TEXT("TimelineEnabled");
constexpr float faceLaneHeight = 152.0f;
constexpr float faceLanePaintHeight = 148.0f;
constexpr FLinearColor unsegmentedLaneColor(0.12f, 0.12f, 0.12f, 1.0f);
constexpr float wordTop = 6.0f;
constexpr float wordBlendHandleTop = 18.0f;
constexpr float visemeTop = 38.0f;
constexpr float visemeHeight = 32.0f;
constexpr float boundaryHandleTop = 72.0f;
constexpr float influenceGraphTop = 86.0f;
constexpr float influenceGraphMiddle = 108.0f;
constexpr float influenceGraphBottom = 130.0f;
constexpr float transitionHandleCenterY = 141.0f;
constexpr float mouthBlendHandleRowTop = (influenceGraphBottom + transitionHandleCenterY) * 0.5f;
constexpr int32 influenceCurveSamples = 48;
constexpr FLinearColor tongueCurveColor(0.27f, 0.94f, 0.72f, 1.0f);
constexpr FLinearColor plosiveCurveColor(1.0f, 0.67f, 0.28f, 1.0f);
constexpr FLinearColor inactiveGestureColor(0.52f, 0.52f, 0.55f, 0.82f);

int32 getBaseVisemeDuration(const UFaceCorrectionConfig& config, const FName visemeId)
{
    const FFaceCorrectionVisemeDefinition* definition = config.findViseme(visemeId);
    return FMath::Max(1, definition != nullptr
        ? definition->defaultDurationFrames : config.fallbackVisemeDurationFrames);
}

int32 getVisemeMidpoint(const FFaceCorrectionVisemeBlock& viseme)
{
    return viseme.startFrame + (viseme.endFrame - viseme.startFrame) / 2;
}

void layoutWordVisemes(
    const UFaceCorrectionConfig& config,
    const TArray<double>& durationScales,
    FFaceCorrectionWordBlock& word)
{
    const int32 count = word.visemes.Num();
    const int32 totalDuration = word.endFrame - word.startFrame + 1;
    TArray<double> weights;
    weights.Reserve(count);
    const double maxScale = *Algo::MaxElement(durationScales);
    double totalWeight = 0.0;
    for (int32 index = 0; index < count; ++index)
    {
        const double weight = getBaseVisemeDuration(config, word.visemes[index].visemeId) *
            (durationScales[index] / maxScale);
        weights.Add(weight);
        totalWeight += weight;
    }

    const int32 existingTransitions = word.transitions.Num();
    for (int32 index = 0; index < existingTransitions; ++index)
    {
        FFaceCorrectionVisemeTransition& transition = word.transitions[index];
        transition.blendStartFrame -= getVisemeMidpoint(word.visemes[index]);
        transition.blendEndFrame -= getVisemeMidpoint(word.visemes[index + 1]);
    }
    word.transitions.SetNum(FMath::Max(0, count - 1));

    double accumulatedWeight = 0.0;
    int32 childStart = word.startFrame;
    for (int32 index = 0; index < count; ++index)
    {
        accumulatedWeight += weights[index];
        int32 childEndExclusive = index == count - 1 ? word.endFrame + 1
            : word.startFrame + FMath::RoundToInt(accumulatedWeight / totalWeight * totalDuration);
        if (totalDuration >= count)
        {
            const int32 remaining = count - index - 1;
            childEndExclusive = FMath::Clamp(childEndExclusive, childStart + 1, word.endFrame + 1 - remaining);
        }
        FFaceCorrectionVisemeBlock& viseme = word.visemes[index];
        viseme.startFrame = FMath::Clamp(childStart, word.startFrame, word.endFrame);
        viseme.endFrame = FMath::Clamp(FMath::Max(viseme.startFrame, childEndExclusive - 1),
            word.startFrame, word.endFrame);
        childStart = childEndExclusive;
    }

    for (int32 index = 0; index < word.transitions.Num(); ++index)
    {
        const FFaceCorrectionVisemeBlock& previous = word.visemes[index];
        const FFaceCorrectionVisemeBlock& next = word.visemes[index + 1];
        FFaceCorrectionVisemeTransition& transition = word.transitions[index];
        const int32 startOffset = index < existingTransitions ? transition.blendStartFrame : 0;
        const int32 endOffset = index < existingTransitions ? transition.blendEndFrame : 0;
        transition.boundaryFrame = next.startFrame;
        transition.blendStartFrame = FMath::Clamp(getVisemeMidpoint(previous) + startOffset,
            previous.startFrame, transition.boundaryFrame);
        transition.blendEndFrame = FMath::Clamp(getVisemeMidpoint(next) + endOffset,
            transition.boundaryFrame, next.endFrame);
    }
}

bool isModifier(const TCHAR character)
{
    return character == TEXT(':') ||
        character == TEXT('\u02D0') ||
        character == TEXT('\u02D1') ||
        (character >= TEXT('\u0300') && character <= TEXT('\u036F'));
}

bool isStress(const TCHAR character)
{
    return character == TEXT('\'') ||
        character == TEXT('\u02C8') ||
        character == TEXT('\u02CC');
}

FText transitionTypeText(const EFaceCorrectionTransitionType transitionType)
{
    switch (transitionType)
    {
    case EFaceCorrectionTransitionType::Linear:
        return FText::FromString(TEXT("Linear"));
    case EFaceCorrectionTransitionType::Sharp:
        return FText::FromString(TEXT("Sharp"));
    case EFaceCorrectionTransitionType::EaseIntoNext:
        return FText::FromString(TEXT("Ease Into Next"));
    case EFaceCorrectionTransitionType::HoldThenRelease:
        return FText::FromString(TEXT("Hold Then Release"));
    case EFaceCorrectionTransitionType::Smooth:
    default:
        return FText::FromString(TEXT("Smooth"));
    }
}

void paintTriangle(
    const FVector2D& first,
    const FVector2D& second,
    const FVector2D& third,
    const FGeometry& geometry,
    const FLinearColor& color,
    const FSlateBrush& brush,
    FSlateWindowElementList& elements,
    const int32 layer)
{
    TArray<FSlateVertex> vertices;
    vertices.Reserve(3);
    for (const FVector2D& point : {first, second, third})
    {
        FSlateVertex& vertex = vertices.AddDefaulted_GetRef();
        vertex.Position = FVector2f(geometry.LocalToAbsolute(point));
        vertex.Color = color.ToFColor(false);
    }
    const TArray<SlateIndex> indices = {0, 1, 2};
    FSlateDrawElement::MakeCustomVerts(
        elements,
        layer,
        brush.GetRenderingResource(),
        vertices,
        indices,
        nullptr,
        0,
        0,
        ESlateDrawEffect::None);
}

float evaluateVisemeInfluence(
    const FFaceCorrectionWordBlock& word,
    const TArray<FFaceCorrectionTongueGesture>& tongueGestures,
    const int32 visemeIndex,
    const double frame,
    const float wordWeight)
{
    if (!word.visemes.IsValidIndex(visemeIndex))
    {
        return 0.0f;
    }
    for (const FFaceCorrectionTongueGesture& gesture : tongueGestures)
    {
        if (gesture.coversMouthFrame(frame))
        {
            const float alpha = gesture.evaluateMouthAlpha(frame);
            const float previousWeight = gesture.previousVisemeIndex == visemeIndex ? 1.0f - alpha : 0.0f;
            const float nextWeight = gesture.nextVisemeIndex == visemeIndex ? alpha : 0.0f;
            return (previousWeight + nextWeight) * wordWeight;
        }
    }

    float localWeight = 0.0f;
    bool transitionFound = false;
    for (int32 transitionIndex = 0;
        transitionIndex < word.transitions.Num();
        ++transitionIndex)
    {
        const FFaceCorrectionVisemeTransition& transition =
            word.transitions[transitionIndex];
        if (frame < transition.blendStartFrame || frame > transition.blendEndFrame)
        {
            continue;
        }
        const float alpha = transition.evaluateAlpha(frame);
        if (visemeIndex == transitionIndex)
        {
            localWeight = 1.0f - alpha;
        }
        else if (visemeIndex == transitionIndex + 1)
        {
            localWeight = alpha;
        }
        transitionFound = true;
        break;
    }

    if (!transitionFound)
    {
        if (frame < word.startFrame)
        {
            localWeight = visemeIndex == 0 ? 1.0f : 0.0f;
        }
        else if (frame > word.endFrame)
        {
            localWeight = visemeIndex == word.visemes.Num() - 1 ? 1.0f : 0.0f;
        }
        else
        {
            const FFaceCorrectionVisemeBlock& viseme = word.visemes[visemeIndex];
            localWeight = frame >= viseme.startFrame && frame < viseme.endFrame + 1.0
                ? 1.0f
                : 0.0f;
        }
    }
    return localWeight * wordWeight;
}

class FFaceCorrectionReviewDragOperation final : public FDecoratedDragDropOp
{
public:
    DRAG_DROP_OPERATOR_TYPE(
        FFaceCorrectionReviewDragOperation,
        FDecoratedDragDropOp)

    static TSharedRef<FFaceCorrectionReviewDragOperation> create(
        const int32 sourceIndex)
    {
        TSharedRef<FFaceCorrectionReviewDragOperation> operation =
            MakeShared<FFaceCorrectionReviewDragOperation>();
        operation->sourceIndex = sourceIndex;
        operation->DefaultHoverText = FText::FromString(TEXT("Move phoneme and viseme"));
        operation->Construct();
        return operation;
    }

    int32 sourceIndex = INDEX_NONE;
};

class SFaceCorrectionReviewDragHandle final : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SFaceCorrectionReviewDragHandle) {}
        SLATE_ARGUMENT(int32, ItemIndex)
    SLATE_END_ARGS()

    void Construct(const FArguments& arguments)
    {
        itemIndex = arguments._ItemIndex;
        ChildSlot
        [
            SNew(SBorder)
            .Padding(5.0f, 2.0f)
            .BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder")))
            [
                SNew(STextBlock)
                .Text(FText::FromString(TEXT("≡")))
                .ToolTipText(FText::FromString(TEXT("Drag to rearrange")))
            ]
        ];
    }

    virtual FReply OnMouseButtonDown(
        const FGeometry&,
        const FPointerEvent& event) override
    {
        return event.GetEffectingButton() == EKeys::LeftMouseButton
            ? FReply::Handled().DetectDrag(SharedThis(this), EKeys::LeftMouseButton)
            : FReply::Unhandled();
    }

    virtual FReply OnDragDetected(
        const FGeometry&,
        const FPointerEvent&) override
    {
        return FReply::Handled().BeginDragDrop(
            FFaceCorrectionReviewDragOperation::create(itemIndex));
    }

private:
    int32 itemIndex = INDEX_NONE;
};

class SFaceCorrectionReviewDropRow final : public SCompoundWidget
{
public:
    using FMove = TFunction<void(int32, int32)>;

    SLATE_BEGIN_ARGS(SFaceCorrectionReviewDropRow) {}
        SLATE_DEFAULT_SLOT(FArguments, Content)
        SLATE_ARGUMENT(int32, ItemIndex)
        SLATE_ARGUMENT(FMove, OnMove)
    SLATE_END_ARGS()

    void Construct(const FArguments& arguments)
    {
        itemIndex = arguments._ItemIndex;
        onMove = arguments._OnMove;
        ChildSlot[arguments._Content.Widget];
    }

    virtual FReply OnDrop(
        const FGeometry&,
        const FDragDropEvent& event) override
    {
        const TSharedPtr<FFaceCorrectionReviewDragOperation> operation =
            event.GetOperationAs<FFaceCorrectionReviewDragOperation>();
        if (!operation.IsValid())
        {
            return FReply::Unhandled();
        }
        onMove(operation->sourceIndex, itemIndex);
        return FReply::Handled();
    }

private:
    int32 itemIndex = INDEX_NONE;
    FMove onMove;
};

class SFaceCorrectionDialog final : public SWindow
{
public:
    virtual FReply OnPreviewKeyDown(const FGeometry& geometry, const FKeyEvent& event) override
    {
        if (event.GetKey() == EKeys::Escape)
        {
            RequestDestroyWindow();
            return FReply::Handled();
        }
        return SWindow::OnPreviewKeyDown(geometry, event);
    }
};

class SFaceCorrectionReviewWidget final : public SCompoundWidget
{
public:
    using FContinue = TFunction<void(const TArray<FFaceCorrectionReviewItem>&)>;
    using FDescribeRules = TFunction<TArray<FText>(const TArray<FFaceCorrectionReviewItem>&)>;

    SLATE_BEGIN_ARGS(SFaceCorrectionReviewWidget) {}
        SLATE_ARGUMENT(TArray<FFaceCorrectionReviewItem>, Items)
        SLATE_ARGUMENT(TArray<FName>, VisemeIds)
        SLATE_ARGUMENT(FString, PhonemeText)
        SLATE_ARGUMENT(int32, SelectedDuration)
        SLATE_ARGUMENT(TWeakPtr<SWindow>, OwnerWindow)
        SLATE_ARGUMENT(FContinue, OnContinue)
        SLATE_ARGUMENT(FDescribeRules, DescribeRules)
    SLATE_END_ARGS()

    void Construct(const FArguments& arguments)
    {
        items = arguments._Items;
        visemeIds = arguments._VisemeIds;
        phonemeText = arguments._PhonemeText;
        selectedDuration = arguments._SelectedDuration;
        ownerWindow = arguments._OwnerWindow;
        onContinue = arguments._OnContinue;
        describeRules = arguments._DescribeRules;

        ChildSlot
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(10.0f, 8.0f)
            [
                SNew(STextBlock)
                .Text(FText::FromString(FString::Printf(
                    TEXT("Piper phonemes: %s"),
                    *phonemeText)))
                .AutoWrapText(true)
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(10.0f, 0.0f, 10.0f, 8.0f)
            [
                SNew(STextBlock)
                .Visibility(selectedDuration == INDEX_NONE
                    ? EVisibility::Collapsed : EVisibility::Visible)
                .Text_Lambda([this]()
                {
                    return FText::FromString(items.Num() > selectedDuration
                        ? FString::Printf(
                            TEXT("%d visemes need at least %d frames. Remove visemes or drag a longer range."),
                            items.Num(), items.Num())
                        : FString::Printf(TEXT("Selected duration: %d frames"), selectedDuration));
                })
                .AutoWrapText(true)
            ]
            + SVerticalBox::Slot()
            .FillHeight(1.0f)
            .Padding(10.0f, 0.0f)
            [
                SNew(SScrollBox)
                + SScrollBox::Slot()
                [
                    SAssignNew(rows, SVerticalBox)
                ]
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(10.0f, 8.0f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot()
                .AutoWidth()
                [
                    SNew(SButton)
                    .Text(FText::FromString(TEXT("Add Viseme")))
                    .OnClicked_Lambda([this]()
                    {
                        FFaceCorrectionReviewItem item;
                        item.phoneme = TEXT("manual");
                        item.visemeId = visemeIds.IsEmpty() ? NAME_None : visemeIds[0];
                        items.Add(MoveTemp(item));
                        rebuildRows();
                        return FReply::Handled();
                    })
                ]
                + SHorizontalBox::Slot()
                .FillWidth(1.0f)
                + SHorizontalBox::Slot()
                .AutoWidth()
                .Padding(8.0f, 0.0f)
                [
                    SNew(SButton)
                    .Text(FText::FromString(TEXT("Cancel")))
                    .OnClicked_Lambda([this]()
                    {
                        if (const TSharedPtr<SWindow> window = ownerWindow.Pin())
                        {
                            window->RequestDestroyWindow();
                        }
                        return FReply::Handled();
                    })
                ]
                + SHorizontalBox::Slot()
                .AutoWidth()
                [
                    SNew(SButton)
                    .Text(FText::FromString(TEXT("Continue")))
                    .ToolTipText(FText::FromString(TEXT("Continue (Enter)")))
                    .IsEnabled(this, &SFaceCorrectionReviewWidget::canContinue)
                    .OnClicked(this, &SFaceCorrectionReviewWidget::continueReview)
                ]
            ]
        ];
        rebuildRows();
    }

    void refreshRuleIndicators()
    {
        ruleTooltips = describeRules(items);
    }

    virtual bool SupportsKeyboardFocus() const override
    {
        return true;
    }

    virtual FReply OnPreviewKeyDown(const FGeometry& geometry, const FKeyEvent& event) override
    {
        if (event.GetKey() == EKeys::Enter && !FSlateApplication::Get().AnyMenusVisible())
        {
            return event.IsRepeat() ? FReply::Handled() : continueReview();
        }
        return SCompoundWidget::OnPreviewKeyDown(geometry, event);
    }

private:
    bool canContinue() const
    {
        return !items.IsEmpty() && (selectedDuration == INDEX_NONE || items.Num() <= selectedDuration);
    }

    FReply continueReview()
    {
        const TSharedPtr<SWindow> window = ownerWindow.Pin();
        if (!window || !canContinue())
        {
            return FReply::Handled();
        }
        ownerWindow.Reset();
        for (FFaceCorrectionReviewItem& item : items)
        {
            item.phoneme.TrimStartAndEndInline();
            if (item.phoneme.IsEmpty())
            {
                item.phoneme = TEXT("manual");
            }
        }
        onContinue(items);
        window->RequestDestroyWindow();
        return FReply::Handled();
    }

    TSharedRef<SWidget> makeVisemeMenu(const int32 itemIndex)
    {
        FMenuBuilder menu(true, nullptr);
        for (const FName visemeId : visemeIds)
        {
            menu.AddMenuEntry(
                FText::FromName(visemeId),
                FText::GetEmpty(),
                FSlateIcon(),
                FUIAction(FExecuteAction::CreateLambda(
                    [this, itemIndex, visemeId]()
                    {
                        if (items.IsValidIndex(itemIndex))
                        {
                            items[itemIndex].visemeId = visemeId;
                            rebuildRows();
                        }
                    })));
        }
        return menu.MakeWidget();
    }

    void moveItem(const int32 sourceIndex, const int32 targetIndex)
    {
        if (!items.IsValidIndex(sourceIndex) || !items.IsValidIndex(targetIndex) ||
            sourceIndex == targetIndex)
        {
            return;
        }
        FFaceCorrectionReviewItem item = MoveTemp(items[sourceIndex]);
        items.RemoveAt(sourceIndex);
        items.Insert(MoveTemp(item), FMath::Clamp(targetIndex, 0, items.Num()));
        rebuildRows();
    }

    void rebuildRows()
    {
        if (!rows.IsValid())
        {
            return;
        }
        refreshRuleIndicators();
        rows->ClearChildren();
        for (int32 index = 0; index < items.Num(); ++index)
        {
            rows->AddSlot()
            .AutoHeight()
            .Padding(0.0f, 2.0f)
            [
                SNew(SFaceCorrectionReviewDropRow)
                .ItemIndex(index)
                .OnMove([this](const int32 source, const int32 target)
                {
                    moveItem(source, target);
                })
                [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot()
                .AutoWidth()
                .Padding(0.0f, 0.0f, 6.0f, 0.0f)
                [
                    SNew(SFaceCorrectionReviewDragHandle)
                    .ItemIndex(index)
                ]
                + SHorizontalBox::Slot()
                .AutoWidth()
                .VAlign(VAlign_Center)
                .Padding(0.0f, 0.0f, 6.0f, 0.0f)
                [
                    SNew(STextBlock)
                    .Text(FText::AsNumber(index + 1))
                ]
                + SHorizontalBox::Slot()
                .FillWidth(1.0f)
                [
                    SNew(SEditableTextBox)
                    .Text(FText::FromString(items[index].phoneme))
                    .HintText(FText::FromString(TEXT("Source phoneme")))
                    .OnTextChanged_Lambda(
                        [this, index](const FText& text)
                        {
                            if (items.IsValidIndex(index))
                            {
                                items[index].phoneme = text.ToString();
                                refreshRuleIndicators();
                            }
                        })
                ]
                + SHorizontalBox::Slot()
                .FillWidth(1.0f)
                .Padding(6.0f, 0.0f)
                [
                    SNew(SComboButton)
                    .ButtonContent()
                    [
                        SNew(STextBlock)
                        .Text_Lambda(
                            [this, index]()
                            {
                                return items.IsValidIndex(index)
                                    ? FText::FromName(items[index].visemeId)
                                    : FText::GetEmpty();
                            })
                    ]
                    .OnGetMenuContent_Lambda(
                        [this, index]() { return makeVisemeMenu(index); })
                ]
                + SHorizontalBox::Slot()
                .AutoWidth()
                .VAlign(VAlign_Center)
                [
                    SNew(SBox)
                    .WidthOverride(20.0f)
                    .HAlign(HAlign_Center)
                    [
                        SNew(STextBlock)
                        .Text(FText::FromString(TEXT("!")))
                        .Font(FAppStyle::GetFontStyle(TEXT("BoldFont")))
                        .ColorAndOpacity(FLinearColor(1.0f, 0.8f, 0.05f))
                        .Visibility_Lambda([this, index]()
                        {
                            return ruleTooltips.IsValidIndex(index) && !ruleTooltips[index].IsEmpty()
                                ? EVisibility::Visible : EVisibility::Hidden;
                        })
                        .ToolTipText_Lambda([this, index]()
                        {
                            return ruleTooltips.IsValidIndex(index)
                                ? ruleTooltips[index] : FText::GetEmpty();
                        })
                    ]
                ]
                + SHorizontalBox::Slot()
                .AutoWidth()
                [
                    SNew(SButton)
                    .Text(FText::FromString(TEXT("Remove")))
                    .OnClicked_Lambda(
                        [this, index]()
                        {
                            if (items.IsValidIndex(index))
                            {
                                items.RemoveAt(index);
                                rebuildRows();
                            }
                            return FReply::Handled();
                        })
                ]
                ]
            ];
        }
    }

    TArray<FFaceCorrectionReviewItem> items;
    TArray<FName> visemeIds;
    FString phonemeText;
    int32 selectedDuration = INDEX_NONE;
    TWeakPtr<SWindow> ownerWindow;
    FContinue onContinue;
    FDescribeRules describeRules;
    TArray<FText> ruleTooltips;
    TSharedPtr<SVerticalBox> rows;
};
}

class SFaceCorrectionLane final : public SLeafWidget
{
public:
    SLATE_BEGIN_ARGS(SFaceCorrectionLane) {}
        SLATE_ARGUMENT(TWeakPtr<FFaceCorrectionTimelineExtension>, Owner)
    SLATE_END_ARGS()

    void Construct(const FArguments& arguments)
    {
        owner = arguments._Owner;
    }

    void refreshActivity(
        const FHandposeTimelineExtensionContext& timeline,
        const UFaceCorrectionConfig* config)
    {
        const TScriptInterface<IAnimationDataModel> model =
            timeline.animation.IsValid() && config != nullptr
                ? timeline.animation->GetDataModelInterface()
                : TScriptInterface<IAnimationDataModel>();
        if (activityModel.Get() != model.GetObject())
        {
            if (IAnimationDataModel* previousModel = Cast<IAnimationDataModel>(activityModel.Get()))
            {
                previousModel->GetModifiedEvent().RemoveAll(this);
            }
            activityModel = model.GetObject();
            if (model)
            {
                model->GetModifiedEvent().AddSP(this, &SFaceCorrectionLane::onActivityModelModified);
            }
            activityDirty = true;
        }

        if (!model || config == nullptr || !timeline.frameRate.IsValid())
        {
            lowActivityRanges.Reset();
            activityDirty = true;
            return;
        }
        if (!activityDirty && activityCurveNames == config->applyToBlendshapes &&
            activityThreshold == config->mouthingActivityThreshold &&
            activityLastFrame == timeline.lastFrame && activityFrameRate == timeline.frameRate)
        {
            return;
        }
        activityDirty = false;
        activityCurveNames = config->applyToBlendshapes;
        activityThreshold = config->mouthingActivityThreshold;
        activityLastFrame = timeline.lastFrame;
        activityFrameRate = timeline.frameRate;
        lowActivityRanges.Reset();

        TArray<const FFloatCurve*> curves;
        for (const FName name : activityCurveNames)
        {
            if (name.IsNone())
            {
                continue;
            }
            const FAnimationCurveIdentifier curveId(name, ERawCurveTrackTypes::RCT_Float);
            if (const FFloatCurve* curve = model->FindFloatCurve(curveId))
            {
                curves.AddUnique(curve);
            }
        }
        if (curves.IsEmpty())
        {
            return;
        }

        const double secondsPerFrame = timeline.frameRate.AsInterval();
        int32 rangeStart = INDEX_NONE;
        for (int32 frame = 0; frame <= timeline.lastFrame; ++frame)
        {
            const float time = static_cast<float>(frame * secondsPerFrame);
            double sum = 0.0;
            for (const FFloatCurve* curve : curves)
            {
                sum += curve->Evaluate(time);
            }
            if (sum / curves.Num() < activityThreshold)
            {
                if (rangeStart == INDEX_NONE)
                {
                    rangeStart = frame;
                }
            }
            else if (rangeStart != INDEX_NONE)
            {
                lowActivityRanges.Emplace(rangeStart, frame);
                rangeStart = INDEX_NONE;
            }
        }
        if (rangeStart != INDEX_NONE)
        {
            lowActivityRanges.Emplace(rangeStart, timeline.lastFrame + 1);
        }
    }

    virtual FVector2D ComputeDesiredSize(float) const override
    {
        const TSharedPtr<FFaceCorrectionTimelineExtension> extension = owner.Pin();
        return FVector2D(
            extension.IsValid() ? extension->getContext().getTotalWidth() : 1.0f,
            extension.IsValid() && extension->getSelectedWordIndex() != INDEX_NONE
                ? faceLaneHeight
                : 78.0f);
    }

    virtual int32 OnPaint(
        const FPaintArgs&,
        const FGeometry& geometry,
        const FSlateRect&,
        FSlateWindowElementList& elements,
        const int32 layer,
        const FWidgetStyle&,
        bool) const override
    {
        const TSharedPtr<FFaceCorrectionTimelineExtension> extension = owner.Pin();
        if (!extension.IsValid())
        {
            return layer;
        }

        const FHandposeTimelineExtensionContext& timeline = extension->getContext();
        const FSlateBrush* brush = FAppStyle::GetBrush(TEXT("WhiteBrush"));
        FSlateDrawElement::MakeBox(
            elements,
            layer,
            geometry.ToPaintGeometry(),
            brush,
            ESlateDrawEffect::None,
            FLinearColor(0.055f, 0.055f, 0.055f, 1.0f));

        const auto drawBox = [&elements, &geometry, brush, layer](
            const int32 depth,
            const float x,
            const float y,
            const float width,
            const float height,
            const FLinearColor& color)
        {
            if (width > 0.0f)
            {
                FSlateDrawElement::MakeBox(
                    elements,
                    layer + depth,
                    geometry.ToPaintGeometry(
                        FVector2f(width, height),
                        FSlateLayoutTransform(FVector2f(x, y))),
                    brush,
                    ESlateDrawEffect::None,
                    color);
            }
        };

        for (const TRange<int32>& range : lowActivityRanges)
        {
            const float left = timeline.getOffsetAtFrame(range.GetLowerBoundValue());
            const float right = timeline.getOffsetAtFrame(range.GetUpperBoundValue());
            drawBox(0, left, 0.0f, right - left, geometry.GetLocalSize().Y, unsegmentedLaneColor);
        }

        const float trimStartX = timeline.getOffsetAtFrame(timeline.trimStartFrame);
        const float trimEndX = timeline.getOffsetAtFrame(timeline.trimEndFrame + 1);
        drawBox(
            1,
            0.0f,
            0.0f,
            trimStartX,
            faceLanePaintHeight,
            FLinearColor(0.025f, 0.025f, 0.025f, 0.82f));
        drawBox(
            1,
            trimEndX,
            0.0f,
            timeline.getTotalWidth() - trimEndX,
            faceLanePaintHeight,
            FLinearColor(0.025f, 0.025f, 0.025f, 0.82f));
        const UFaceCorrectionConfig* config = extension->getConfig();
        const auto getVisemeColor = [config](const FFaceCorrectionVisemeBlock& viseme)
        {
            if (config != nullptr)
            {
                if (viseme.visemeId == config->nullVisemeId)
                {
                    return FLinearColor(0.20f, 0.20f, 0.20f, 1.0f);
                }
                if (const FFaceCorrectionVisemeDefinition* definition =
                    config->findViseme(viseme.visemeId))
                {
                    return definition->color;
                }
            }
            return FLinearColor(0.32f, 0.26f, 0.45f, 1.0f);
        };
        const TArray<FFaceCorrectionWordBlock>& words = extension->getWords();
        for (int32 wordIndex = 0; wordIndex < words.Num(); ++wordIndex)
        {
            const FFaceCorrectionWordBlock& word =
                drag.wordIndex == wordIndex ? draftWord : words[wordIndex];
            const float blendLeft = timeline.getOffsetAtFrame(word.blendStartFrame);
            const float wordLeft = timeline.getOffsetAtFrame(word.startFrame);
            const float wordRight = timeline.getOffsetAtFrame(word.endFrame + 1);
            const float blendRight = timeline.getOffsetAtFrame(word.blendEndFrame + 1);
            drawBox(
                1,
                blendLeft,
                wordTop,
                wordLeft - blendLeft,
                24.0f,
                FLinearColor(0.08f, 0.22f, 0.30f, 1.0f));
            drawBox(
                1,
                wordLeft,
                wordTop,
                wordRight - wordLeft,
                24.0f,
                drag.wordIndex == wordIndex ||
                    extension->getSelectedWordIndex() == wordIndex
                    ? FLinearColor(0.16f, 0.50f, 0.68f, 1.0f)
                    : FLinearColor(0.10f, 0.34f, 0.48f, 1.0f));
            drawBox(
                1,
                wordRight,
                wordTop,
                blendRight - wordRight,
                24.0f,
                FLinearColor(0.08f, 0.22f, 0.30f, 1.0f));
            drawBox(3, wordLeft - 2.0f, wordTop, 4.0f, 24.0f, FLinearColor::White);
            drawBox(3, wordRight - 2.0f, wordTop, 4.0f, 24.0f, FLinearColor::White);
            drawBox(3, blendLeft - 1.0f, wordBlendHandleTop, 2.0f, 12.0f, FLinearColor(0.65f, 0.80f, 0.88f));
            drawBox(3, blendRight - 1.0f, wordBlendHandleTop, 2.0f, 12.0f, FLinearColor(0.65f, 0.80f, 0.88f));

            if (wordRight - wordLeft > 10.0f)
            {
                const FPaintGeometry labelGeometry = geometry.ToPaintGeometry(
                    FVector2f(wordRight - wordLeft - 8.0f, 18.0f),
                    FSlateLayoutTransform(FVector2f(wordLeft + 4.0f, 9.0f)));
                elements.PushClip(FSlateClippingZone(labelGeometry));
                FSlateDrawElement::MakeText(
                    elements,
                    layer + 2,
                    labelGeometry,
                    word.text,
                    FAppStyle::GetFontStyle(TEXT("SmallFontBold")),
                    ESlateDrawEffect::None,
                    FLinearColor::White);
                elements.PopClip();
            }

            for (int32 visemeIndex = 0; visemeIndex < word.visemes.Num(); ++visemeIndex)
            {
                const FFaceCorrectionVisemeBlock& viseme = word.visemes[visemeIndex];
                const float left = timeline.getOffsetAtFrame(viseme.startFrame);
                const float right = timeline.getOffsetAtFrame(viseme.endFrame + 1);
                const FLinearColor color = getVisemeColor(viseme);
                drawBox(1, left, visemeTop, right - left, visemeHeight, color);
                drawBox(3, left - 1.0f, visemeTop, 2.0f, visemeHeight, FLinearColor(0.75f, 0.75f, 0.75f));
                drawBox(3, right - 1.0f, visemeTop, 2.0f, visemeHeight, FLinearColor(0.75f, 0.75f, 0.75f));
                if (right - left > 8.0f)
                {
                    const FString label = FString::Printf(
                        TEXT("%s → %s"),
                        *viseme.sourcePhoneme,
                        *viseme.visemeId.ToString());
                    const FPaintGeometry labelGeometry = geometry.ToPaintGeometry(
                        FVector2f(right - left - 6.0f, 20.0f),
                        FSlateLayoutTransform(FVector2f(left + 3.0f, 44.0f)));
                    elements.PushClip(FSlateClippingZone(labelGeometry));
                    FSlateDrawElement::MakeText(
                        elements,
                        layer + 2,
                        labelGeometry,
                        label,
                        FAppStyle::GetFontStyle(TEXT("SmallFont")),
                        ESlateDrawEffect::None,
                        FLinearColor::White);
                    elements.PopClip();
                }
            }

            const bool showInfluenceGraph =
                extension->getSelectedWordIndex() == wordIndex ||
                drag.wordIndex == wordIndex;
            if (!showInfluenceGraph || word.visemes.IsEmpty())
            {
                continue;
            }

            const auto plosiveGestures = getPlosiveGestures(*extension, word);
            FFaceCorrectionWordBlock mouthWord = word;
            FFaceCorrectionPreviewBuilder::applyPlosiveBlendTiming(plosiveGestures, mouthWord);
            const auto tongueGestures = getTongueGestures(*extension, mouthWord);
            drawBox(
                1,
                blendLeft,
                influenceGraphTop,
                blendRight - blendLeft,
                influenceGraphBottom - influenceGraphTop,
                FLinearColor(0.035f, 0.035f, 0.04f, 0.92f));
            for (const float guideY : {
                    influenceGraphTop,
                    influenceGraphMiddle,
                    influenceGraphBottom})
            {
                drawBox(
                    2,
                    blendLeft,
                    guideY,
                    blendRight - blendLeft,
                    1.0f,
                    FLinearColor(0.55f, 0.55f, 0.58f, 0.35f));
            }

            for (int32 visemeIndex = 0;
                visemeIndex < word.visemes.Num();
                ++visemeIndex)
            {
                double curveStart = visemeIndex == 0
                    ? word.blendStartFrame
                    : mouthWord.transitions[visemeIndex - 1].blendStartFrame;
                double curveEnd = visemeIndex == word.visemes.Num() - 1
                    ? word.blendEndFrame
                    : word.transitions[visemeIndex].blendEndFrame;
                for (const FFaceCorrectionTongueGesture& gesture : tongueGestures)
                {
                    if (gesture.previousVisemeIndex == visemeIndex || gesture.nextVisemeIndex == visemeIndex)
                    {
                        curveStart = FMath::Min(curveStart, static_cast<double>(gesture.mouthStartFrame));
                        curveEnd = FMath::Max(curveEnd, static_cast<double>(gesture.mouthEndFrame));
                    }
                }
                TArray<FVector2D> curvePoints;
                curvePoints.Reserve(influenceCurveSamples + 1);
                for (int32 sampleIndex = 0;
                    sampleIndex <= influenceCurveSamples;
                    ++sampleIndex)
                {
                    const double alpha =
                        static_cast<double>(sampleIndex) / influenceCurveSamples;
                    const double frame = FMath::Lerp(curveStart, curveEnd, alpha);
                    const float wordWeight = config != nullptr
                        ? word.evaluateWeight(frame, config->wordBlendInCurve, config->wordBlendOutCurve)
                        : word.evaluateWeight(frame);
                    const float influence = evaluateVisemeInfluence(
                        mouthWord,
                        tongueGestures,
                        visemeIndex,
                        frame,
                        wordWeight);
                    curvePoints.Add(FVector2D(
                        timeline.getOffsetAtFrame(frame),
                        FMath::Lerp(
                            influenceGraphBottom,
                            influenceGraphTop,
                            influence)));
                }
                FLinearColor curveColor = getVisemeColor(word.visemes[visemeIndex]);
                curveColor.A = 1.0f;
                FSlateDrawElement::MakeLines(
                    elements,
                    layer + 4,
                    geometry.ToPaintGeometry(),
                    curvePoints,
                    ESlateDrawEffect::None,
                    curveColor,
                    true,
                    2.5f);
            }

            for (const FFaceCorrectionTongueGesture& gesture : tongueGestures)
            {
                drawTongueGesture(
                    gesture, isGestureSelected(word, gesture.visemeIndex),
                    wordIndex, timeline, geometry, *brush, elements, layer);
            }
            for (const FFaceCorrectionPlosiveGesture& gesture : plosiveGestures)
            {
                drawPlosiveGesture(gesture, isGestureSelected(word, gesture.visemeIndex),
                    wordIndex, timeline, geometry, *brush, elements, layer);
            }

            const bool wordBlendStartHovered =
                (hover.wordIndex == wordIndex && hover.handle == EHandle::BlendStart) ||
                (drag.wordIndex == wordIndex && drag.handle == EHandle::BlendStart);
            const bool wordBlendEndHovered =
                (hover.wordIndex == wordIndex && hover.handle == EHandle::BlendEnd) ||
                (drag.wordIndex == wordIndex && drag.handle == EHandle::BlendEnd);
            const FLinearColor wordHandleColor(0.2f, 0.65f, 0.88f, 1.0f);
            const float wordStartHandleSize = wordBlendStartHovered ? 17.0f : 14.0f;
            const float wordEndHandleSize = wordBlendEndHovered ? 17.0f : 14.0f;
            paintTriangle(
                FVector2D(blendLeft + wordStartHandleSize * 0.6f, transitionHandleCenterY),
                FVector2D(blendLeft - wordStartHandleSize * 0.4f, transitionHandleCenterY - wordStartHandleSize * 0.5f),
                FVector2D(blendLeft - wordStartHandleSize * 0.4f, transitionHandleCenterY + wordStartHandleSize * 0.5f),
                geometry,
                wordBlendStartHovered ? FLinearColor::White : wordHandleColor,
                *brush,
                elements,
                layer + 5);
            paintTriangle(
                FVector2D(blendRight - wordEndHandleSize * 0.6f, transitionHandleCenterY),
                FVector2D(blendRight + wordEndHandleSize * 0.4f, transitionHandleCenterY - wordEndHandleSize * 0.5f),
                FVector2D(blendRight + wordEndHandleSize * 0.4f, transitionHandleCenterY + wordEndHandleSize * 0.5f),
                geometry,
                wordBlendEndHovered ? FLinearColor::White : wordHandleColor,
                *brush,
                elements,
                layer + 5);

            for (const TPair<float, EHandle>& wordEdge : {
                    TPair<float, EHandle>(wordLeft, EHandle::WordStart),
                    TPair<float, EHandle>(wordRight, EHandle::WordEnd)})
            {
                const bool edgeHovered =
                    (hover.wordIndex == wordIndex && hover.handle == wordEdge.Value) ||
                    (drag.wordIndex == wordIndex && drag.handle == wordEdge.Value);
                const float edgeSize = edgeHovered ? 15.0f : 12.0f;
                paintTriangle(
                    FVector2D(wordEdge.Key, boundaryHandleTop + edgeSize),
                    FVector2D(wordEdge.Key - edgeSize * 0.55f, boundaryHandleTop),
                    FVector2D(wordEdge.Key + edgeSize * 0.55f, boundaryHandleTop),
                    geometry,
                    edgeHovered
                        ? FLinearColor::White
                        : FLinearColor(0.72f, 0.82f, 0.9f, 1.0f),
                    *brush,
                    elements,
                    layer + 5);
            }

            for (int32 transitionIndex = 0;
                transitionIndex < word.transitions.Num();
                ++transitionIndex)
            {
                const FFaceCorrectionVisemeTransition& transition =
                    word.transitions[transitionIndex];
                const float transitionLeft = timeline.getOffsetAtFrame(
                    transition.blendStartFrame);
                const float boundary = timeline.getOffsetAtFrame(
                    transition.boundaryFrame);
                const float transitionRight = timeline.getOffsetAtFrame(
                    transition.blendEndFrame + 1);
                const int32 startColorIndex = getMouthBlendHandleVisemeIndex(
                    tongueGestures, word.transitions.Num(), transitionIndex, true);
                const int32 endColorIndex = getMouthBlendHandleVisemeIndex(
                    tongueGestures, word.transitions.Num(), transitionIndex, false);
                const bool boundaryHovered =
                    (hover.wordIndex == wordIndex &&
                        hover.visemeIndex == transitionIndex &&
                        hover.handle == EHandle::VisemeBoundary) ||
                    (drag.wordIndex == wordIndex &&
                        drag.visemeIndex == transitionIndex &&
                        drag.handle == EHandle::VisemeBoundary);
                const bool startHovered =
                    (hover.wordIndex == wordIndex &&
                        hover.visemeIndex == transitionIndex &&
                        hover.handle == EHandle::TransitionStart) ||
                    (drag.wordIndex == wordIndex &&
                        drag.visemeIndex == transitionIndex &&
                        drag.handle == EHandle::TransitionStart);
                const bool endHovered =
                    (hover.wordIndex == wordIndex &&
                        hover.visemeIndex == transitionIndex &&
                        hover.handle == EHandle::TransitionEnd) ||
                    (drag.wordIndex == wordIndex &&
                        drag.visemeIndex == transitionIndex &&
                        drag.handle == EHandle::TransitionEnd);

                const float boundarySize = boundaryHovered ? 16.0f : 13.0f;
                paintTriangle(
                    FVector2D(boundary, boundaryHandleTop + boundarySize),
                    FVector2D(boundary - boundarySize * 0.55f, boundaryHandleTop),
                    FVector2D(boundary + boundarySize * 0.55f, boundaryHandleTop),
                    geometry,
                    boundaryHovered
                        ? FLinearColor::White
                        : FLinearColor(0.82f, 0.9f, 1.0f, 1.0f),
                    *brush,
                    elements,
                    layer + 5);
                drawBox(
                    3,
                    boundary - 0.5f,
                    influenceGraphTop,
                    1.0f,
                    influenceGraphBottom - influenceGraphTop,
                    FLinearColor(0.9f, 0.9f, 0.95f, 0.55f));

                const float startSize = startHovered ? 16.0f : 13.0f;
                const float endSize = endHovered ? 16.0f : 13.0f;
                if (startColorIndex != INDEX_NONE && !hasLinkedPlosiveRelease(plosiveGestures, transitionIndex))
                {
                    paintTriangle(
                        FVector2D(transitionLeft + startSize * 0.6f, transitionHandleCenterY),
                        FVector2D(transitionLeft - startSize * 0.4f, transitionHandleCenterY - startSize * 0.5f),
                        FVector2D(transitionLeft - startSize * 0.4f, transitionHandleCenterY + startSize * 0.5f),
                        geometry,
                        startHovered ? FLinearColor::White : getVisemeColor(word.visemes[startColorIndex]),
                        *brush,
                        elements,
                        layer + 5);
                }
                if (endColorIndex != INDEX_NONE)
                {
                    paintTriangle(
                        FVector2D(transitionRight - endSize * 0.6f, transitionHandleCenterY),
                        FVector2D(transitionRight + endSize * 0.4f, transitionHandleCenterY - endSize * 0.5f),
                        FVector2D(transitionRight + endSize * 0.4f, transitionHandleCenterY + endSize * 0.5f),
                        geometry,
                        endHovered ? FLinearColor::White : getVisemeColor(word.visemes[endColorIndex]),
                        *brush,
                        elements,
                        layer + 5);
                }
            }
        }

        if (insertionAnchor != INDEX_NONE && insertionAnchor != insertionCursor)
        {
            const float left = timeline.getOffsetAtFrame(FMath::Min(insertionAnchor, insertionCursor));
            const float right = timeline.getOffsetAtFrame(FMath::Max(insertionAnchor, insertionCursor));
            drawBox(6, left, 0.0f, right - left, geometry.GetLocalSize().Y,
                FLinearColor(0.18f, 0.58f, 0.85f, 0.32f));
        }
        drawBox(6, trimStartX, 0.0f, 2.0f, faceLanePaintHeight, FLinearColor(0.15f, 0.65f, 0.95f, 0.95f));
        drawBox(6, trimEndX - 2.0f, 0.0f, 2.0f, faceLanePaintHeight, FLinearColor(0.15f, 0.65f, 0.95f, 0.95f));
        const float playheadX = timeline.getOffsetAtFrame(timeline.currentFrame);
        drawBox(7, playheadX, 0.0f, 1.0f, faceLanePaintHeight, FLinearColor(0.8f, 0.8f, 0.8f, 0.75f));
        return layer + 7;
    }

    virtual FReply OnMouseButtonDown(
        const FGeometry& geometry,
        const FPointerEvent& event) override
    {
        const TSharedPtr<FFaceCorrectionTimelineExtension> extension = owner.Pin();
        if (!extension.IsValid() || !extension->getContext().animation.IsValid())
        {
            return FReply::Unhandled();
        }

        const FVector2D local = geometry.AbsoluteToLocal(event.GetScreenSpacePosition());
        const FHit hit = hitTest(local);
        if (event.GetEffectingButton() == EKeys::RightMouseButton)
        {
            if (hit.wordIndex == INDEX_NONE)
            {
                return FReply::Unhandled();
            }
            selectGestureViseme(*extension, hit);
            extension->selectWord(hit.wordIndex);
            const TWeakPtr<FFaceCorrectionTimelineExtension> weakOwner = owner;
            FMenuBuilder menu(true, nullptr);
            if (hit.visemeIndex != INDEX_NONE &&
                (hit.handle == EHandle::WordMove || isTongueHandle(hit.handle)))
            {
                addTongueHoldMenuEntry(menu, *extension, hit);
            }
            if (hit.visemeIndex != INDEX_NONE &&
                (hit.handle == EHandle::VisemeBoundary ||
                    hit.handle == EHandle::TransitionStart ||
                    hit.handle == EHandle::TransitionEnd))
            {
                menu.AddSubMenu(
                    FText::FromString(TEXT("Transition Type")),
                    FText::FromString(TEXT("Choose how the two viseme poses blend.")),
                    FNewMenuDelegate::CreateLambda(
                        [weakOwner, hit](FMenuBuilder& transitionMenu)
                        {
                            const EFaceCorrectionTransitionType types[] = {
                                EFaceCorrectionTransitionType::Smooth,
                                EFaceCorrectionTransitionType::Linear,
                                EFaceCorrectionTransitionType::Sharp,
                                EFaceCorrectionTransitionType::EaseIntoNext,
                                EFaceCorrectionTransitionType::HoldThenRelease};
                            for (const EFaceCorrectionTransitionType type : types)
                            {
                                transitionMenu.AddMenuEntry(
                                    transitionTypeText(type),
                                    FText::GetEmpty(),
                                    FSlateIcon(),
                                    FUIAction(FExecuteAction::CreateLambda(
                                        [weakOwner, hit, type]()
                                        {
                                            const TSharedPtr<FFaceCorrectionTimelineExtension> pinned =
                                                weakOwner.Pin();
                                            if (pinned.IsValid() &&
                                                pinned->getWords().IsValidIndex(hit.wordIndex) &&
                                                pinned->getWords()[hit.wordIndex].transitions.IsValidIndex(
                                                    hit.visemeIndex))
                                            {
                                                pinned->getWords()[hit.wordIndex]
                                                    .transitions[hit.visemeIndex]
                                                    .transitionType = type;
                                                pinned->wordsChanged();
                                            }
                                        })));
                            }
                        }));
            }
            menu.AddMenuEntry(
                FText::FromString(TEXT("Block Mouthing Rules")),
                FText::FromString(TEXT("View and change the ordered rules assigned to this block.")),
                FSlateIcon(),
                FUIAction(FExecuteAction::CreateLambda(
                    [weakOwner, hit]()
                    {
                        if (const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weakOwner.Pin())
                        {
                            pinned->openRulesForBlock(hit.wordIndex, hit.visemeIndex);
                        }
                    })));
            menu.AddMenuEntry(
                FText::FromString(TEXT("Review Phonemes and Visemes")),
                FText::GetEmpty(),
                FSlateIcon(),
                FUIAction(FExecuteAction::CreateLambda(
                    [weakOwner, hit]()
                    {
                        if (const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weakOwner.Pin())
                        {
                            pinned->reviewWord(hit.wordIndex);
                        }
                    })));
            menu.AddMenuEntry(
                FText::FromString(TEXT("Delete Word")),
                FText::GetEmpty(),
                FSlateIcon(),
                FUIAction(FExecuteAction::CreateLambda(
                    [weakOwner, hit]()
                    {
                        if (const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weakOwner.Pin())
                        {
                            pinned->deleteWord(hit.wordIndex);
                        }
                    })));
            FSlateApplication::Get().PushMenu(
                SharedThis(this),
                event.GetEventPath() ? *event.GetEventPath() : FWidgetPath{},
                menu.MakeWidget(),
                event.GetScreenSpacePosition(),
                FPopupTransitionEffect::ContextMenu);
            return FReply::Handled();
        }
        if (event.GetEffectingButton() != EKeys::LeftMouseButton)
        {
            return FReply::Unhandled();
        }
        if (hit.wordIndex == INDEX_NONE)
        {
            extension->selectWord(INDEX_NONE);
            const auto& timeline = extension->getContext();
            insertionAnimation = timeline.animation;
            insertionAnchor = getInsertionBoundary(timeline, local.X);
            insertionCursor = insertionAnchor;
            scrubInsertionBoundary(timeline, insertionCursor);
            return FReply::Handled().CaptureMouse(SharedThis(this));
        }

        selectGestureViseme(*extension, hit);
        extension->selectWord(hit.wordIndex);
        if (hit.handle == EHandle::SelectOnly)
        {
            return FReply::Handled();
        }
        drag = hit;
        originalWord = extension->getWords()[hit.wordIndex];
        if (isTongueHandle(hit.handle))
        {
            for (const FFaceCorrectionTongueGesture& gesture : getTongueGestures(*extension, originalWord))
            {
                if (gesture.visemeIndex == hit.visemeIndex)
                {
                    originalWord.visemes[hit.visemeIndex].lTongueTiming = gesture.timing;
                    break;
                }
            }
        }
        draftWord = originalWord;
        dragFrame = getDragFrame(extension->getContext(), local.X);
        return FReply::Handled().CaptureMouse(SharedThis(this));
    }

    virtual FReply OnMouseMove(
        const FGeometry& geometry,
        const FPointerEvent& event) override
    {
        const FVector2D local = geometry.AbsoluteToLocal(event.GetScreenSpacePosition());
        if (!HasMouseCapture())
        {
            const FHit next = hitTest(local);
            if (hover.wordIndex != next.wordIndex ||
                hover.visemeIndex != next.visemeIndex ||
                hover.handle != next.handle)
            {
                hover = next;
                Invalidate(EInvalidateWidgetReason::Paint);
            }
            return FReply::Unhandled();
        }
        const TSharedPtr<FFaceCorrectionTimelineExtension> extension = owner.Pin();
        if (!extension.IsValid())
        {
            return FReply::Unhandled();
        }
        const float x = local.X;
        if (insertionAnchor != INDEX_NONE)
        {
            const auto& timeline = extension->getContext();
            if (insertionAnimation.IsValid() && timeline.animation == insertionAnimation)
            {
                const int32 boundary = getInsertionBoundary(timeline, x);
                if (boundary != insertionCursor)
                {
                    insertionCursor = boundary;
                    scrubInsertionBoundary(timeline, insertionCursor);
                    Invalidate(EInvalidateWidgetReason::Paint);
                }
            }
            return FReply::Handled();
        }
        if (drag.wordIndex == INDEX_NONE)
        {
            return FReply::Unhandled();
        }
        updateDraft(getDragFrame(extension->getContext(), x));
        Invalidate(EInvalidateWidgetReason::Paint);
        return FReply::Handled();
    }

    virtual FReply OnMouseButtonUp(
        const FGeometry& geometry,
        const FPointerEvent& event) override
    {
        if (event.GetEffectingButton() != EKeys::LeftMouseButton || !HasMouseCapture())
        {
            return FReply::Unhandled();
        }
        const TSharedPtr<FFaceCorrectionTimelineExtension> extension = owner.Pin();
        if (insertionAnchor != INDEX_NONE)
        {
            const int32 anchor = insertionAnchor;
            insertionAnchor = INDEX_NONE;
            Invalidate(EInvalidateWidgetReason::Paint);
            if (extension.IsValid() && insertionAnimation.IsValid() &&
                extension->getContext().animation == insertionAnimation)
            {
                const auto& timeline = extension->getContext();
                const float x = geometry.AbsoluteToLocal(event.GetScreenSpacePosition()).X;
                const int32 end = getInsertionBoundary(timeline, x);
                if (end != insertionCursor)
                {
                    scrubInsertionBoundary(timeline, end);
                }
                extension->insertWordAtFrame(
                    FMath::Min(FMath::Min(anchor, end), timeline.lastFrame),
                    end == anchor ? INDEX_NONE : FMath::Abs(end - anchor));
            }
            return FReply::Handled().ReleaseMouseCapture();
        }
        if (extension.IsValid() && extension->getWords().IsValidIndex(drag.wordIndex))
        {
            const float x = geometry.AbsoluteToLocal(event.GetScreenSpacePosition()).X;
            updateDraft(getDragFrame(extension->getContext(), x));
            extension->getWords()[drag.wordIndex] = draftWord;
            extension->wordsChanged();
        }
        drag = {};
        return FReply::Handled().ReleaseMouseCapture();
    }

    virtual void OnMouseCaptureLost(const FCaptureLostEvent& event) override
    {
        drag = {};
        insertionAnchor = INDEX_NONE;
        insertionAnimation.Reset();
        Invalidate(EInvalidateWidgetReason::Paint);
        SLeafWidget::OnMouseCaptureLost(event);
    }

    virtual void OnMouseLeave(const FPointerEvent& event) override
    {
        hover = {};
        Invalidate(EInvalidateWidgetReason::Paint);
        SLeafWidget::OnMouseLeave(event);
    }

    virtual FReply OnMouseButtonDoubleClick(
        const FGeometry& geometry,
        const FPointerEvent& event) override
    {
        if (event.GetEffectingButton() == EKeys::LeftMouseButton)
        {
            const FHit hit = hitTest(geometry.AbsoluteToLocal(event.GetScreenSpacePosition()));
            if (hit.wordIndex != INDEX_NONE)
            {
                if (const TSharedPtr<FFaceCorrectionTimelineExtension> extension = owner.Pin())
                {
                    extension->reviewWord(hit.wordIndex);
                }
                return FReply::Handled();
            }
        }
        return FReply::Unhandled();
    }

    virtual FCursorReply OnCursorQuery(
        const FGeometry& geometry,
        const FPointerEvent& event) const override
    {
        const FHit hit = HasMouseCapture()
            ? drag
            : hitTest(geometry.AbsoluteToLocal(event.GetScreenSpacePosition()));
        if (hit.wordIndex == INDEX_NONE)
        {
            return FCursorReply::Unhandled();
        }
        return FCursorReply::Cursor(
            hit.handle == EHandle::WordMove
                ? EMouseCursor::CardinalCross
                : hit.handle == EHandle::SelectOnly
                    ? EMouseCursor::Default
                    : EMouseCursor::ResizeLeftRight);
    }

private:
    enum class EHandle
    {
        WordMove,
        SelectOnly,
        WordStart,
        WordEnd,
        BlendStart,
        BlendEnd,
        VisemeBoundary,
        TransitionStart,
        TransitionEnd,
        TongueLift,
        TonguePeak,
        TongueHoldEnd,
        TongueRelease,
        PlosivePressureStart,
        PlosiveRelease,
        PlosiveSettle
    };

    static constexpr EHandle tongueHandles[] = {
        EHandle::TongueLift, EHandle::TonguePeak, EHandle::TongueHoldEnd, EHandle::TongueRelease};
    static constexpr EHandle plosiveHandles[] = {
        EHandle::PlosivePressureStart, EHandle::PlosiveRelease, EHandle::PlosiveSettle};

    static bool isTongueHandle(const EHandle handle)
    {
        return handle >= EHandle::TongueLift && handle <= EHandle::TongueRelease;
    }

    struct FHit
    {
        int32 wordIndex = INDEX_NONE;
        int32 visemeIndex = INDEX_NONE;
        EHandle handle = EHandle::WordMove;
    };

    static TArray<FFaceCorrectionTongueGesture> getTongueGestures(
        const FFaceCorrectionTimelineExtension& extension,
        const FFaceCorrectionWordBlock& word)
    {
        const UFaceCorrectionConfig* config = extension.getConfig();
        return config ? FFaceCorrectionPreviewBuilder::buildTongueGestures(*config, word)
                      : TArray<FFaceCorrectionTongueGesture>();
    }

    static TArray<FFaceCorrectionPlosiveGesture> getPlosiveGestures(
        const FFaceCorrectionTimelineExtension& extension,
        const FFaceCorrectionWordBlock& word)
    {
        const UFaceCorrectionConfig* config = extension.getConfig();
        return config ? FFaceCorrectionPreviewBuilder::buildPlosiveGestures(*config, word)
                      : TArray<FFaceCorrectionPlosiveGesture>();
    }

    static bool hasLinkedPlosiveRelease(
        TConstArrayView<FFaceCorrectionPlosiveGesture> gestures, const int32 visemeIndex)
    {
        return gestures.ContainsByPredicate([visemeIndex](const FFaceCorrectionPlosiveGesture& gesture)
        {
            return gesture.visemeIndex == visemeIndex && gesture.drivesMouthBlend;
        });
    }

    void addTongueHoldMenuEntry(
        FMenuBuilder& menu,
        const FFaceCorrectionTimelineExtension& extension,
        const FHit& hit) const
    {
        const FFaceCorrectionWordBlock& word = extension.getWords()[hit.wordIndex];
        const auto gestures = getTongueGestures(extension, word);
        const FFaceCorrectionTongueGesture* gesture = gestures.FindByPredicate(
            [&hit](const FFaceCorrectionTongueGesture& candidate)
            {
                return candidate.visemeIndex == hit.visemeIndex;
            });
        if (gesture == nullptr)
        {
            return;
        }

        FFaceCorrectionTongueTiming timing = gesture->timing;
        const bool removeHold = timing.holdEndFrame != INDEX_NONE;
        const int32 fallFrames = timing.releaseFrame - timing.peakFrame;
        const bool canEdit = removeHold || fallFrames >= 2;
        timing.holdEndFrame = removeHold ? INDEX_NONE : timing.peakFrame + fallFrames / 2;
        const FGuid wordId = word.blockId;
        const FGuid visemeId = word.visemes[hit.visemeIndex].blockId;
        menu.AddMenuEntry(
            FText::FromString(removeHold ? TEXT("Remove Tongue Hold") : TEXT("Add Tongue Hold")),
            FText::FromString(removeHold ? TEXT("Start lowering the tongue as soon as it reaches the peak.")
                : canEdit ? TEXT("Hold the tongue at the peak until the new diamond.")
                : TEXT("Move the release diamond at least two frames after the peak to make room for a hold.")),
            FSlateIcon(),
            FUIAction(
                FExecuteAction::CreateLambda([weakOwner = owner, wordId, visemeId, timing]()
                {
                    if (const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weakOwner.Pin())
                    {
                        FFaceCorrectionWordBlock* currentWord = pinned->getWords().FindByPredicate(
                            [wordId](const FFaceCorrectionWordBlock& block) { return block.blockId == wordId; });
                        if (currentWord == nullptr)
                        {
                            return;
                        }
                        if (FFaceCorrectionVisemeBlock* viseme = currentWord->visemes.FindByPredicate(
                                [visemeId](const FFaceCorrectionVisemeBlock& block) { return block.blockId == visemeId; }))
                        {
                            viseme->lTongueTiming = timing;
                            pinned->wordsChanged();
                        }
                    }
                }),
                FCanExecuteAction::CreateLambda([canEdit]() { return canEdit; })));
    }

    static int32 getMouthBlendHandleVisemeIndex(
        const TArray<FFaceCorrectionTongueGesture>& tongueGestures,
        const int32 transitionCount,
        const int32 transitionIndex,
        const bool startHandle)
    {
        for (const FFaceCorrectionTongueGesture& gesture : tongueGestures)
        {
            const int32 firstTransition = gesture.previousVisemeIndex < gesture.visemeIndex
                ? gesture.previousVisemeIndex : 0;
            const int32 lastTransition = gesture.nextVisemeIndex > gesture.visemeIndex
                ? gesture.nextVisemeIndex - 1 : transitionCount - 1;
            if (transitionIndex < firstTransition || transitionIndex > lastTransition)
            {
                continue;
            }
            if (gesture.previousVisemeIndex != gesture.nextVisemeIndex)
            {
                if (startHandle && transitionIndex == firstTransition)
                {
                    return gesture.nextVisemeIndex;
                }
                if (!startHandle && transitionIndex == lastTransition)
                {
                    return gesture.previousVisemeIndex;
                }
            }
            return INDEX_NONE;
        }
        return startHandle ? transitionIndex + 1 : transitionIndex;
    }

    void selectGestureViseme(const FFaceCorrectionTimelineExtension& extension, const FHit& hit)
    {
        if (hit.handle == EHandle::WordMove || hit.handle == EHandle::SelectOnly)
        {
            const auto& visemes = extension.getWords()[hit.wordIndex].visemes;
            selectedGestureVisemeId = visemes.IsValidIndex(hit.visemeIndex)
                ? visemes[hit.visemeIndex].blockId : FGuid();
        }
    }

    bool isGestureSelected(const FFaceCorrectionWordBlock& word, const int32 visemeIndex) const
    {
        return word.visemes[visemeIndex].blockId == selectedGestureVisemeId;
    }

    static FVector2D getTongueHandleCenter(
        const FFaceCorrectionTongueGesture& gesture,
        const EHandle handle,
        const FHandposeTimelineExtensionContext& timeline)
    {
        switch (handle)
        {
        case EHandle::TongueLift:
            return {timeline.getOffsetAtFrame(gesture.timing.liftFrame), influenceGraphBottom};
        case EHandle::TonguePeak:
            return {timeline.getOffsetAtFrame(gesture.timing.peakFrame), influenceGraphTop};
        case EHandle::TongueHoldEnd:
            return {timeline.getOffsetAtFrame(gesture.timing.getHoldEndFrame()), influenceGraphTop};
        default:
            return {timeline.getOffsetAtFrame(gesture.timing.releaseFrame), influenceGraphBottom};
        }
    }

    static void drawGestureCurve(
        const TConstArrayView<int32> frames,
        const TFunctionRef<float(double)> evaluateWeight,
        const float peakY,
        const FLinearColor color,
        const float dashLength,
        const FHandposeTimelineExtensionContext& timeline,
        const FGeometry& geometry,
        FSlateWindowElementList& elements,
        const int32 layer)
    {
        TArray<FVector2f> curve;
        for (int32 index = 1; index < frames.Num(); ++index)
        {
            const int32 from = frames[index - 1];
            const int32 to = frames[index];
            if (from >= to)
            {
                continue;
            }
            for (int32 sample = curve.IsEmpty() ? 0 : 1; sample <= influenceCurveSamples / 2; ++sample)
            {
                const double frame = FMath::Lerp(
                    static_cast<double>(from), static_cast<double>(to),
                    static_cast<double>(sample) / (influenceCurveSamples / 2));
                curve.Emplace(timeline.getOffsetAtFrame(frame),
                    FMath::Lerp(influenceGraphBottom, peakY, evaluateWeight(frame)));
            }
        }
        if (curve.Num() >= 2)
        {
            FSlateDrawElement::MakeDashedLines(elements, layer + 5, geometry.ToPaintGeometry(),
                MoveTemp(curve), ESlateDrawEffect::None, color, 2.0f, dashLength);
        }
    }

    void drawGestureDiamond(
        const FHit& marker,
        const FVector2D center,
        const FLinearColor markerColor,
        const TCHAR* label,
        const FGeometry& geometry,
        const FSlateBrush& brush,
        FSlateWindowElementList& elements,
        const int32 layer) const
    {
        const auto matches = [&marker](const FHit& hit)
        {
            return hit.wordIndex == marker.wordIndex && hit.visemeIndex == marker.visemeIndex && hit.handle == marker.handle;
        };
        const bool highlighted = matches(hover) || matches(drag);
        const double radius = highlighted ? 7.0 : 5.0;
        const FLinearColor color = highlighted ? FLinearColor::White : markerColor;
        const FVector2D left = center - FVector2D(radius, 0.0);
        const FVector2D right = center + FVector2D(radius, 0.0);
        paintTriangle(left, center - FVector2D(0.0, radius), right,
            geometry, color, brush, elements, layer + 6);
        paintTriangle(left, right, center + FVector2D(0.0, radius),
            geometry, color, brush, elements, layer + 6);
        if (highlighted)
        {
            const double labelX = FMath::Clamp(
                center.X + 8.0, 0.0, FMath::Max(0.0, geometry.GetLocalSize().X - 115.0));
            FSlateDrawElement::MakeText(elements, layer + 8,
                geometry.ToPaintGeometry(FVector2f(115.0f, 16.0f),
                    FSlateLayoutTransform(FVector2f(labelX, center.Y - 15.0))),
                FText::FromString(label), FAppStyle::GetFontStyle(TEXT("SmallFont")),
                ESlateDrawEffect::None, FLinearColor::White);
        }
    }

    void drawTongueGesture(
        const FFaceCorrectionTongueGesture& gesture,
        const bool showHandles,
        const int32 wordIndex,
        const FHandposeTimelineExtensionContext& timeline,
        const FGeometry& geometry,
        const FSlateBrush& brush,
        FSlateWindowElementList& elements,
        const int32 layer) const
    {
        const int32 frames[] = {gesture.timing.liftFrame, gesture.timing.peakFrame,
            gesture.timing.getHoldEndFrame(), gesture.timing.releaseFrame};
        drawGestureCurve(frames, [&gesture](const double frame) { return gesture.evaluateTongueWeight(frame); },
            influenceGraphTop, showHandles ? tongueCurveColor : inactiveGestureColor, 5.0f,
            timeline, geometry, elements, layer);
        if (!showHandles)
        {
            return;
        }
        for (const EHandle handle : tongueHandles)
        {
            if (handle == EHandle::TongueHoldEnd && gesture.timing.getHoldEndFrame() == gesture.timing.peakFrame)
            {
                continue;
            }
            const TCHAR* label = handle == EHandle::TongueLift ? TEXT("Tongue lift")
                : handle == EHandle::TonguePeak ? TEXT("Tongue peak")
                : handle == EHandle::TongueHoldEnd ? TEXT("Tongue hold end") : TEXT("Tongue release");
            drawGestureDiamond({wordIndex, gesture.visemeIndex, handle}, getTongueHandleCenter(gesture, handle, timeline),
                tongueCurveColor, label, geometry, brush, elements, layer);
        }
    }

    static FVector2D getPlosiveHandleCenter(
        const FFaceCorrectionPlosiveGesture& gesture,
        const EHandle handle,
        const FHandposeTimelineExtensionContext& timeline)
    {
        if (handle == EHandle::PlosiveRelease)
        {
            return {timeline.getOffsetAtFrame(gesture.releaseFrame), influenceGraphMiddle};
        }
        const int32 frame = handle == EHandle::PlosivePressureStart ? gesture.pressureStartFrame : gesture.settleFrame;
        return {timeline.getOffsetAtFrame(frame), influenceGraphBottom};
    }

    void drawPlosiveGesture(
        const FFaceCorrectionPlosiveGesture& gesture,
        const bool showHandles,
        const int32 wordIndex,
        const FHandposeTimelineExtensionContext& timeline,
        const FGeometry& geometry,
        const FSlateBrush& brush,
        FSlateWindowElementList& elements,
        const int32 layer) const
    {
        const int32 frames[] = {gesture.pressureStartFrame, gesture.releaseFrame,
            gesture.getReturnStartFrame(), gesture.settleFrame};
        drawGestureCurve(frames, [&gesture](const double frame) { return gesture.evaluateWeight(frame); },
            influenceGraphMiddle, showHandles ? plosiveCurveColor : inactiveGestureColor, 3.0f,
            timeline, geometry, elements, layer);
        if (!showHandles)
        {
            return;
        }
        for (const EHandle handle : plosiveHandles)
        {
            const TCHAR* label = handle == EHandle::PlosivePressureStart ? TEXT("Pressure start")
                : handle == EHandle::PlosiveRelease ? TEXT("Plosive release") : TEXT("Settle");
            drawGestureDiamond({wordIndex, gesture.visemeIndex, handle}, getPlosiveHandleCenter(gesture, handle, timeline),
                plosiveCurveColor, label, geometry, brush, elements, layer);
        }
    }

    FHit hitTest(const FVector2D local) const
    {
        const TSharedPtr<FFaceCorrectionTimelineExtension> extension = owner.Pin();
        if (!extension.IsValid())
        {
            return {};
        }
        const FHandposeTimelineExtensionContext& timeline = extension->getContext();
        const TArray<FFaceCorrectionWordBlock>& words = extension->getWords();
        for (int32 wordIndex = words.Num() - 1; wordIndex >= 0; --wordIndex)
        {
            const FFaceCorrectionWordBlock& word = words[wordIndex];
            if (local.Y >= visemeTop)
            {
                const bool selected =
                    extension->getSelectedWordIndex() == wordIndex;
                const bool nearGraph = selected && local.Y >= influenceGraphTop - 8.0f;
                TArray<FFaceCorrectionPlosiveGesture> plosiveGestures;
                TArray<FFaceCorrectionTongueGesture> tongueGestures;
                if (nearGraph)
                {
                    plosiveGestures = getPlosiveGestures(*extension, word);
                    tongueGestures = getTongueGestures(*extension, word);
                }
                const bool lowerHandleRow = local.Y >= (tongueGestures.IsEmpty() && plosiveGestures.IsEmpty()
                    ? influenceGraphBottom - 4.0f : mouthBlendHandleRowTop);
                if (nearGraph && !lowerHandleRow)
                {
                    double bestDistance = 64.0;
                    FHit gestureHit;
                    const auto testDiamond = [&](const FVector2D center, const int32 visemeIndex, const EHandle handle)
                    {
                        const double distance = FVector2D::DistSquared(local, center);
                        if (distance < bestDistance)
                        {
                            bestDistance = distance;
                            gestureHit = {wordIndex, visemeIndex, handle};
                        }
                    };
                    for (const FFaceCorrectionTongueGesture& gesture : tongueGestures)
                    {
                        if (!isGestureSelected(word, gesture.visemeIndex))
                        {
                            continue;
                        }
                        for (const EHandle handle : tongueHandles)
                        {
                            if (handle == EHandle::TongueHoldEnd &&
                                gesture.timing.getHoldEndFrame() == gesture.timing.peakFrame)
                            {
                                continue;
                            }
                            testDiamond(getTongueHandleCenter(gesture, handle, timeline), gesture.visemeIndex, handle);
                        }
                    }
                    for (const FFaceCorrectionPlosiveGesture& gesture : plosiveGestures)
                    {
                        if (!isGestureSelected(word, gesture.visemeIndex))
                        {
                            continue;
                        }
                        for (const EHandle handle : plosiveHandles)
                        {
                            testDiamond(getPlosiveHandleCenter(gesture, handle, timeline), gesture.visemeIndex, handle);
                        }
                    }
                    if (gestureHit.wordIndex != INDEX_NONE)
                    {
                        return gestureHit;
                    }
                }
                const float blendLeft = timeline.getOffsetAtFrame(word.blendStartFrame);
                const float wordLeft = timeline.getOffsetAtFrame(word.startFrame);
                const float wordRight = timeline.getOffsetAtFrame(word.endFrame + 1);
                const float blendRight = timeline.getOffsetAtFrame(word.blendEndFrame + 1);
                const bool boundaryRow = local.Y >= boundaryHandleTop &&
                    local.Y < influenceGraphTop;
                if (selected && (boundaryRow || lowerHandleRow))
                {
                    float bestDistance = 11.0f;
                    FHit transitionHit;
                    if (boundaryRow)
                    {
                        const float startDistance = FMath::Abs(
                            static_cast<float>(local.X) - wordLeft);
                        if (startDistance <= bestDistance)
                        {
                            bestDistance = startDistance;
                            transitionHit = {
                                wordIndex,
                                INDEX_NONE,
                                EHandle::WordStart};
                        }
                        const float endDistance = FMath::Abs(
                            static_cast<float>(local.X) - wordRight);
                        if (endDistance <= bestDistance)
                        {
                            bestDistance = endDistance;
                            transitionHit = {
                                wordIndex,
                                INDEX_NONE,
                                EHandle::WordEnd};
                        }
                    }
                    else
                    {
                        const float startDistance = FMath::Abs(
                            static_cast<float>(local.X) - blendLeft);
                        if (startDistance <= bestDistance)
                        {
                            bestDistance = startDistance;
                            transitionHit = {
                                wordIndex,
                                INDEX_NONE,
                                EHandle::BlendStart};
                        }
                        const float endDistance = FMath::Abs(
                            static_cast<float>(local.X) - blendRight);
                        if (endDistance <= bestDistance)
                        {
                            bestDistance = endDistance;
                            transitionHit = {
                                wordIndex,
                                INDEX_NONE,
                                EHandle::BlendEnd};
                        }
                    }
                    for (int32 transitionIndex = 0;
                        transitionIndex < word.transitions.Num();
                        ++transitionIndex)
                    {
                        const FFaceCorrectionVisemeTransition& transition =
                            word.transitions[transitionIndex];
                        const EHandle firstHandle = boundaryRow
                            ? EHandle::VisemeBoundary
                            : EHandle::TransitionStart;
                        const float firstX = timeline.getOffsetAtFrame(
                            boundaryRow
                                ? transition.boundaryFrame
                                : transition.blendStartFrame);
                        const float firstDistance = FMath::Abs(
                            static_cast<float>(local.X) - firstX);
                        if (firstDistance <= bestDistance &&
                            (boundaryRow || (!hasLinkedPlosiveRelease(plosiveGestures, transitionIndex) &&
                                getMouthBlendHandleVisemeIndex(tongueGestures, word.transitions.Num(),
                                    transitionIndex, true) != INDEX_NONE)))
                        {
                            bestDistance = firstDistance;
                            transitionHit = {wordIndex, transitionIndex, firstHandle};
                        }
                        if (!boundaryRow && getMouthBlendHandleVisemeIndex(
                                tongueGestures, word.transitions.Num(), transitionIndex, false) != INDEX_NONE)
                        {
                            const float endX = timeline.getOffsetAtFrame(
                                transition.blendEndFrame + 1);
                            const float endDistance = FMath::Abs(
                                static_cast<float>(local.X) - endX);
                            if (endDistance <= bestDistance)
                            {
                                bestDistance = endDistance;
                                transitionHit = {
                                    wordIndex,
                                    transitionIndex,
                                    EHandle::TransitionEnd};
                            }
                        }
                    }
                    if (transitionHit.wordIndex != INDEX_NONE)
                    {
                        return transitionHit;
                    }
                }
                if (local.Y < boundaryHandleTop)
                {
                    for (int32 visemeIndex = 0;
                        visemeIndex < word.visemes.Num();
                        ++visemeIndex)
                    {
                        const FFaceCorrectionVisemeBlock& viseme =
                            word.visemes[visemeIndex];
                        const float left = timeline.getOffsetAtFrame(viseme.startFrame);
                        const float right = timeline.getOffsetAtFrame(viseme.endFrame + 1);
                        if (local.X >= left && local.X <= right)
                        {
                            return {wordIndex, visemeIndex, EHandle::WordMove};
                        }
                    }
                }
                if (selected && local.X >= blendLeft && local.X <= blendRight)
                {
                    return {wordIndex, INDEX_NONE, EHandle::SelectOnly};
                }
            }
            else
            {
                const float blendLeft = timeline.getOffsetAtFrame(word.blendStartFrame);
                const float left = timeline.getOffsetAtFrame(word.startFrame);
                const float right = timeline.getOffsetAtFrame(word.endFrame + 1);
                const float blendRight = timeline.getOffsetAtFrame(word.blendEndFrame + 1);
                if (local.Y >= wordBlendHandleTop &&
                    FMath::Abs(static_cast<float>(local.X) - blendLeft) <= 5.0f)
                {
                    return {wordIndex, INDEX_NONE, EHandle::BlendStart};
                }
                if (local.Y >= wordBlendHandleTop &&
                    FMath::Abs(static_cast<float>(local.X) - blendRight) <= 5.0f)
                {
                    return {wordIndex, INDEX_NONE, EHandle::BlendEnd};
                }
                if (local.Y < wordBlendHandleTop &&
                    FMath::Abs(static_cast<float>(local.X) - left) <= 5.0f)
                {
                    return {wordIndex, INDEX_NONE, EHandle::WordStart};
                }
                if (local.Y < wordBlendHandleTop &&
                    FMath::Abs(static_cast<float>(local.X) - right) <= 5.0f)
                {
                    return {wordIndex, INDEX_NONE, EHandle::WordEnd};
                }
                if (local.X >= blendLeft && local.X <= blendRight)
                {
                    return {wordIndex, INDEX_NONE, EHandle::WordMove};
                }
            }
        }
        return {};
    }

    void onActivityModelModified(
        const EAnimDataModelNotifyType&,
        IAnimationDataModel*,
        const FAnimDataModelNotifPayload&)
    {
        activityDirty = true;
    }

    static int32 getInsertionBoundary(
        const FHandposeTimelineExtensionContext& timeline,
        const float offset)
    {
        return FMath::Clamp(
            FMath::RoundToInt(offset / FMath::Max(timeline.pixelsPerFrame, UE_SMALL_NUMBER)),
            0, timeline.lastFrame + 1);
    }

    static void scrubInsertionBoundary(const FHandposeTimelineExtensionContext& timeline, const int32 boundary)
    {
        const TFunction<void(int32)> scrub = timeline.scrubToFrame;
        if (scrub)
        {
            scrub(FMath::Min(boundary, timeline.lastFrame));
        }
    }

    int32 getDragFrame(
        const FHandposeTimelineExtensionContext& timeline,
        const float offset) const
    {
        if (drag.handle == EHandle::WordEnd && offset >= timeline.getTotalWidth())
        {
            return timeline.lastFrame + 1;
        }
        return timeline.getFrameAtOffset(offset);
    }

    void updateDraft(const int32 frame)
    {
        const TSharedPtr<FFaceCorrectionTimelineExtension> extension = owner.Pin();
        if (!extension.IsValid())
        {
            return;
        }
        const int32 delta = frame - dragFrame;
        draftWord = originalWord;
        const auto preservePlosiveSpacing = [this, &extension](const int32 visemeIndex, const int32 blendPeakDelta = 0)
        {
            FFaceCorrectionPlosiveTiming& timing = draftWord.visemes[visemeIndex].plosiveTiming;
            const bool automaticStart = timing.pressureStartOffset == FFaceCorrectionPlosiveTiming::automaticOffset;
            const bool automaticSettle = timing.settleOffset == FFaceCorrectionPlosiveTiming::automaticOffset;
            if (!automaticStart && !automaticSettle && blendPeakDelta == 0)
            {
                return;
            }
            const auto gestures = getPlosiveGestures(*extension, originalWord);
            const FFaceCorrectionPlosiveGesture* gesture = gestures.FindByPredicate([visemeIndex](const FFaceCorrectionPlosiveGesture& candidate)
            {
                return candidate.visemeIndex == visemeIndex;
            });
            if (gesture == nullptr || (blendPeakDelta != 0 && gesture->drivesMouthBlend))
            {
                return;
            }
            if (automaticStart)
            {
                timing.pressureStartOffset = gesture->pressureStartFrame - gesture->boundaryFrame;
            }
            if (automaticSettle)
            {
                timing.settleOffset = gesture->settleFrame - gesture->boundaryFrame;
            }
            timing.pressureStartOffset += blendPeakDelta;
            if (timing.releaseOffset != FFaceCorrectionPlosiveTiming::automaticOffset)
            {
                timing.releaseOffset += blendPeakDelta;
            }
            timing.settleOffset += blendPeakDelta;
        };
        switch (drag.handle)
        {
        case EHandle::WordMove:
        {
            const int32 clampedDelta = FMath::Clamp(
                delta,
                -originalWord.blendStartFrame,
                extension->getContext().lastFrame - originalWord.blendEndFrame);
            draftWord.blendStartFrame += clampedDelta;
            draftWord.startFrame += clampedDelta;
            draftWord.endFrame += clampedDelta;
            draftWord.blendEndFrame += clampedDelta;
            for (FFaceCorrectionVisemeBlock& viseme : draftWord.visemes)
            {
                viseme.startFrame += clampedDelta;
                viseme.endFrame += clampedDelta;
                if (viseme.lTongueTiming.liftFrame != INDEX_NONE)
                {
                    viseme.lTongueTiming.liftFrame += clampedDelta;
                    viseme.lTongueTiming.peakFrame += clampedDelta;
                    viseme.lTongueTiming.releaseFrame += clampedDelta;
                    if (viseme.lTongueTiming.holdEndFrame != INDEX_NONE)
                    {
                        viseme.lTongueTiming.holdEndFrame += clampedDelta;
                    }
                }
            }
            for (FFaceCorrectionVisemeTransition& transition : draftWord.transitions)
            {
                transition.boundaryFrame += clampedDelta;
                transition.blendStartFrame += clampedDelta;
                transition.blendEndFrame += clampedDelta;
            }
            break;
        }
        case EHandle::WordStart:
        {
            const int32 maxStartFrame = draftWord.visemes.IsEmpty()
                ? draftWord.endFrame
                : draftWord.visemes[0].endFrame;
            draftWord.startFrame = FMath::Clamp(
                originalWord.startFrame + delta, 0, maxStartFrame);
            const int32 appliedDelta = draftWord.startFrame - originalWord.startFrame;
            draftWord.blendStartFrame = FMath::Max(
                0, originalWord.blendStartFrame + appliedDelta);
            if (!draftWord.visemes.IsEmpty())
            {
                draftWord.visemes[0].startFrame = draftWord.startFrame;
            }
            if (!draftWord.transitions.IsEmpty())
            {
                FFaceCorrectionVisemeTransition& first = draftWord.transitions[0];
                first.blendStartFrame = FMath::Max(
                    first.blendStartFrame, draftWord.startFrame);
            }
            break;
        }
        case EHandle::WordEnd:
        {
            const int32 lastFrame = extension->getContext().lastFrame;
            const int32 minEndFrame = draftWord.visemes.IsEmpty()
                ? draftWord.startFrame
                : draftWord.visemes.Last().startFrame;
            draftWord.endFrame = FMath::Clamp(
                originalWord.endFrame + delta, minEndFrame, lastFrame);
            const int32 appliedDelta = draftWord.endFrame - originalWord.endFrame;
            draftWord.blendEndFrame = FMath::Min(
                lastFrame, originalWord.blendEndFrame + appliedDelta);
            if (!draftWord.visemes.IsEmpty())
            {
                if (appliedDelta != 0)
                {
                    preservePlosiveSpacing(draftWord.visemes.Num() - 1);
                }
                draftWord.visemes.Last().endFrame = draftWord.endFrame;
            }
            if (!draftWord.transitions.IsEmpty())
            {
                FFaceCorrectionVisemeTransition& last = draftWord.transitions.Last();
                last.blendEndFrame = FMath::Min(
                    last.blendEndFrame, draftWord.endFrame);
            }
            break;
        }
        case EHandle::BlendStart:
            draftWord.blendStartFrame = FMath::Clamp(
                originalWord.blendStartFrame + delta,
                0,
                originalWord.startFrame);
            break;
        case EHandle::BlendEnd:
            draftWord.blendEndFrame = FMath::Clamp(
                originalWord.blendEndFrame + delta,
                originalWord.endFrame,
                extension->getContext().lastFrame);
            break;
        case EHandle::TongueLift:
        case EHandle::TonguePeak:
        case EHandle::TongueHoldEnd:
        case EHandle::TongueRelease:
        {
            FFaceCorrectionTongueTiming& timing = draftWord.visemes[drag.visemeIndex].lTongueTiming;
            const bool hasHold = timing.holdEndFrame > timing.peakFrame;
            if (drag.handle == EHandle::TongueLift)
            {
                timing.liftFrame = FMath::Clamp(
                    timing.liftFrame + delta, draftWord.blendStartFrame, timing.peakFrame);
            }
            else if (drag.handle == EHandle::TonguePeak)
            {
                timing.peakFrame = FMath::Clamp(
                    timing.peakFrame + delta, timing.liftFrame,
                    hasHold ? timing.holdEndFrame - 1 : timing.releaseFrame);
            }
            else if (drag.handle == EHandle::TongueHoldEnd)
            {
                timing.holdEndFrame = FMath::Clamp(
                    timing.holdEndFrame + delta, timing.peakFrame + 1, timing.releaseFrame - 1);
            }
            else
            {
                timing.releaseFrame = FMath::Clamp(
                    timing.releaseFrame + delta,
                    hasHold ? timing.holdEndFrame + 1 : timing.peakFrame, draftWord.blendEndFrame);
            }
            break;
        }
        case EHandle::PlosivePressureStart:
        case EHandle::PlosiveRelease:
        case EHandle::PlosiveSettle:
        {
            const auto gestures = getPlosiveGestures(*extension, originalWord);
            const FFaceCorrectionPlosiveGesture* gesture = gestures.FindByPredicate([this](const FFaceCorrectionPlosiveGesture& candidate)
            {
                return candidate.visemeIndex == drag.visemeIndex;
            });
            if (gesture == nullptr || delta == 0)
            {
                break;
            }
            FFaceCorrectionVisemeBlock& viseme = draftWord.visemes[drag.visemeIndex];
            FFaceCorrectionPlosiveTiming& timing = viseme.plosiveTiming;
            if (drag.handle == EHandle::PlosivePressureStart)
            {
                timing.pressureStartOffset = FMath::Clamp(gesture->pressureStartFrame + delta,
                    viseme.startFrame, gesture->releaseFrame) - gesture->boundaryFrame;
            }
            else if (drag.handle == EHandle::PlosiveRelease)
            {
                const int32 latestRelease = gesture->drivesMouthBlend
                    ? FMath::Min(gesture->boundaryFrame, gesture->settleFrame) : gesture->settleFrame;
                timing.releaseOffset = FMath::Clamp(gesture->releaseFrame + delta, gesture->pressureStartFrame,
                    latestRelease) - gesture->boundaryFrame;
            }
            else
            {
                timing.settleOffset = FMath::Clamp(gesture->settleFrame + delta,
                    gesture->releaseFrame, draftWord.blendEndFrame) - gesture->boundaryFrame;
            }
            break;
        }
        case EHandle::VisemeBoundary:
        case EHandle::TransitionStart:
        case EHandle::TransitionEnd:
            if (draftWord.transitions.IsValidIndex(drag.visemeIndex) &&
                draftWord.visemes.IsValidIndex(drag.visemeIndex + 1))
            {
                const FFaceCorrectionVisemeTransition& original =
                    originalWord.transitions[drag.visemeIndex];
                FFaceCorrectionVisemeTransition& transition =
                    draftWord.transitions[drag.visemeIndex];
                FFaceCorrectionVisemeBlock& previous =
                    draftWord.visemes[drag.visemeIndex];
                FFaceCorrectionVisemeBlock& next =
                    draftWord.visemes[drag.visemeIndex + 1];
                if (drag.handle == EHandle::VisemeBoundary)
                {
                    const int32 minimumBoundary = previous.startFrame + 1;
                    const int32 maximumBoundary = next.endFrame;
                    const int32 newBoundary = FMath::Clamp(
                        original.boundaryFrame + delta,
                        minimumBoundary,
                        maximumBoundary);
                    const int32 appliedDelta = newBoundary - original.boundaryFrame;
                    if (appliedDelta != 0)
                    {
                        preservePlosiveSpacing(drag.visemeIndex);
                    }
                    previous.endFrame = newBoundary - 1;
                    next.startFrame = newBoundary;
                    transition.boundaryFrame = newBoundary;
                    transition.blendStartFrame = FMath::Clamp(
                        original.blendStartFrame + appliedDelta,
                        previous.startFrame,
                        newBoundary);
                    transition.blendEndFrame = FMath::Clamp(
                        original.blendEndFrame + appliedDelta,
                        newBoundary,
                        next.endFrame);
                    if (draftWord.transitions.IsValidIndex(drag.visemeIndex - 1))
                    {
                        FFaceCorrectionVisemeTransition& previousTransition =
                            draftWord.transitions[drag.visemeIndex - 1];
                        previousTransition.blendEndFrame = FMath::Clamp(
                            previousTransition.blendEndFrame,
                            previousTransition.boundaryFrame,
                            previous.endFrame);
                    }
                    if (draftWord.transitions.IsValidIndex(drag.visemeIndex + 1))
                    {
                        FFaceCorrectionVisemeTransition& nextTransition =
                            draftWord.transitions[drag.visemeIndex + 1];
                        nextTransition.blendStartFrame = FMath::Clamp(
                            nextTransition.blendStartFrame,
                            next.startFrame,
                            nextTransition.boundaryFrame);
                    }
                }
                else if (drag.handle == EHandle::TransitionStart)
                {
                    transition.blendStartFrame = FMath::Clamp(
                        original.blendStartFrame + delta,
                        previous.startFrame,
                        transition.boundaryFrame);
                    if (const int32 appliedDelta = transition.blendStartFrame - original.blendStartFrame;
                        appliedDelta != 0)
                    {
                        preservePlosiveSpacing(drag.visemeIndex, appliedDelta);
                    }
                }
                else
                {
                    transition.blendEndFrame = FMath::Clamp(
                        original.blendEndFrame + delta,
                        transition.boundaryFrame,
                        next.endFrame);
                }
            }
            break;
        }
    }

    TWeakPtr<FFaceCorrectionTimelineExtension> owner;
    FGuid selectedGestureVisemeId;
    TWeakObjectPtr<UObject> activityModel;
    TArray<FName> activityCurveNames;
    TArray<TRange<int32>> lowActivityRanges;
    FFrameRate activityFrameRate;
    float activityThreshold = 0.0f;
    int32 activityLastFrame = INDEX_NONE;
    bool activityDirty = true;
    FHit hover;
    FHit drag;
    int32 dragFrame = 0;
    int32 insertionAnchor = INDEX_NONE;
    int32 insertionCursor = INDEX_NONE;
    TWeakObjectPtr<UAnimSequenceBase> insertionAnimation;
    FFaceCorrectionWordBlock originalWord;
    FFaceCorrectionWordBlock draftWord;
};

FFaceCorrectionTimelineExtension::FFaceCorrectionTimelineExtension()
{
    restoreConfig();
    assetPropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddRaw(
        this, &FFaceCorrectionTimelineExtension::onAssetPropertyChanged);
}

FFaceCorrectionTimelineExtension::~FFaceCorrectionTimelineExtension()
{
    FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(assetPropertyChangedHandle);
}

void FFaceCorrectionTimelineExtension::onAssetPropertyChanged(UObject* object, FPropertyChangedEvent& event)
{
    if (!config.IsValid())
    {
        return;
    }
    if (object == config.Get())
    {
        const FName property = event.GetMemberPropertyName();
        if (!words.IsEmpty() && (property.IsNone() ||
            property == GET_MEMBER_NAME_CHECKED(UFaceCorrectionConfig, wordBlendInCurve) ||
            property == GET_MEMBER_NAME_CHECKED(UFaceCorrectionConfig, wordBlendOutCurve) ||
            property == GET_MEMBER_NAME_CHECKED(UFaceCorrectionConfig, visemes) ||
            property == GET_MEMBER_NAME_CHECKED(UFaceCorrectionConfig, applyToBlendshapes)))
        {
            wordsChanged();
        }
        return;
    }
    if (object == config->mouthingRuleSet.Get())
    {
        if (const TSharedPtr<SWindow> window = rulesWindow.Pin())
        {
            window->RequestDestroyWindow();
        }
        if (!words.IsEmpty())
        {
            wordsChanged();
        }
        else
        {
            refreshReviewRules.ExecuteIfBound();
        }
    }
}

FName FFaceCorrectionTimelineExtension::getExtensionId() const
{
    return TEXT("FaceCorrection");
}

FText FFaceCorrectionTimelineExtension::getDisplayName() const
{
    return FText::FromString(TEXT("Mouth Correction"));
}

FText FFaceCorrectionTimelineExtension::getTooltip() const
{
    return FText::FromString(TEXT("Show the word-mouthing correction timeline."));
}

bool FFaceCorrectionTimelineExtension::isEnabled() const
{
    return enabled;
}

void FFaceCorrectionTimelineExtension::setEnabled(const bool newEnabled)
{
    enabled = newEnabled;
    if (!enabled)
    {
        selectWord(INDEX_NONE);
    }
    GConfig->SetBool(configSection, enabledKey, enabled, GEditorPerProjectIni);
    GConfig->Flush(false, GEditorPerProjectIni);
    if (context.requestPreviewRebuild)
    {
        context.requestPreviewRebuild(true);
    }
    if (context.setStatus)
    {
        context.setStatus(FText::FromString(
            enabled
                ? TEXT("Mouth correction mode is active. Click the lane to insert a word.")
                : TEXT("Mouth correction mode is inactive.")));
    }
}

void FFaceCorrectionTimelineExtension::onToolbarClicked()
{
    openSettings();
}

TSharedRef<SWidget> FFaceCorrectionTimelineExtension::createLane()
{
    const TWeakPtr<FFaceCorrectionTimelineExtension> weak = SharedThis(this);
    TSharedRef<SFaceCorrectionLane> createdLane =
        SNew(SFaceCorrectionLane).Owner(weak);
    lane = createdLane;

    return SNew(SBorder)
        .BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder")))
        .Padding(12.0f)
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot()
            .AutoHeight()
            .Padding(0.0f, 0.0f, 0.0f, 5.0f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot()
                .AutoWidth()
                .VAlign(VAlign_Center)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(TEXT("Mouth Correction")))
                    .Font(FAppStyle::GetFontStyle(TEXT("BoldFont")))
                ]
                + SHorizontalBox::Slot()
                .FillWidth(1.0f)
                + SHorizontalBox::Slot()
                .AutoWidth()
                [
                    SNew(STextBlock)
                    .Text_Lambda(
                        [weak]()
                        {
                            const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin();
                            return FText::FromString(
                                pinned.IsValid() && pinned->getConfig() != nullptr
                                    ? pinned->getConfig()->GetName()
                                    : TEXT("No config selected"));
                        })
                    .ColorAndOpacity(FSlateColor::UseSubduedForeground())
                ]
            ]
            + SVerticalBox::Slot()
            .AutoHeight()
            .HAlign(HAlign_Left)
            [
                createdLane
            ]
        ];
}

void FFaceCorrectionTimelineExtension::updateContext(
    const FHandposeTimelineExtensionContext& newContext)
{
    if (activeAnimation.Get() != newContext.animation.Get())
    {
        if (const TSharedPtr<SWindow> window = activeWindow.Pin())
        {
            activeWindow.Reset();
            window->RequestDestroyWindow();
        }
        words.Reset();
        selectedWordIndex = INDEX_NONE;
        activeAnimation = newContext.animation;
    }
    context = newContext;
    if (const TSharedPtr<SFaceCorrectionLane> pinned = lane.Pin())
    {
        pinned->refreshActivity(context, enabled ? config.Get() : nullptr);
        pinned->Invalidate(EInvalidateWidgetReason::Layout | EInvalidateWidgetReason::Paint);
    }
}

bool FFaceCorrectionTimelineExtension::hasPreviewChanges() const
{
    return config.IsValid() && !words.IsEmpty();
}

UAnimSequence* FFaceCorrectionTimelineExtension::buildPreview(
    UAnimSequence& source,
    FString& errorMessage)
{
    return config.IsValid()
        ? FFaceCorrectionPreviewBuilder::apply(source, *config, words, errorMessage)
        : &source;
}

bool FFaceCorrectionTimelineExtension::deleteSelection()
{
    if (!words.IsValidIndex(selectedWordIndex))
    {
        return false;
    }
    deleteWord(selectedWordIndex);
    return true;
}

const FHandposeTimelineExtensionContext&
FFaceCorrectionTimelineExtension::getContext() const
{
    return context;
}

const TArray<FFaceCorrectionWordBlock>&
FFaceCorrectionTimelineExtension::getWords() const
{
    return words;
}

TArray<FFaceCorrectionWordBlock>& FFaceCorrectionTimelineExtension::getWords()
{
    return words;
}

const UFaceCorrectionConfig* FFaceCorrectionTimelineExtension::getConfig() const
{
    return config.Get();
}

int32 FFaceCorrectionTimelineExtension::getSelectedWordIndex() const
{
    return selectedWordIndex;
}

void FFaceCorrectionTimelineExtension::selectWord(const int32 wordIndex)
{
    if (!words.IsValidIndex(wordIndex))
    {
        clearSelection();
    }
    else
    {
        selectedWordIndex = wordIndex;
        if (const TSharedPtr<SFaceCorrectionLane> pinned = lane.Pin())
        {
            pinned->Invalidate(EInvalidateWidgetReason::Layout | EInvalidateWidgetReason::Paint);
        }
    }
    const TFunction<void(bool)> reportSelection = context.reportSelection;
    if (reportSelection)
    {
        reportSelection(selectedWordIndex != INDEX_NONE);
    }
}

void FFaceCorrectionTimelineExtension::clearSelection()
{
    selectedWordIndex = INDEX_NONE;
    if (const TSharedPtr<SFaceCorrectionLane> pinned = lane.Pin())
    {
        pinned->Invalidate(EInvalidateWidgetReason::Layout | EInvalidateWidgetReason::Paint);
    }
}

void FFaceCorrectionTimelineExtension::openSettings()
{
    if (const TSharedPtr<SWindow> existing = settingsWindow.Pin())
    {
        existing->BringToFront(true);
        return;
    }

    const TSharedRef<SWindow> window = SNew(SFaceCorrectionDialog)
        .Title(FText::FromString(TEXT("Mouth Correction Settings")))
        .IsTopmostWindow(true)
        .ClientSize(FVector2D(540.0f, 190.0f))
        .SupportsMaximize(false)
        .SupportsMinimize(false);
    settingsWindow = window;
    const TWeakPtr<FFaceCorrectionTimelineExtension> weak = SharedThis(this);
    const TWeakPtr<SWindow> weakWindow = window;
    const TSharedRef<TWeakObjectPtr<UFaceCorrectionConfig>> selectedConfig =
        MakeShared<TWeakObjectPtr<UFaceCorrectionConfig>>(config.Get());
    const TSharedRef<bool> selectedEnabled = MakeShared<bool>(enabled);
    const TSharedRef<STextBlock> errorText = SNew(STextBlock).AutoWrapText(true);

    window->SetContent(
        SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(12.0f, 10.0f, 12.0f, 5.0f)
        [
            SNew(SCheckBox)
            .IsChecked_Lambda(
                [selectedEnabled]()
                {
                    return *selectedEnabled
                        ? ECheckBoxState::Checked
                        : ECheckBoxState::Unchecked;
                })
            .OnCheckStateChanged_Lambda(
                [selectedEnabled](const ECheckBoxState state)
                {
                    *selectedEnabled = state == ECheckBoxState::Checked;
                })
            [
                SNew(STextBlock)
                .Text(FText::FromString(TEXT("Enable Mouth Correction timeline")))
            ]
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(12.0f, 5.0f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot()
            .FillWidth(1.0f)
            .VAlign(VAlign_Center)
            [
                SNew(STextBlock)
                .Text(FText::FromString(TEXT("Mouth Correction Config")))
            ]
            + SHorizontalBox::Slot()
            .FillWidth(2.0f)
            [
                SNew(SObjectPropertyEntryBox)
                .AllowedClass(UFaceCorrectionConfig::StaticClass())
                .ObjectPath_Lambda(
                    [selectedConfig]()
                    {
                        return selectedConfig->IsValid()
                            ? selectedConfig->Get()->GetPathName()
                            : FString();
                    })
                .OnObjectChanged_Lambda(
                    [selectedConfig](const FAssetData& assetData)
                    {
                        *selectedConfig = Cast<UFaceCorrectionConfig>(assetData.GetAsset());
                    })
            ]
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(12.0f, 3.0f)
        [
            errorText
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .HAlign(HAlign_Right)
        .Padding(12.0f, 8.0f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot()
            .AutoWidth()
            .Padding(0.0f, 0.0f, 8.0f, 0.0f)
            [
                SNew(SButton)
                .Text(FText::FromString(TEXT("Cancel")))
                .OnClicked_Lambda(
                    [weakWindow]()
                    {
                        if (const TSharedPtr<SWindow> pinned = weakWindow.Pin())
                        {
                            pinned->RequestDestroyWindow();
                        }
                        return FReply::Handled();
                    })
            ]
            + SHorizontalBox::Slot()
            .AutoWidth()
            [
                SNew(SButton)
                .Text(FText::FromString(TEXT("Apply")))
                .OnClicked_Lambda(
                    [weak, weakWindow, selectedConfig, selectedEnabled, errorText]()
                    {
                        const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin();
                        if (!pinned.IsValid())
                        {
                            return FReply::Handled();
                        }
                        if (*selectedEnabled && !selectedConfig->IsValid())
                        {
                            errorText->SetText(FText::FromString(
                                TEXT("Choose a Mouth Correction config before enabling the timeline.")));
                            return FReply::Handled();
                        }
                        pinned->setConfig(selectedConfig->Get());
                        pinned->setEnabled(*selectedEnabled);
                        if (const TSharedPtr<SWindow> settings = weakWindow.Pin())
                        {
                            settings->RequestDestroyWindow();
                        }
                        return FReply::Handled();
                    })
            ]
        ]);
    window->SetOnWindowClosed(FOnWindowClosed::CreateLambda(
        [weak, weakWindow](const TSharedRef<SWindow>&)
        {
            if (const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin();
                pinned.IsValid() && pinned->settingsWindow.Pin() == weakWindow.Pin())
            {
                pinned->settingsWindow.Reset();
            }
        }));
    FSlateApplication::Get().AddWindow(window);
}

void FFaceCorrectionTimelineExtension::restoreConfig()
{
    FString assetPath;
    if (GConfig->GetString(configSection, configKey, assetPath, GEditorPerProjectIni) &&
        !assetPath.IsEmpty())
    {
        config.Reset(LoadObject<UFaceCorrectionConfig>(nullptr, *assetPath));
    }
    if (config.IsValid())
    {
        GConfig->GetBool(configSection, enabledKey, enabled, GEditorPerProjectIni);
    }
}

void FFaceCorrectionTimelineExtension::setConfig(UFaceCorrectionConfig* newConfig)
{
    config.Reset(newConfig);
    if (newConfig != nullptr)
    {
        GConfig->SetString(
            configSection,
            configKey,
            *newConfig->GetPathName(),
            GEditorPerProjectIni);
        GConfig->Flush(false, GEditorPerProjectIni);
    }
    wordsChanged();
}

void FFaceCorrectionTimelineExtension::insertWordAtFrame(
    const int32 frame,
    const int32 duration)
{
    if (!context.animation.IsValid())
    {
        return;
    }
    if (config.Get() == nullptr)
    {
        if (context.setStatus)
        {
            context.setStatus(FText::FromString(
                TEXT("Choose a Mouth Correction config before inserting a word.")));
        }
        return;
    }
    if (const TSharedPtr<SWindow> window = activeWindow.Pin())
    {
        window->BringToFront(true);
        return;
    }

    const TSharedRef<SWindow> window = SNew(SFaceCorrectionDialog)
        .Title(FText::FromString(TEXT("Insert Word Mouthing")))
        .IsTopmostWindow(true)
        .ClientSize(FVector2D(460.0f, 160.0f))
        .SupportsMaximize(false)
        .SupportsMinimize(false);
    activeWindow = window;
    const TWeakPtr<FFaceCorrectionTimelineExtension> weak = SharedThis(this);
    const TWeakPtr<SWindow> weakWindow = window;
    const TSharedRef<STextBlock> errorText = SNew(STextBlock)
        .AutoWrapText(true);
    const auto convert = [weak, weakWindow, errorText, frame, duration](const FText& input)
    {
        const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin();
        const TSharedPtr<SWindow> currentWindow = weakWindow.Pin();
        if (!pinned || !currentWindow || pinned->activeWindow.Pin() != currentWindow)
        {
            return FReply::Handled();
        }

        const FString text = input.ToString().TrimStartAndEnd();
        FString phonemeText;
        FString error;
        TArray<FFaceCorrectionReviewItem> items;
        if (text.IsEmpty() || !pinned->convertText(text, phonemeText, items, error))
        {
            errorText->SetText(FText::FromString(
                text.IsEmpty() ? TEXT("Enter a Dutch word or phrase.") : error));
            return FReply::Handled();
        }

        pinned->activeWindow.Reset();
        currentWindow->RequestDestroyWindow();
        pinned->openReview(text, phonemeText, MoveTemp(items), frame, INDEX_NONE, duration);
        return FReply::Handled();
    };
    const TSharedRef<SEditableTextBox> textBox = SNew(SEditableTextBox)
        .HintText(FText::FromString(TEXT("Dutch word or phrase")))
        .ClearKeyboardFocusOnCommit(false)
        .OnTextCommitted_Lambda([convert](const FText& text, const ETextCommit::Type commitType)
        {
            if (commitType == ETextCommit::OnEnter)
            {
                convert(text);
            }
        });
    window->SetContent(
        SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(10.0f, 10.0f, 10.0f, 6.0f)
        [
            textBox
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(10.0f, 0.0f)
        [
            errorText
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .HAlign(HAlign_Right)
        .Padding(10.0f)
        [
            SNew(SButton)
            .Text(FText::FromString(TEXT("Convert to Phonemes")))
            .OnClicked_Lambda(
                [convert, textBox]()
                {
                    return convert(textBox->GetText());
                })
        ]);
    window->SetWidgetToFocusOnActivate(textBox);
    window->SetOnWindowClosed(FOnWindowClosed::CreateLambda(
        [weak, weakWindow](const TSharedRef<SWindow>&)
        {
            if (const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin();
                pinned.IsValid() && pinned->activeWindow.Pin() == weakWindow.Pin())
            {
                pinned->activeWindow.Reset();
            }
        }));
    FSlateApplication::Get().AddWindow(window);
}

void FFaceCorrectionTimelineExtension::reviewWord(const int32 wordIndex)
{
    if (!words.IsValidIndex(wordIndex) || config.Get() == nullptr)
    {
        return;
    }
    selectWord(wordIndex);
    const FFaceCorrectionWordBlock& word = words[wordIndex];
    TArray<FFaceCorrectionReviewItem> items;
    items.Reserve(word.visemes.Num());
    for (const FFaceCorrectionVisemeBlock& viseme : word.visemes)
    {
        items.Add({viseme.sourcePhoneme, viseme.visemeId, viseme.blockId});
    }
    openReview(word.text, word.phonemeText, MoveTemp(items), word.startFrame, wordIndex);
}

void FFaceCorrectionTimelineExtension::openRulesForBlock(
    const int32 wordIndex,
    const int32 visemeIndex)
{
    if (!words.IsValidIndex(wordIndex) || config.Get() == nullptr)
    {
        return;
    }
    const TSharedRef<TStrongObjectPtr<UFaceCorrectionRuleSet>> ruleSet =
        MakeShared<TStrongObjectPtr<UFaceCorrectionRuleSet>>(config->mouthingRuleSet.LoadSynchronous());
    if (!ruleSet->IsValid())
    {
        FMessageDialog::Open(
            EAppMsgType::Ok,
            FText::FromString(
                TEXT("Assign a Mouthing Rule Set in the selected Mouth Correction config first.")));
        return;
    }
    if (const TSharedPtr<SWindow> existing = rulesWindow.Pin())
    {
        existing->RequestDestroyWindow();
    }
    const FFaceCorrectionWordBlock& word = words[wordIndex];
    const FGuid wordId = word.blockId;
    FGuid visemeId;
    FString selectionText = FString::Printf(TEXT("Word: %s"), *word.text);
    if (word.visemes.IsValidIndex(visemeIndex))
    {
        const FFaceCorrectionVisemeBlock& viseme = word.visemes[visemeIndex];
        visemeId = viseme.blockId;
        selectionText += FString::Printf(
            TEXT("    Viseme: %s → %s"),
            *viseme.sourcePhoneme,
            *viseme.visemeId.ToString());
    }

    const TSharedRef<SVerticalBox> appliedRuleRows = SNew(SVerticalBox);
    const TSharedRef<SWindow> window = SNew(SFaceCorrectionDialog)
        .Title(FText::FromString(TEXT("Block Mouthing Rules")))
        .IsTopmostWindow(true)
        .ClientSize(FVector2D(620.0f, 420.0f))
        .SupportsMaximize(false)
        .SupportsMinimize(false);
    rulesWindow = window;
    const TWeakPtr<FFaceCorrectionTimelineExtension> weak = SharedThis(this);
    const TWeakPtr<SWindow> weakWindow = window;
    const TSharedRef<TFunction<void()>> rebuildRows =
        MakeShared<TFunction<void()>>();
    const TWeakPtr<TFunction<void()>> weakRebuildRows = rebuildRows;
    *rebuildRows = [weak, ruleSet, appliedRuleRows, weakRebuildRows, wordId, visemeId]()
    {
        appliedRuleRows->ClearChildren();
        const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin();
        const FFaceCorrectionWordBlock* currentWord = pinned.IsValid()
            ? pinned->words.FindByPredicate([wordId](const FFaceCorrectionWordBlock& candidate)
                {
                    return candidate.blockId == wordId;
                })
            : nullptr;
        if (currentWord == nullptr)
        {
            return;
        }
        const int32 currentVisemeIndex = visemeId.IsValid()
            ? currentWord->visemes.IndexOfByPredicate([visemeId](const FFaceCorrectionVisemeBlock& candidate)
                {
                    return candidate.blockId == visemeId;
                })
            : INDEX_NONE;
        if (visemeId.IsValid() && currentVisemeIndex == INDEX_NONE)
        {
            return;
        }
        const FFaceCorrectionVisemeBlock* currentViseme = visemeId.IsValid()
            ? &currentWord->visemes[currentVisemeIndex] : nullptr;

        const auto addRuleRow = [&appliedRuleRows](
            const TSharedRef<SWidget>& leadingControl,
            const FText& name,
            const FFaceCorrectionRuleDefinition* definition,
            const TSharedRef<SWidget>& actions)
        {
            const FText stage = definition != nullptr
                ? StaticEnum<EFaceCorrectionRuleStage>()->GetDisplayNameTextByValue(
                    static_cast<int64>(definition->stage))
                : FText::GetEmpty();
            appliedRuleRows->AddSlot()
            .AutoHeight()
            .Padding(0.0f, 2.0f)
            [
                SNew(SBorder)
                .BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder")))
                .Padding(6.0f, 4.0f)
                [
                    SNew(SBox)
                    .MinDesiredHeight(22.0f)
                    [
                        SNew(SHorizontalBox)
                        + SHorizontalBox::Slot()
                        .AutoWidth()
                        .VAlign(VAlign_Center)
                        .Padding(0.0f, 0.0f, 8.0f, 0.0f)
                        [
                            SNew(SBox)
                            .WidthOverride(20.0f)
                            .HAlign(HAlign_Center)
                            [
                                leadingControl
                            ]
                        ]
                        + SHorizontalBox::Slot()
                        .FillWidth(1.0f)
                        .VAlign(VAlign_Center)
                        [
                            SNew(STextBlock)
                            .Text(name)
                        ]
                        + SHorizontalBox::Slot()
                        .AutoWidth()
                        .VAlign(VAlign_Center)
                        .Padding(8.0f, 0.0f)
                        [
                            SNew(STextBlock)
                            .Text(stage)
                            .ColorAndOpacity(FSlateColor::UseSubduedForeground())
                        ]
                        + SHorizontalBox::Slot()
                        .AutoWidth()
                        .VAlign(VAlign_Center)
                        [
                            actions
                        ]
                    ]
                ]
            ];
        };

        const TArray<FGuid>& disabledDefaults = currentViseme != nullptr
            ? currentViseme->disabledDefaultRuleIds : currentWord->disabledDefaultRuleIds;
        bool hasDefaultRules = false;
        for (const FFaceCorrectionRuleDefinition& rule : ruleSet->Get()->rules)
        {
            if (!rule.enabled || !rule.enabledByDefault ||
                !FFaceCorrectionPreviewBuilder::ruleMatchesBlock(rule, *currentWord, currentVisemeIndex))
            {
                continue;
            }
            const FGuid ruleId = rule.ruleId;
            const bool disabledOnWord = currentViseme != nullptr && currentWord->disabledDefaultRuleIds.Contains(ruleId);
            const bool checked = !disabledOnWord && !disabledDefaults.Contains(ruleId);
            if (!hasDefaultRules)
            {
                appliedRuleRows->AddSlot()
                .AutoHeight()
                .Padding(4.0f, 6.0f)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(TEXT("Enabled by default")))
                    .Font(FAppStyle::GetFontStyle(TEXT("BoldFont")))
                ];
                hasDefaultRules = true;
            }
            addRuleRow(
                SNew(SCheckBox)
                .IsChecked(checked ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
                .IsEnabled(!disabledOnWord)
                .ToolTipText(FText::FromString(disabledOnWord
                    ? TEXT("Disabled for the whole word.")
                    : TEXT("Allow this default rule to run when its conditions match this block.")))
                .OnCheckStateChanged_Lambda(
                    [weak, weakRebuildRows, wordId, visemeId, ruleId](ECheckBoxState state)
                    {
                        if (const TSharedPtr<FFaceCorrectionTimelineExtension> owner = weak.Pin())
                        {
                            if (owner->editBlockRules(wordId, visemeId, [ruleId, state](const FBlockRuleIds& ids)
                            {
                                if (state == ECheckBoxState::Checked)
                                {
                                    ids.disabledDefaults->RemoveSingle(ruleId);
                                }
                                else
                                {
                                    ids.disabledDefaults->AddUnique(ruleId);
                                }
                            }))
                            {
                                if (const TSharedPtr<TFunction<void()>> rebuild = weakRebuildRows.Pin())
                                {
                                    (*rebuild)();
                                }
                            }
                        }
                    }),
                rule.displayName,
                &rule,
                SNullWidget::NullWidget);
        }

        const TArray<FGuid>* appliedRuleIds = currentViseme != nullptr
            ? &currentViseme->appliedRuleIds : &currentWord->appliedRuleIds;
        if (appliedRuleIds->IsEmpty())
        {
            appliedRuleRows->AddSlot()
            .AutoHeight()
            .Padding(4.0f, 8.0f)
            [
                SNew(STextBlock)
                .Text(FText::FromString(hasDefaultRules
                    ? TEXT("No manually added rules.") : TEXT("No rules are applied to this block.")))
                .ColorAndOpacity(FSlateColor::UseSubduedForeground())
            ];
            return;
        }

        appliedRuleRows->AddSlot()
        .AutoHeight()
        .Padding(4.0f, 6.0f)
        [
            SNew(STextBlock)
            .Text(FText::FromString(TEXT("Manually added rules")))
            .Font(FAppStyle::GetFontStyle(TEXT("BoldFont")))
        ];

        for (int32 index = 0; index < appliedRuleIds->Num(); ++index)
        {
            const FGuid ruleId = (*appliedRuleIds)[index];
            const FFaceCorrectionRuleDefinition* definition =
                ruleSet->Get()->rules.FindByPredicate(
                    [ruleId](const FFaceCorrectionRuleDefinition& rule)
                    {
                        return rule.ruleId == ruleId;
                    });
            const FText name = definition != nullptr
                ? definition->displayName
                : FText::FromString(TEXT("Missing rule"));
            addRuleRow(
                SNew(STextBlock).Text(FText::AsNumber(index + 1)),
                name,
                definition,
                (
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot()
                    .AutoWidth()
                    [
                        SNew(SButton)
                        .Text(FText::FromString(TEXT("↑")))
                        .IsEnabled(index > 0)
                        .OnClicked_Lambda(
                            [weak, weakRebuildRows, wordId, visemeId, index]()
                            {
                                if (const TSharedPtr<FFaceCorrectionTimelineExtension> owner = weak.Pin())
                                {
                                    if (TArray<FGuid>* ids = owner->findBlockRuleIds(wordId, visemeId).applied;
                                        ids != nullptr && ids->IsValidIndex(index) && ids->IsValidIndex(index - 1))
                                    {
                                        ids->Swap(index, index - 1);
                                        owner->wordsChanged();
                                        if (const TSharedPtr<TFunction<void()>> rebuild =
                                            weakRebuildRows.Pin())
                                        {
                                            (*rebuild)();
                                        }
                                    }
                                }
                                return FReply::Handled();
                            })
                    ]
                    + SHorizontalBox::Slot()
                    .AutoWidth()
                    [
                        SNew(SButton)
                        .Text(FText::FromString(TEXT("↓")))
                        .IsEnabled(index + 1 < appliedRuleIds->Num())
                        .OnClicked_Lambda(
                            [weak, weakRebuildRows, wordId, visemeId, index]()
                            {
                                if (const TSharedPtr<FFaceCorrectionTimelineExtension> owner = weak.Pin())
                                {
                                    if (TArray<FGuid>* ids = owner->findBlockRuleIds(wordId, visemeId).applied;
                                        ids != nullptr && ids->IsValidIndex(index) && ids->IsValidIndex(index + 1))
                                    {
                                        ids->Swap(index, index + 1);
                                        owner->wordsChanged();
                                        if (const TSharedPtr<TFunction<void()>> rebuild =
                                            weakRebuildRows.Pin())
                                        {
                                            (*rebuild)();
                                        }
                                    }
                                }
                                return FReply::Handled();
                            })
                    ]
                    + SHorizontalBox::Slot()
                    .AutoWidth()
                    .Padding(4.0f, 0.0f, 0.0f, 0.0f)
                    [
                        SNew(SButton)
                        .Text(FText::FromString(TEXT("Remove")))
                        .OnClicked_Lambda(
                            [weak, weakRebuildRows, wordId, visemeId, ruleId]()
                            {
                                if (const TSharedPtr<FFaceCorrectionTimelineExtension> owner = weak.Pin())
                                {
                                    if (owner->editBlockRules(wordId, visemeId, [ruleId](const FBlockRuleIds& ids)
                                        {
                                            ids.applied->RemoveSingle(ruleId);
                                        }))
                                    {
                                        if (const TSharedPtr<TFunction<void()>> rebuild =
                                            weakRebuildRows.Pin())
                                        {
                                            (*rebuild)();
                                        }
                                    }
                                }
                                return FReply::Handled();
                            })
                    ]
                ));
        }
    };

    window->SetContent(
        SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(12.0f, 10.0f, 12.0f, 2.0f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot()
            .FillWidth(1.0f)
            .VAlign(VAlign_Center)
            [
                SNew(STextBlock)
                .Text(FText::FromString(selectionText))
                .Font(FAppStyle::GetFontStyle(TEXT("BoldFont")))
            ]
            + SHorizontalBox::Slot()
            .AutoWidth()
            [
                SNew(SButton)
                .Text(FText::FromString(TEXT("Add Rule")))
                .ToolTipText(FText::FromString(
                    TEXT("Choose a rule from the configured ruleset for this block.")))
                .OnClicked_Lambda(
                    [weak, weakWindow, ruleSet, rebuildRows, wordId, visemeId]()
                    {
                        const TSharedRef<SVerticalBox> pickerRows = SNew(SVerticalBox);
                        const TSharedRef<SWindow> picker = SNew(SFaceCorrectionDialog)
                            .Title(FText::FromString(TEXT("Add Rule to Block")))
                            .IsTopmostWindow(true)
                            .ClientSize(FVector2D(440.0f, 360.0f))
                            .SupportsMaximize(false)
                            .SupportsMinimize(false);
                        const TWeakPtr<SWindow> weakPicker = picker;
                        for (const FFaceCorrectionRuleDefinition& rule : ruleSet->Get()->rules)
                        {
                            const FGuid ruleId = rule.ruleId;
                            const bool alreadyApplied = [&weak, wordId, visemeId, ruleId]()
                            {
                                const TSharedPtr<FFaceCorrectionTimelineExtension> owner = weak.Pin();
                                const TArray<FGuid>* ids = owner.IsValid()
                                    ? owner->findBlockRuleIds(wordId, visemeId).applied
                                    : nullptr;
                                return ids != nullptr && ids->Contains(ruleId);
                            }();
                            const FText stage =
                                StaticEnum<EFaceCorrectionRuleStage>()->GetDisplayNameTextByValue(
                                    static_cast<int64>(rule.stage));
                            pickerRows->AddSlot()
                            .AutoHeight()
                            .Padding(4.0f, 2.0f)
                            [
                                SNew(SButton)
                                .IsEnabled(rule.enabled && !rule.enabledByDefault && !alreadyApplied)
                                .ToolTipText(FText::FromString(!rule.enabled
                                    ? TEXT("This rule is disabled in the ruleset.")
                                    : rule.enabledByDefault
                                        ? TEXT("Use the Enabled by default checkbox for this rule.")
                                        : TEXT("Apply this rule to the block.")))
                                .OnClicked_Lambda(
                                    [weak, weakPicker, rebuildRows, wordId, visemeId, ruleId]()
                                    {
                                        if (const TSharedPtr<FFaceCorrectionTimelineExtension> owner = weak.Pin())
                                        {
                                            if (owner->editBlockRules(wordId, visemeId, [ruleId](const FBlockRuleIds& ids)
                                                {
                                                    ids.applied->AddUnique(ruleId);
                                                }))
                                            {
                                                (*rebuildRows)();
                                            }
                                        }
                                        if (const TSharedPtr<SWindow> currentPicker = weakPicker.Pin())
                                        {
                                            currentPicker->RequestDestroyWindow();
                                        }
                                        return FReply::Handled();
                                    })
                                [
                                    SNew(SHorizontalBox)
                                    + SHorizontalBox::Slot()
                                    .FillWidth(1.0f)
                                    [
                                        SNew(STextBlock)
                                        .Text(rule.displayName)
                                    ]
                                    + SHorizontalBox::Slot()
                                    .AutoWidth()
                                    [
                                        SNew(STextBlock)
                                        .Text(stage)
                                        .ColorAndOpacity(FSlateColor::UseSubduedForeground())
                                    ]
                                ]
                            ];
                        }
                        picker->SetContent(
                            SNew(SScrollBox)
                            + SScrollBox::Slot()
                            [
                                pickerRows
                            ]);
                        if (const TSharedPtr<SWindow> parent = weakWindow.Pin())
                        {
                            FSlateApplication::Get().AddWindowAsNativeChild(picker, parent.ToSharedRef());
                        }
                        return FReply::Handled();
                    })
            ]
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(12.0f, 2.0f, 12.0f, 8.0f)
        [
            SNew(STextBlock)
            .Text(FText::FromString(
                TEXT("Duration, animation variant, L tongue, and plosive release rules take effect when their conditions match. Uncheck a default rule here to turn it off for this block.")))
            .ColorAndOpacity(FSlateColor::UseSubduedForeground())
            .AutoWrapText(true)
        ]
        + SVerticalBox::Slot()
        .FillHeight(1.0f)
        .Padding(12.0f, 4.0f, 12.0f, 12.0f)
        [
            SNew(SScrollBox)
            + SScrollBox::Slot()
            [
                appliedRuleRows
            ]
        ]);
    window->SetOnWindowClosed(FOnWindowClosed::CreateLambda(
        [weak, weakWindow](const TSharedRef<SWindow>&)
        {
            if (const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin();
                pinned.IsValid() && pinned->rulesWindow.Pin() == weakWindow.Pin())
            {
                pinned->rulesWindow.Reset();
            }
        }));
    (*rebuildRows)();
    FSlateApplication::Get().AddWindow(window);
}

FFaceCorrectionTimelineExtension::FBlockRuleIds FFaceCorrectionTimelineExtension::findBlockRuleIds(
    const FGuid wordId,
    const FGuid visemeId)
{
    FFaceCorrectionWordBlock* word = words.FindByPredicate(
        [wordId](const FFaceCorrectionWordBlock& candidate)
        {
            return candidate.blockId == wordId;
        });
    if (word == nullptr)
    {
        return {};
    }
    if (!visemeId.IsValid())
    {
        return {&word->appliedRuleIds, &word->disabledDefaultRuleIds, word};
    }
    FFaceCorrectionVisemeBlock* viseme = word->visemes.FindByPredicate(
        [visemeId](const FFaceCorrectionVisemeBlock& candidate)
        {
            return candidate.blockId == visemeId;
        });
    return viseme != nullptr
        ? FBlockRuleIds{&viseme->appliedRuleIds, &viseme->disabledDefaultRuleIds, word} : FBlockRuleIds();
}

bool FFaceCorrectionTimelineExtension::editBlockRules(
    const FGuid wordId,
    const FGuid visemeId,
    const TFunctionRef<void(const FBlockRuleIds&)> edit)
{
    const FBlockRuleIds ids = findBlockRuleIds(wordId, visemeId);
    if (ids.word == nullptr || !config.IsValid())
    {
        return false;
    }
    const UFaceCorrectionRuleSet* ruleSet = config->mouthingRuleSet.LoadSynchronous();
    const TArray<double> previousScales = FFaceCorrectionPreviewBuilder::getDurationScales(ruleSet, *ids.word);
    edit(ids);
    const TArray<double> currentScales = FFaceCorrectionPreviewBuilder::getDurationScales(ruleSet, *ids.word);
    if (previousScales != currentScales)
    {
        layoutWordVisemes(*config, currentScales, *ids.word);
    }
    wordsChanged();
    return true;
}

void FFaceCorrectionTimelineExtension::deleteWord(const int32 wordIndex)
{
    if (words.IsValidIndex(wordIndex))
    {
        words.RemoveAt(wordIndex);
        selectWord(INDEX_NONE);
        wordsChanged();
    }
}

void FFaceCorrectionTimelineExtension::wordsChanged()
{
    const FGuid selectedId = words.IsValidIndex(selectedWordIndex)
        ? words[selectedWordIndex].blockId
        : FGuid();
    words.Sort(
        [](const FFaceCorrectionWordBlock& left, const FFaceCorrectionWordBlock& right)
        {
            return left.startFrame < right.startFrame;
        });
    selectedWordIndex = selectedId.IsValid()
        ? words.IndexOfByPredicate(
            [selectedId](const FFaceCorrectionWordBlock& word)
            {
                return word.blockId == selectedId;
            })
        : INDEX_NONE;
    if (const TSharedPtr<SFaceCorrectionLane> pinned = lane.Pin())
    {
        pinned->Invalidate(EInvalidateWidgetReason::Layout | EInvalidateWidgetReason::Paint);
    }
    if (context.requestPreviewRebuild)
    {
        context.requestPreviewRebuild(true);
    }
    refreshReviewRules.ExecuteIfBound();
}

bool FFaceCorrectionTimelineExtension::convertText(
    const FString& text,
    FString& phonemeText,
    TArray<FFaceCorrectionReviewItem>& items,
    FString& errorMessage) const
{
    if (config.Get() == nullptr)
    {
        errorMessage = TEXT("Choose a Mouth Correction config.");
        return false;
    }
#if WITH_PIPER_TTS
    const UPiperVoiceProfile* profile =
        Cast<UPiperVoiceProfile>(config->phonemeProfile.LoadSynchronous());
    if (profile == nullptr)
    {
        errorMessage = TEXT("Choose a Piper voice profile in the Mouth Correction config.");
        return false;
    }
    phonemeText = UPiperBlueprintLibrary::textToPhonemes(text, profile, errorMessage);
    if (phonemeText.IsEmpty())
    {
        return false;
    }
#else
    errorMessage = TEXT("PiperTTS is not available in this project.");
    return false;
#endif

    for (const FString& phoneme : splitPhonemes(phonemeText))
    {
        items.Add({phoneme, config->findVisemeId(phoneme)});
    }
    if (items.IsEmpty())
    {
        errorMessage = TEXT("No phonemes were found in the Piper result.");
        return false;
    }
    return true;
}

TArray<FString> FFaceCorrectionTimelineExtension::splitPhonemes(
    const FString& phonemeText) const
{
    TArray<FString> result;
    FString prefix;
    bool joinNext = false;
    for (int32 index = 0; index < phonemeText.Len(); ++index)
    {
        const TCHAR character = phonemeText[index];
        if (FChar::IsWhitespace(character) ||
            character == TEXT('|') ||
            character == TEXT('/') ||
            character == TEXT(',') ||
            character == TEXT('.') ||
            character == TEXT(';'))
        {
            continue;
        }
        if (isStress(character))
        {
            prefix.AppendChar(character);
            continue;
        }
        if (isModifier(character))
        {
            if (!result.IsEmpty())
            {
                result.Last().AppendChar(character);
            }
            continue;
        }
        if (character == TEXT('\u0361') || character == TEXT('\u035C'))
        {
            if (!result.IsEmpty())
            {
                result.Last().AppendChar(character);
                joinNext = true;
            }
            continue;
        }
        if (joinNext && !result.IsEmpty())
        {
            result.Last().AppendChar(character);
            joinNext = false;
            continue;
        }
        FString phoneme = MoveTemp(prefix);
        prefix.Reset();
        phoneme.AppendChar(character);
        result.Add(MoveTemp(phoneme));
    }
    if (!prefix.IsEmpty() && !result.IsEmpty())
    {
        result.Last() += prefix;
    }
    return result;
}

void FFaceCorrectionTimelineExtension::openReview(
    const FString& text,
    const FString& phonemeText,
    TArray<FFaceCorrectionReviewItem> items,
    const int32 startFrame,
    const int32 wordIndex,
    const int32 duration)
{
    if (const TSharedPtr<SWindow> window = activeWindow.Pin())
    {
        window->BringToFront(true);
        return;
    }
    if (config.Get() == nullptr)
    {
        return;
    }

    const TSharedRef<SWindow> window = SNew(SFaceCorrectionDialog)
        .Title(FText::FromString(TEXT("Review Phonemes and Visemes")))
        .IsTopmostWindow(true)
        .ClientSize(FVector2D(760.0f, 520.0f))
        .SupportsMaximize(false)
        .SupportsMinimize(false);
    activeWindow = window;
    const TWeakPtr<FFaceCorrectionTimelineExtension> weak = SharedThis(this);
    const TWeakPtr<SWindow> weakWindow = window;
    const FGuid wordId = words.IsValidIndex(wordIndex) ? words[wordIndex].blockId : FGuid();
    const auto findReviewedWord = [wordId](const FFaceCorrectionTimelineExtension& extension)
    {
        return wordId.IsValid() ? extension.words.IndexOfByPredicate(
            [wordId](const FFaceCorrectionWordBlock& word) { return word.blockId == wordId; }) : INDEX_NONE;
    };
    const TSharedRef<SFaceCorrectionReviewWidget> review = SNew(SFaceCorrectionReviewWidget)
        .Items(MoveTemp(items))
        .VisemeIds(config->getVisemeIds())
        .PhonemeText(phonemeText)
        .SelectedDuration(duration)
        .OwnerWindow(weakWindow)
        .DescribeRules(
            [weak, findReviewedWord](const TArray<FFaceCorrectionReviewItem>& reviewedItems)
            {
                const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin();
                if (!pinned || !pinned->config.IsValid())
                {
                    return TArray<FText>();
                }
                const UFaceCorrectionRuleSet* ruleSet = pinned->config->mouthingRuleSet.LoadSynchronous();
                if (ruleSet == nullptr)
                {
                    return TArray<FText>();
                }
                const int32 currentIndex = findReviewedWord(*pinned);
                const FFaceCorrectionWordBlock* existing = pinned->words.IsValidIndex(currentIndex)
                    ? &pinned->words[currentIndex] : nullptr;
                FFaceCorrectionWordBlock draft;
                if (existing != nullptr)
                {
                    draft.appliedRuleIds = existing->appliedRuleIds;
                    draft.disabledDefaultRuleIds = existing->disabledDefaultRuleIds;
                }
                draft.visemes.Reserve(reviewedItems.Num());
                for (const FFaceCorrectionReviewItem& item : reviewedItems)
                {
                    FFaceCorrectionVisemeBlock& viseme = draft.visemes.AddDefaulted_GetRef();
                    if (existing != nullptr && item.blockId.IsValid())
                    {
                        if (const FFaceCorrectionVisemeBlock* previous = existing->visemes.FindByPredicate(
                            [&item](const FFaceCorrectionVisemeBlock& block) { return block.blockId == item.blockId; }))
                        {
                            viseme.appliedRuleIds = previous->appliedRuleIds;
                            viseme.disabledDefaultRuleIds = previous->disabledDefaultRuleIds;
                        }
                    }
                    viseme.sourcePhoneme = item.phoneme.TrimStartAndEnd();
                    if (viseme.sourcePhoneme.IsEmpty())
                    {
                        viseme.sourcePhoneme = TEXT("manual");
                    }
                    viseme.visemeId = item.visemeId;
                }
                return FFaceCorrectionPreviewBuilder::describeMatchingRules(ruleSet, draft);
            })
        .OnContinue(
            [weak, text, phonemeText, startFrame, wordId, duration, findReviewedWord](
                const TArray<FFaceCorrectionReviewItem>& reviewedItems)
            {
                if (const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin())
                {
                    const int32 currentIndex = findReviewedWord(*pinned);
                    if (wordId.IsValid() && currentIndex == INDEX_NONE)
                    {
                        return;
                    }
                    pinned->commitReview(
                        text,
                        phonemeText,
                        reviewedItems,
                        startFrame,
                        currentIndex,
                        duration);
                }
            });
    window->SetContent(review);
    window->SetWidgetToFocusOnActivate(review);
    refreshReviewRules = FSimpleDelegate::CreateSP(review, &SFaceCorrectionReviewWidget::refreshRuleIndicators);
    window->SetOnWindowClosed(FOnWindowClosed::CreateLambda(
        [weak, weakWindow](const TSharedRef<SWindow>&)
        {
            if (const TSharedPtr<FFaceCorrectionTimelineExtension> pinned = weak.Pin();
                pinned.IsValid() && pinned->activeWindow.Pin() == weakWindow.Pin())
            {
                pinned->activeWindow.Reset();
                pinned->refreshReviewRules.Unbind();
            }
        }));
    FSlateApplication::Get().AddWindow(window);
}

void FFaceCorrectionTimelineExtension::commitReview(
    const FString& text,
    const FString& phonemeText,
    const TArray<FFaceCorrectionReviewItem>& items,
    const int32 requestedStartFrame,
    const int32 wordIndex,
    const int32 duration)
{
    if (config.Get() == nullptr || items.IsEmpty() || !context.animation.IsValid())
    {
        return;
    }

    int32 baseDuration = 0;
    for (const FFaceCorrectionReviewItem& item : items)
    {
        baseDuration += getBaseVisemeDuration(*config, item.visemeId);
    }

    FFaceCorrectionWordBlock word;
    int32 totalDuration = duration == INDEX_NONE
        ? FMath::Max(baseDuration, config->minimumWordDurationFrames)
        : duration;
    int32 startFrame = FMath::Clamp(requestedStartFrame, 0, context.lastFrame);
    int32 blendInFrames = config->defaultBlendInFrames;
    int32 blendOutFrames = config->defaultBlendOutFrames;
    if (words.IsValidIndex(wordIndex))
    {
        word = words[wordIndex];
        blendInFrames = word.startFrame - word.blendStartFrame;
        blendOutFrames = word.blendEndFrame - word.endFrame;
        startFrame = word.startFrame;
        totalDuration = word.endFrame - word.startFrame + 1;
    }
    totalDuration = FMath::Clamp(totalDuration, 1, context.lastFrame - startFrame + 1);
    if (duration != INDEX_NONE && totalDuration < items.Num())
    {
        return;
    }
    word.text = text;
    word.phonemeText = phonemeText;
    word.startFrame = startFrame;
    word.endFrame = startFrame + totalDuration - 1;
    word.blendStartFrame = FMath::Max(
        0,
        word.startFrame - blendInFrames);
    word.blendEndFrame = FMath::Min(
        context.lastFrame,
        word.endFrame + blendOutFrames);
    const TArray<FFaceCorrectionVisemeBlock> previousVisemes = MoveTemp(word.visemes);

    for (const FFaceCorrectionReviewItem& item : items)
    {
        const FFaceCorrectionVisemeBlock* previous = item.blockId.IsValid()
            ? previousVisemes.FindByPredicate([&item](const FFaceCorrectionVisemeBlock& block)
                {
                    return block.blockId == item.blockId;
                })
            : nullptr;
        FFaceCorrectionVisemeBlock viseme = previous != nullptr
            ? *previous
            : FFaceCorrectionVisemeBlock();
        viseme.sourcePhoneme = item.phoneme;
        viseme.visemeId = item.visemeId;
        word.visemes.Add(MoveTemp(viseme));
    }

    word.transitions.Reset();
    const UFaceCorrectionRuleSet* ruleSet = config->mouthingRuleSet.LoadSynchronous();
    layoutWordVisemes(*config, FFaceCorrectionPreviewBuilder::getDurationScales(ruleSet, word), word);

    if (words.IsValidIndex(wordIndex))
    {
        words[wordIndex] = MoveTemp(word);
    }
    else
    {
        words.Add(MoveTemp(word));
    }
    wordsChanged();
    if (context.setStatus)
    {
        context.setStatus(FText::FromString(TEXT("Added word mouthing to the Mouth Correction timeline.")));
    }
}

#endif
