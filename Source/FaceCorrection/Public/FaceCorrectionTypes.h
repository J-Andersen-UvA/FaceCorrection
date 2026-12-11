#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "FaceCorrectionTypes.generated.h"

UENUM(BlueprintType)
enum class EFaceCorrectionType : uint8
{
    Mouthing,
    MouthGesture,
    FacialProfile
};

UENUM(BlueprintType)
enum class EFaceCorrectionCurveBlendMode : uint8
{
    Replace,
    Additive
};

UENUM(BlueprintType)
enum class EFaceCorrectionNullBehavior : uint8
{
    Transition,
    UsePrevious,
    UseNext,
    Rest,
    Manual
};

UENUM(BlueprintType)
enum class EFaceCorrectionTransitionType : uint8
{
    Smooth,
    Linear,
    Sharp,
    EaseIntoNext,
    HoldThenRelease
};

UENUM(BlueprintType)
enum class EFaceCorrectionWordBlendCurve : uint8
{
    CubicEaseInOut UMETA(DisplayName = "Cubic Ease In-Out"),
    SmoothStep UMETA(DisplayName = "SmoothStep"),
    Linear,
    EaseIn UMETA(DisplayName = "Ease In (Slow Start)"),
    EaseOut UMETA(DisplayName = "Ease Out (Slow Finish)")
};

USTRUCT()
struct FACECORRECTION_API FFaceCorrectionTongueTiming
{
    GENERATED_BODY()

    UPROPERTY()
    int32 liftFrame = INDEX_NONE;

    UPROPERTY()
    int32 peakFrame = INDEX_NONE;

    UPROPERTY()
    int32 releaseFrame = INDEX_NONE;

    UPROPERTY()
    int32 holdEndFrame = INDEX_NONE;

    int32 getHoldEndFrame() const { return FMath::Max(peakFrame, holdEndFrame); }
};

USTRUCT()
struct FACECORRECTION_API FFaceCorrectionPlosiveTiming
{
    GENERATED_BODY()

    static constexpr int32 automaticOffset = MIN_int32;

    UPROPERTY()
    int32 pressureStartOffset = automaticOffset;

    UPROPERTY()
    int32 releaseOffset = automaticOffset;

    UPROPERTY()
    int32 settleOffset = automaticOffset;
};

USTRUCT(BlueprintType)
struct FACECORRECTION_API FFaceCorrectionVisemeBlock
{
    GENERATED_BODY()

    FFaceCorrectionVisemeBlock();

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    FGuid blockId;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FString sourcePhoneme;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FName visemeId;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 startFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 endFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction", meta = (ClampMin = "0.0"))
    float weight = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    EFaceCorrectionNullBehavior nullBehavior = EFaceCorrectionNullBehavior::Transition;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    TArray<FGuid> appliedRuleIds;

    UPROPERTY()
    TArray<FGuid> disabledDefaultRuleIds;

    UPROPERTY()
    FFaceCorrectionTongueTiming lTongueTiming;

    UPROPERTY()
    FFaceCorrectionPlosiveTiming plosiveTiming;

    bool isValid() const;
    bool isNull(FName nullVisemeId) const;
};

USTRUCT(BlueprintType)
struct FACECORRECTION_API FFaceCorrectionVisemeTransition
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 boundaryFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 blendStartFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 blendEndFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    EFaceCorrectionTransitionType transitionType = EFaceCorrectionTransitionType::Smooth;

    bool isValid(
        const FFaceCorrectionVisemeBlock& previous,
        const FFaceCorrectionVisemeBlock& next) const;
    float evaluateAlpha(double frame) const;
};

USTRUCT(BlueprintType)
struct FACECORRECTION_API FFaceCorrectionWordBlock
{
    GENERATED_BODY()

    FFaceCorrectionWordBlock();

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    FGuid blockId;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FString text;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FString phonemeText;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 startFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 endFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 blendStartFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 blendEndFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    TArray<FFaceCorrectionVisemeBlock> visemes;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    TArray<FFaceCorrectionVisemeTransition> transitions;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    TArray<FGuid> appliedRuleIds;

    UPROPERTY()
    TArray<FGuid> disabledDefaultRuleIds;

    bool isValid() const;
    float evaluateWeight(
        double frame,
        EFaceCorrectionWordBlendCurve blendIn = EFaceCorrectionWordBlendCurve::CubicEaseInOut,
        EFaceCorrectionWordBlendCurve blendOut = EFaceCorrectionWordBlendCurve::CubicEaseInOut) const;
};

USTRUCT(BlueprintType)
struct FACECORRECTION_API FFaceCorrectionCurveRule
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    bool enabled = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FName sourceCurve;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FName targetCurve;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    EFaceCorrectionCurveBlendMode blendMode =
        EFaceCorrectionCurveBlendMode::Replace;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    float multiplier = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    float offset = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    bool clampOutput = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction", meta = (EditCondition = "clampOutput"))
    float minimumValue = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction", meta = (EditCondition = "clampOutput"))
    float maximumValue = 1.0f;

    bool isValid() const;
    FName getTargetCurve() const;
    float transformValue(float sourceValue) const;
};

UCLASS(BlueprintType)
class FACECORRECTION_API UFaceCorrectionProfile : public UDataAsset
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    FText displayName;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    EFaceCorrectionType correctionType = EFaceCorrectionType::Mouthing;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    TArray<FFaceCorrectionCurveRule> curveRules;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float defaultStrength = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction", meta = (ClampMin = "0"))
    int32 defaultBlendInFrames = 4;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction", meta = (ClampMin = "0"))
    int32 defaultBlendOutFrames = 4;

    const FFaceCorrectionCurveRule* findRule(FName sourceCurve) const;
    TArray<FName> getAllowedSourceCurves() const;
};

USTRUCT(BlueprintType)
struct FACECORRECTION_API FFaceCorrectionGeneratedCurve
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FName sourceCurve;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    TArray<float> values;

    bool isValid(int32 expectedSampleCount) const;
};

USTRUCT(BlueprintType)
struct FACECORRECTION_API FFaceCorrectionGeneratedData
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    float sampleRate = 60.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 sampleCount = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    TArray<FFaceCorrectionGeneratedCurve> curves;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    FString generationKey;

    bool isValid() const;
    float getDurationSeconds() const;
    const FFaceCorrectionGeneratedCurve* findCurve(FName sourceCurve) const;
};

USTRUCT(BlueprintType)
struct FACECORRECTION_API FFaceCorrectionBlock
{
    GENERATED_BODY()

    FFaceCorrectionBlock();

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    FGuid correctionId;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    EFaceCorrectionType correctionType = EFaceCorrectionType::Mouthing;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FString displayText;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FString spokenText;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    TSoftObjectPtr<UFaceCorrectionProfile> profile;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 blendInStartFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 contentStartFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 contentEndFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    int32 blendOutEndFrame = INDEX_NONE;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float strength = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mouth Correction")
    FFaceCorrectionGeneratedData generatedData;

    bool isValid() const;
    double evaluateEnvelope(double frame) const;
    void shiftBy(int32 frameDelta, int32 lastFrame);
    FString getEffectiveSpokenText() const;
};
