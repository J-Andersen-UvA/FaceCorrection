#pragma once

#include "CoreMinimal.h"
#include "FaceCorrectionTypes.h"

class UAnimSequence;
class UFaceCorrectionConfig;
class UFaceCorrectionRuleSet;
struct FFaceCorrectionVisemeDefinition;
struct FFaceCorrectionRuleDefinition;

struct FFaceCorrectionPlosiveGesture
{
    int32 visemeIndex = INDEX_NONE;
    int32 boundaryFrame = 0;
    int32 pressureStartFrame = 0;
    int32 releaseFrame = 0;
    int32 settleFrame = 0;
    bool drivesMouthBlend = false;
    bool quickRelease = false;
    const FFaceCorrectionVisemeDefinition* definition = nullptr;

    int32 getReturnStartFrame() const;
    float evaluateWeight(double frame) const;
    float applyToCurve(FName curve, double frame, float baseValue) const;
};

struct FFaceCorrectionTongueGesture
{
    int32 visemeIndex = INDEX_NONE;
    int32 previousVisemeIndex = INDEX_NONE;
    int32 nextVisemeIndex = INDEX_NONE;
    int32 mouthStartFrame = 0;
    int32 mouthEndFrame = 0;
    FFaceCorrectionTongueTiming timing;
    TMap<FName, float> targets;

    bool coversMouthFrame(double frame) const;
    float evaluateMouthAlpha(double frame) const;
    float evaluateTongueWeight(double frame) const;
};

class FFaceCorrectionPreviewBuilder
{
public:
    static bool ruleMatchesBlock(
        const FFaceCorrectionRuleDefinition& rule,
        const FFaceCorrectionWordBlock& word,
        int32 visemeIndex);

    static TArray<FText> describeMatchingRules(
        const UFaceCorrectionRuleSet* ruleSet,
        const FFaceCorrectionWordBlock& word);

    static TArray<double> getDurationScales(
        const UFaceCorrectionRuleSet* ruleSet,
        const FFaceCorrectionWordBlock& word);

    static TArray<FFaceCorrectionPlosiveGesture> buildPlosiveGestures(
        const UFaceCorrectionConfig& config,
        const FFaceCorrectionWordBlock& word);

    static void applyPlosiveBlendTiming(
        TConstArrayView<FFaceCorrectionPlosiveGesture> gestures,
        FFaceCorrectionWordBlock& word);

    static TArray<FFaceCorrectionTongueGesture> buildTongueGestures(
        const UFaceCorrectionConfig& config,
        const FFaceCorrectionWordBlock& word);

    static UAnimSequence* apply(
        UAnimSequence& source,
        const UFaceCorrectionConfig& config,
        const TArray<FFaceCorrectionWordBlock>& words,
        FString& errorMessage);
};
