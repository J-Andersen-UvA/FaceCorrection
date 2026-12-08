#pragma once

#if WITH_HANDPOSE_TIMELINE

#include "FaceCorrectionConfig.h"
#include "FaceCorrectionTypes.h"
#include "HandposeTimelineExtension.h"
#include "UObject/StrongObjectPtr.h"

class SFaceCorrectionLane;
class SWindow;

struct FFaceCorrectionReviewItem
{
    FString phoneme;
    FName visemeId;
    FGuid blockId;
};

class FFaceCorrectionTimelineExtension final
    : public IHandposeTimelineExtension
    , public TSharedFromThis<FFaceCorrectionTimelineExtension>
{
public:
    FFaceCorrectionTimelineExtension();
    virtual ~FFaceCorrectionTimelineExtension() override;

    virtual FName getExtensionId() const override;
    virtual FText getDisplayName() const override;
    virtual FText getTooltip() const override;
    virtual bool isEnabled() const override;
    virtual void setEnabled(bool enabled) override;
    virtual void onToolbarClicked() override;
    virtual TSharedRef<SWidget> createLane() override;
    virtual void updateContext(const FHandposeTimelineExtensionContext& context) override;
    virtual bool hasPreviewChanges() const override;
    virtual UAnimSequence* buildPreview(
        UAnimSequence& source,
        FString& errorMessage) override;
    virtual bool deleteSelection() override;
    virtual void clearSelection() override;

    const FHandposeTimelineExtensionContext& getContext() const;
    const TArray<FFaceCorrectionWordBlock>& getWords() const;
    TArray<FFaceCorrectionWordBlock>& getWords();
    const UFaceCorrectionConfig* getConfig() const;
    int32 getSelectedWordIndex() const;
    void selectWord(int32 wordIndex);
    void insertWordAtFrame(int32 frame, int32 duration = INDEX_NONE);
    void reviewWord(int32 wordIndex);
    void openRulesForBlock(int32 wordIndex, int32 visemeIndex);
    void deleteWord(int32 wordIndex);
    void wordsChanged();

private:
    struct FBlockRuleIds
    {
        TArray<FGuid>* applied = nullptr;
        TArray<FGuid>* disabledDefaults = nullptr;
        FFaceCorrectionWordBlock* word = nullptr;
    };

    FBlockRuleIds findBlockRuleIds(FGuid wordId, FGuid visemeId);
    bool editBlockRules(FGuid wordId, FGuid visemeId, TFunctionRef<void(const FBlockRuleIds&)> edit);
    void onAssetPropertyChanged(UObject* object, FPropertyChangedEvent& event);
    void openSettings();
    void restoreConfig();
    void setConfig(UFaceCorrectionConfig* newConfig);
    bool convertText(
        const FString& text,
        FString& phonemeText,
        TArray<FFaceCorrectionReviewItem>& items,
        FString& errorMessage) const;
    void openReview(
        const FString& text,
        const FString& phonemeText,
        TArray<FFaceCorrectionReviewItem> items,
        int32 startFrame,
        int32 wordIndex,
        int32 duration = INDEX_NONE);
    void commitReview(
        const FString& text,
        const FString& phonemeText,
        const TArray<FFaceCorrectionReviewItem>& items,
        int32 startFrame,
        int32 wordIndex,
        int32 duration);
    TArray<FString> splitPhonemes(const FString& phonemeText) const;

    bool enabled = false;
    FHandposeTimelineExtensionContext context;
    TStrongObjectPtr<UFaceCorrectionConfig> config;
    TArray<FFaceCorrectionWordBlock> words;
    TWeakPtr<SFaceCorrectionLane> lane;
    TWeakPtr<SWindow> activeWindow;
    TWeakPtr<SWindow> settingsWindow;
    TWeakPtr<SWindow> rulesWindow;
    TWeakObjectPtr<UAnimSequenceBase> activeAnimation;
    FDelegateHandle assetPropertyChangedHandle;
    FSimpleDelegate refreshReviewRules;
    int32 selectedWordIndex = INDEX_NONE;
};

#endif
