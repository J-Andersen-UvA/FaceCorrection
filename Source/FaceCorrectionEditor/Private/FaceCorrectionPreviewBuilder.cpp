#include "FaceCorrectionPreviewBuilder.h"

#include "AnimPose.h"
#include "Animation/AnimCurveTypes.h"
#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "FaceCorrectionConfig.h"
#include "FaceCorrectionRuleSet.h"
#include "FaceCorrectionTypes.h"

namespace
{
using FPoseValues = TMap<FName, float>;

struct FVisemePose
{
    FPoseValues curves;
    FTransform jaw = FTransform::Identity;
};

struct FVisemeBlend
{
    int32 previousPose = INDEX_NONE;
    int32 nextPose = INDEX_NONE;
    float alpha = 0.0f;

    bool isValid() const
    {
        return previousPose != INDEX_NONE;
    }
};

FAnimPoseEvaluationOptions makeEvaluationOptions()
{
    FAnimPoseEvaluationOptions options;
    options.EvaluationType = EAnimDataEvalType::Raw;
    options.bShouldRetarget = true;
    options.bEvaluateCurves = false;
    return options;
}

float originalValue(const FFloatCurve* curve, const double time)
{
    return curve != nullptr ? curve->Evaluate(static_cast<float>(time)) : 0.0f;
}

bool matchesRuleCondition(
    const FFaceCorrectionRuleCondition& condition,
    const FFaceCorrectionWordBlock& word,
    const int32 index)
{
    const FFaceCorrectionVisemeBlock& block = word.visemes[index];
    bool matches = false;
    switch (condition.conditionType)
    {
    case EFaceCorrectionRuleConditionType::CurrentPhoneme:
    case EFaceCorrectionRuleConditionType::PreviousPhoneme:
    case EFaceCorrectionRuleConditionType::NextPhoneme:
    {
        int32 phonemeIndex = index;
        if (condition.conditionType == EFaceCorrectionRuleConditionType::PreviousPhoneme)
        {
            --phonemeIndex;
        }
        else if (condition.conditionType == EFaceCorrectionRuleConditionType::NextPhoneme)
        {
            ++phonemeIndex;
        }
        if (word.visemes.IsValidIndex(phonemeIndex))
        {
            const FString phoneme = UFaceCorrectionConfig::normalizePhoneme(
                word.visemes[phonemeIndex].sourcePhoneme);
            matches = condition.matchValues.ContainsByPredicate([&phoneme](const FString& value)
            {
                return phoneme.Equals(value, ESearchCase::CaseSensitive);
            });
        }
        break;
    }
    case EFaceCorrectionRuleConditionType::WordPosition:
        matches = (index == 0 && condition.matchValues.Contains(TEXT("start"))) ||
            (index == word.visemes.Num() - 1 && condition.matchValues.Contains(TEXT("end")));
        break;
    case EFaceCorrectionRuleConditionType::CurrentViseme:
        matches = condition.matchValues.Contains(block.visemeId.ToString());
        break;
    case EFaceCorrectionRuleConditionType::Stress:
    {
        const FString phoneme = block.sourcePhoneme.TrimStartAndEnd();
        const bool primary = phoneme.StartsWith(TEXT("\u02C8")) || phoneme.StartsWith(TEXT("'"));
        const bool secondary = phoneme.StartsWith(TEXT("\u02CC"));
        matches = condition.matchValues.Contains(
            primary ? TEXT("primary") : secondary ? TEXT("secondary") : TEXT("unstressed"));
        break;
    }
    case EFaceCorrectionRuleConditionType::VowelLength:
    {
        const bool longVowel = UFaceCorrectionConfig::hasPhonemeLengthMarker(block.sourcePhoneme);
        matches = condition.matchValues.Contains(longVowel ? TEXT("long") : TEXT("short"));
        break;
    }
    default:
        return false;
    }
    return matches != condition.invert;
}

TArray<const FFaceCorrectionRuleDefinition*, TInlineAllocator<4>> matchingRules(
    const UFaceCorrectionRuleSet* ruleSet,
    const FFaceCorrectionWordBlock& word,
    const int32 index)
{
    TArray<const FFaceCorrectionRuleDefinition*, TInlineAllocator<4>> rules;
    if (ruleSet == nullptr)
    {
        return rules;
    }
    const FFaceCorrectionVisemeBlock& viseme = word.visemes[index];
    const auto addMatchingRule = [&](const FFaceCorrectionRuleDefinition& rule)
    {
        if (!rule.enabled || (rule.enabledByDefault &&
                (word.disabledDefaultRuleIds.Contains(rule.ruleId) ||
                    viseme.disabledDefaultRuleIds.Contains(rule.ruleId))) ||
            !FFaceCorrectionPreviewBuilder::ruleMatchesBlock(rule, word, index))
        {
            return;
        }
        rules.RemoveSingle(&rule);
        rules.Add(&rule);
    };
    for (const FFaceCorrectionRuleDefinition& rule : ruleSet->rules)
    {
        if (rule.enabledByDefault)
        {
            addMatchingRule(rule);
        }
    }
    for (const TArray<FGuid>* ruleIds : {&word.appliedRuleIds, &viseme.appliedRuleIds})
    {
        for (const FGuid& ruleId : *ruleIds)
        {
            const FFaceCorrectionRuleDefinition* rule = ruleSet->rules.FindByPredicate(
                [&ruleId](const FFaceCorrectionRuleDefinition& candidate)
                {
                    return candidate.ruleId == ruleId;
                });
            if (rule != nullptr)
            {
                addMatchingRule(*rule);
            }
        }
    }
    return rules;
}

const TSoftObjectPtr<UAnimSequence>& selectVisemeAnimation(
    const FFaceCorrectionVisemeDefinition& definition,
    const UFaceCorrectionRuleSet* ruleSet,
    const FFaceCorrectionWordBlock& word,
    const int32 index)
{
    const TSoftObjectPtr<UAnimSequence>* selected = &definition.animation;
    if (definition.alternativeAnimations.IsEmpty())
    {
        return *selected;
    }
    for (const FFaceCorrectionRuleDefinition* rule : matchingRules(ruleSet, word, index))
    {
        for (const FFaceCorrectionRuleAction& action : rule->actions)
        {
            if (action.actionType != EFaceCorrectionRuleActionType::AssignAnimationVariant ||
                action.animationVariant.IsNone())
            {
                continue;
            }
            const TSoftObjectPtr<UAnimSequence>* alternative =
                definition.alternativeAnimations.Find(action.animationVariant);
            if (alternative != nullptr && !alternative->IsNull())
            {
                selected = alternative;
            }
        }
    }
    return *selected;
}

int32 findVisiblePose(
    const TArray<int32>& poseIndices,
    int32 index,
    const int32 step)
{
    while (poseIndices.IsValidIndex(index))
    {
        if (poseIndices[index] != INDEX_NONE)
        {
            return poseIndices[index];
        }
        index += step;
    }
    return INDEX_NONE;
}

FVisemeBlend evaluateVisemeBlend(
    const FFaceCorrectionWordBlock& word,
    const TArray<int32>& poseIndices,
    const TArray<FFaceCorrectionTongueGesture>& tongueGestures,
    const double frame)
{
    for (const FFaceCorrectionTongueGesture& gesture : tongueGestures)
    {
        if (gesture.coversMouthFrame(frame))
        {
            return {poseIndices[gesture.previousVisemeIndex],
                poseIndices[gesture.nextVisemeIndex], gesture.evaluateMouthAlpha(frame)};
        }
    }
    for (int32 index = 0; index < word.transitions.Num(); ++index)
    {
        const FFaceCorrectionVisemeTransition& transition = word.transitions[index];
        if (frame >= transition.blendStartFrame && frame <= transition.blendEndFrame)
        {
            FVisemeBlend blend;
            blend.previousPose = findVisiblePose(poseIndices, index, -1);
            blend.nextPose = findVisiblePose(poseIndices, index + 1, 1);
            blend.alpha = transition.evaluateAlpha(frame);
            if (blend.previousPose == INDEX_NONE)
            {
                blend.previousPose = blend.nextPose;
            }
            if (blend.nextPose == INDEX_NONE)
            {
                blend.nextPose = blend.previousPose;
            }
            return blend;
        }
    }

    int32 blockIndex = 0;
    for (int32 index = 0; index < word.visemes.Num(); ++index)
    {
        if (frame >= word.visemes[index].startFrame)
        {
            blockIndex = index;
        }
    }
    FVisemeBlend blend;
    blend.previousPose = findVisiblePose(poseIndices, blockIndex, -1);
    if (blend.previousPose == INDEX_NONE)
    {
        blend.previousPose = findVisiblePose(poseIndices, blockIndex, 1);
    }
    blend.nextPose = blend.previousPose;
    return blend;
}

float evaluateCurveTarget(
    const FVisemeBlend& blend,
    const TArray<FVisemePose>& poses,
    const FName curveName)
{
    return FMath::Lerp(
        poses[blend.previousPose].curves.FindRef(curveName),
        poses[blend.nextPose].curves.FindRef(curveName),
        blend.alpha);
}

FTransform blendTransform(
    const FTransform& first,
    const FTransform& second,
    const float alpha)
{
    FTransform result;
    result.SetTranslation(FMath::Lerp(
        first.GetTranslation(),
        second.GetTranslation(),
        alpha));
    result.SetRotation(FQuat::Slerp(
        first.GetRotation(),
        second.GetRotation(),
        alpha).GetNormalized());
    result.SetScale3D(FMath::Lerp(
        first.GetScale3D(),
        second.GetScale3D(),
        alpha));
    return result;
}

FTransform evaluateJawTarget(
    const FVisemeBlend& blend,
    const TArray<FVisemePose>& poses)
{
    return blendTransform(
        poses[blend.previousPose].jaw,
        poses[blend.nextPose].jaw,
        blend.alpha);
}
}

bool FFaceCorrectionPreviewBuilder::ruleMatchesBlock(
    const FFaceCorrectionRuleDefinition& rule,
    const FFaceCorrectionWordBlock& word,
    const int32 visemeIndex)
{
    const auto matchesViseme = [&rule, &word](const int32 index)
    {
        return !rule.conditions.ContainsByPredicate([&word, index](const FFaceCorrectionRuleCondition& condition)
        {
            return !matchesRuleCondition(condition, word, index);
        });
    };
    if (visemeIndex != INDEX_NONE)
    {
        return word.visemes.IsValidIndex(visemeIndex) && matchesViseme(visemeIndex);
    }
    for (int32 index = 0; index < word.visemes.Num(); ++index)
    {
        if (matchesViseme(index))
        {
            return true;
        }
    }
    return false;
}

TArray<FText> FFaceCorrectionPreviewBuilder::describeMatchingRules(
    const UFaceCorrectionRuleSet* ruleSet,
    const FFaceCorrectionWordBlock& word)
{
    TArray<FText> descriptions;
    descriptions.Reserve(word.visemes.Num());
    for (int32 index = 0; index < word.visemes.Num(); ++index)
    {
        TArray<FText> names;
        for (const FFaceCorrectionRuleDefinition* rule : matchingRules(ruleSet, word, index))
        {
            names.Add(rule->displayName.IsEmpty()
                ? FText::FromString(TEXT("Unnamed rule")) : rule->displayName);
        }
        descriptions.Add(FText::Join(FText::FromString(TEXT("\n")), names));
    }
    return descriptions;
}

TArray<double> FFaceCorrectionPreviewBuilder::getDurationScales(
    const UFaceCorrectionRuleSet* ruleSet,
    const FFaceCorrectionWordBlock& word)
{
    TArray<double> scales;
    scales.Init(1.0, word.visemes.Num());
    for (int32 index = 0; index < scales.Num(); ++index)
    {
        for (const FFaceCorrectionRuleDefinition* rule : matchingRules(ruleSet, word, index))
        {
            for (const FFaceCorrectionRuleAction& action : rule->actions)
            {
                if (action.actionType == EFaceCorrectionRuleActionType::ScaleDuration &&
                    FMath::IsFinite(action.amount) && action.amount > 0.0f)
                {
                    const double scale = scales[index] * action.amount;
                    if (FMath::IsFinite(scale) && scale > 0.0)
                    {
                        scales[index] = scale;
                    }
                }
            }
        }
    }
    return scales;
}

int32 FFaceCorrectionPlosiveGesture::getReturnStartFrame() const
{
    const int32 availableFrames = settleFrame - releaseFrame;
    if (!quickRelease || availableFrames < 2)
    {
        return releaseFrame;
    }
    const int32 holdFrames = FMath::Clamp(availableFrames - 3, 0, 2);
    return releaseFrame + 1 + holdFrames;
}

float FFaceCorrectionPlosiveGesture::evaluateWeight(const double frame) const
{
    if (frame < pressureStartFrame || frame > settleFrame)
    {
        return 0.0f;
    }
    if (frame < releaseFrame)
    {
        return FMath::SmoothStep(static_cast<double>(pressureStartFrame),
            static_cast<double>(releaseFrame), frame);
    }
    const int32 returnStartFrame = getReturnStartFrame();
    if (frame <= returnStartFrame)
    {
        return 1.0f;
    }
    return 1.0f - FMath::SmoothStep(static_cast<double>(returnStartFrame),
        static_cast<double>(settleFrame), frame);
}

float FFaceCorrectionPlosiveGesture::applyToCurve(
    const FName curve, const double frame, const float baseValue) const
{
    const float weight = evaluateWeight(frame);
    if (weight <= 0.0f)
    {
        return baseValue;
    }
    const float* pressure = definition->plosivePressureTargets.Find(curve);
    const float* release = definition->plosiveReleaseTargets.Find(curve);
    if (pressure == nullptr && release == nullptr)
    {
        return baseValue;
    }
    const float handoff = FMath::Clamp(static_cast<float>(frame - releaseFrame), 0.0f, 1.0f);
    const float target = FMath::Lerp(pressure ? *pressure : baseValue, release ? *release : baseValue, handoff);
    return FMath::Lerp(baseValue, target, weight);
}

TArray<FFaceCorrectionPlosiveGesture> FFaceCorrectionPreviewBuilder::buildPlosiveGestures(
    const UFaceCorrectionConfig& config,
    const FFaceCorrectionWordBlock& word)
{
    TArray<FFaceCorrectionPlosiveGesture> gestures;
    TOptional<TArray<FFaceCorrectionTongueGesture>> tongueGestures;
    const UFaceCorrectionRuleSet* ruleSet = config.mouthingRuleSet.LoadSynchronous();
    if (ruleSet == nullptr)
    {
        return gestures;
    }
    for (int32 index = 0; index < word.visemes.Num(); ++index)
    {
        const FFaceCorrectionVisemeBlock& block = word.visemes[index];
        const FString phoneme = UFaceCorrectionConfig::normalizePhoneme(block.sourcePhoneme);
        const bool bilabialPlosive = phoneme == TEXT("b") || phoneme == TEXT("p");
        if (block.isNull(config.nullVisemeId) || (!bilabialPlosive && phoneme != TEXT("t") && phoneme != TEXT("d")))
        {
            continue;
        }
        const FFaceCorrectionVisemeDefinition* definition = config.findViseme(block.visemeId);
        if (definition == nullptr || !matchingRules(ruleSet, word, index).ContainsByPredicate(
            [](const FFaceCorrectionRuleDefinition* rule)
            {
                return rule->actions.ContainsByPredicate([](const FFaceCorrectionRuleAction& action)
                {
                    return action.actionType == EFaceCorrectionRuleActionType::AddArticulation &&
                        action.outputValues.Contains(TEXT("plosiveRelease"));
                });
            }))
        {
            continue;
        }
        FFaceCorrectionPlosiveGesture& gesture = gestures.AddDefaulted_GetRef();
        gesture.visemeIndex = index;
        gesture.definition = definition;
        gesture.drivesMouthBlend = bilabialPlosive;
        gesture.quickRelease = definition->plosiveReleaseCurve == EFaceCorrectionPlosiveReleaseCurve::QuickRelease ||
            (definition->plosiveReleaseCurve == EFaceCorrectionPlosiveReleaseCurve::Automatic && !bilabialPlosive);
        const FFaceCorrectionVisemeTransition* outgoing = word.transitions.IsValidIndex(index)
            ? &word.transitions[index] : nullptr;
        const FFaceCorrectionPlosiveTiming& timing = block.plosiveTiming;
        gesture.boundaryFrame = outgoing ? outgoing->boundaryFrame : block.endFrame + 1;
        const int32 latestRelease = bilabialPlosive
            ? FMath::Min(gesture.boundaryFrame, word.blendEndFrame) : word.blendEndFrame;
        const int32 blendPeakEnd = outgoing ? outgoing->blendStartFrame : word.endFrame;
        const int32 defaultRelease = bilabialPlosive ? gesture.boundaryFrame : blendPeakEnd;
        const int32 release = timing.releaseOffset == FFaceCorrectionPlosiveTiming::automaticOffset
            ? defaultRelease : gesture.boundaryFrame + timing.releaseOffset;
        gesture.releaseFrame = FMath::Clamp(release, block.startFrame, latestRelease);
        const int32 pressureStart = timing.pressureStartOffset == FFaceCorrectionPlosiveTiming::automaticOffset
            ? block.startFrame + (block.endFrame - block.startFrame) / 2
            : gesture.boundaryFrame + timing.pressureStartOffset;
        gesture.pressureStartFrame = FMath::Clamp(pressureStart, block.startFrame, gesture.releaseFrame);

        int32 settle = outgoing ? outgoing->blendEndFrame : word.blendEndFrame;
        if (timing.settleOffset != FFaceCorrectionPlosiveTiming::automaticOffset)
        {
            settle = gesture.boundaryFrame + timing.settleOffset;
        }
        else if (outgoing != nullptr)
        {
            if (!tongueGestures.IsSet())
            {
                tongueGestures.Emplace(buildTongueGestures(config, word));
            }
            for (const FFaceCorrectionTongueGesture& tongue : tongueGestures.GetValue())
            {
                if (tongue.previousVisemeIndex == index && tongue.visemeIndex > index)
                {
                    settle = FMath::Max(settle, tongue.mouthEndFrame);
                }
            }
        }
        gesture.settleFrame = FMath::Clamp(settle, gesture.releaseFrame, word.blendEndFrame);
    }
    return gestures;
}

void FFaceCorrectionPreviewBuilder::applyPlosiveBlendTiming(
    const TConstArrayView<FFaceCorrectionPlosiveGesture> gestures,
    FFaceCorrectionWordBlock& word)
{
    for (const FFaceCorrectionPlosiveGesture& gesture : gestures)
    {
        if (gesture.drivesMouthBlend && word.transitions.IsValidIndex(gesture.visemeIndex))
        {
            word.transitions[gesture.visemeIndex].blendStartFrame = gesture.releaseFrame;
        }
    }
}

bool FFaceCorrectionTongueGesture::coversMouthFrame(const double frame) const
{
    return frame >= mouthStartFrame && frame <= mouthEndFrame;
}

float FFaceCorrectionTongueGesture::evaluateMouthAlpha(const double frame) const
{
    if (mouthEndFrame <= mouthStartFrame)
    {
        return 0.0f;
    }
    return FMath::SmoothStep(
        static_cast<double>(mouthStartFrame), static_cast<double>(mouthEndFrame), frame);
}

float FFaceCorrectionTongueGesture::evaluateTongueWeight(const double frame) const
{
    if (frame < timing.liftFrame || frame > timing.releaseFrame)
    {
        return 0.0f;
    }
    if (frame < timing.peakFrame)
    {
        return FMath::SmoothStep(
            static_cast<double>(timing.liftFrame), static_cast<double>(timing.peakFrame), frame);
    }
    const int32 holdEndFrame = timing.getHoldEndFrame();
    if (frame <= holdEndFrame)
    {
        return 1.0f;
    }
    return 1.0f - FMath::SmoothStep(
        static_cast<double>(holdEndFrame), static_cast<double>(timing.releaseFrame), frame);
}

TArray<FFaceCorrectionTongueGesture> FFaceCorrectionPreviewBuilder::buildTongueGestures(
    const UFaceCorrectionConfig& config,
    const FFaceCorrectionWordBlock& word)
{
    TArray<FFaceCorrectionTongueGesture> gestures;
    const UFaceCorrectionRuleSet* ruleSet = config.mouthingRuleSet.LoadSynchronous();
    if (ruleSet == nullptr || word.transitions.Num() != FMath::Max(0, word.visemes.Num() - 1))
    {
        return gestures;
    }

    TArray<bool, TInlineAllocator<16>> proceduralL;
    proceduralL.Init(false, word.visemes.Num());
    for (int32 index = 0; index < word.visemes.Num(); ++index)
    {
        const FFaceCorrectionVisemeBlock& block = word.visemes[index];
        if (block.isNull(config.nullVisemeId) ||
            UFaceCorrectionConfig::normalizePhoneme(block.sourcePhoneme) != TEXT("l"))
        {
            continue;
        }
        for (const FFaceCorrectionRuleDefinition* rule : matchingRules(ruleSet, word, index))
        {
            if (rule->actions.ContainsByPredicate([](const FFaceCorrectionRuleAction& action)
                {
                    return action.actionType == EFaceCorrectionRuleActionType::AddProceduralMotion &&
                        action.outputValues.Contains(TEXT("tongueFromNeighbours"));
                }))
            {
                proceduralL[index] = true;
                break;
            }
        }
    }

    const auto findNeighbour = [&word, &config, &proceduralL](int32 index, const int32 step) -> int32
    {
        while (word.visemes.IsValidIndex(index))
        {
            if (!proceduralL[index] && !word.visemes[index].isNull(config.nullVisemeId))
            {
                return index;
            }
            index += step;
        }
        return INDEX_NONE;
    };

    for (int32 index = 0; index < word.visemes.Num(); ++index)
    {
        if (!proceduralL[index])
        {
            continue;
        }
        const FFaceCorrectionVisemeBlock& block = word.visemes[index];
        const int32 previous = findNeighbour(index - 1, -1);
        const int32 next = findNeighbour(index + 1, 1);
        FFaceCorrectionTongueGesture gesture;
        gesture.visemeIndex = index;
        gesture.previousVisemeIndex = previous != INDEX_NONE ? previous : next;
        gesture.nextVisemeIndex = next != INDEX_NONE ? next : previous;
        if (gesture.previousVisemeIndex == INDEX_NONE)
        {
            gesture.previousVisemeIndex = index;
            gesture.nextVisemeIndex = index;
        }
        gesture.mouthStartFrame = previous != INDEX_NONE
            ? word.transitions[previous].blendStartFrame : word.blendStartFrame;
        gesture.mouthEndFrame = next != INDEX_NONE
            ? word.transitions[next - 1].blendEndFrame : word.blendEndFrame;

        gesture.timing = block.lTongueTiming;
        if (gesture.timing.liftFrame == INDEX_NONE)
        {
            gesture.timing.liftFrame = block.startFrame;
            gesture.timing.peakFrame = block.startFrame + (block.endFrame - block.startFrame) / 2;
            gesture.timing.releaseFrame = word.endFrame;
            if (next != INDEX_NONE)
            {
                const FFaceCorrectionVisemeBlock& nextBlock = word.visemes[next];
                gesture.timing.releaseFrame =
                    nextBlock.startFrame + (nextBlock.endFrame - nextBlock.startFrame) / 2;
            }
        }
        gesture.timing.liftFrame = FMath::Clamp(
            gesture.timing.liftFrame, word.blendStartFrame, word.blendEndFrame);
        gesture.timing.releaseFrame = FMath::Clamp(
            gesture.timing.releaseFrame, gesture.timing.liftFrame, word.blendEndFrame);
        gesture.timing.peakFrame = FMath::Clamp(
            gesture.timing.peakFrame, gesture.timing.liftFrame, gesture.timing.releaseFrame);
        if (gesture.timing.holdEndFrame != INDEX_NONE)
        {
            gesture.timing.holdEndFrame = FMath::Clamp(gesture.timing.holdEndFrame,
                gesture.timing.peakFrame, FMath::Max(gesture.timing.peakFrame, gesture.timing.releaseFrame - 1));
        }

        const FFaceCorrectionVisemeDefinition* previousPose =
            config.findViseme(word.visemes[gesture.previousVisemeIndex].visemeId);
        const FFaceCorrectionVisemeDefinition* nextPose =
            config.findViseme(word.visemes[gesture.nextVisemeIndex].visemeId);
        const FFaceCorrectionVisemeDefinition* fallback = config.findViseme(block.visemeId);
        const float alpha = gesture.evaluateMouthAlpha(gesture.timing.peakFrame);
        for (const FName channel : config.applyToBlendshapes)
        {
            const float* before = previousPose ? previousPose->lTongueTargets.Find(channel) : nullptr;
            const float* after = nextPose ? nextPose->lTongueTargets.Find(channel) : nullptr;
            const float* defaultTarget = fallback ? fallback->lTongueTargets.Find(channel) : nullptr;
            const float* target = before ? before : after ? after : defaultTarget;
            if (!channel.IsNone() && target)
            {
                gesture.targets.Add(channel, before && after ? FMath::Lerp(*before, *after, alpha) : *target);
            }
        }
        if (!gesture.targets.IsEmpty())
        {
            gestures.Add(MoveTemp(gesture));
        }
    }
    return gestures;
}

UAnimSequence* FFaceCorrectionPreviewBuilder::apply(
    UAnimSequence& source,
    const UFaceCorrectionConfig& config,
    const TArray<FFaceCorrectionWordBlock>& words,
    FString& errorMessage)
{
    if (words.IsEmpty())
    {
        return &source;
    }

    TArray<FName> curveNames;
    for (const FName curveName : config.applyToBlendshapes)
    {
        if (!curveName.IsNone())
        {
            curveNames.AddUnique(curveName);
        }
    }
    const bool applyJaw = !config.jawBone.IsNone();
    if (curveNames.IsEmpty() && !applyJaw)
    {
        errorMessage = TEXT("Add at least one blendshape or a jaw bone to the Mouth Correction config.");
        return nullptr;
    }

    const UFaceCorrectionRuleSet* ruleSet = config.mouthingRuleSet.LoadSynchronous();
    TArray<FVisemePose> poses;
    TMap<FSoftObjectPath, int32> poseByAnimation;
    TArray<TArray<int32>> wordPoseIndices;
    TArray<TArray<FFaceCorrectionTongueGesture>> wordTongueGestures;
    TArray<TArray<FFaceCorrectionPlosiveGesture>> wordPlosiveGestures;
    TArray<FFaceCorrectionWordBlock> mouthWords = words;
    wordPoseIndices.Reserve(words.Num());
    for (FFaceCorrectionWordBlock& word : mouthWords)
    {
        const auto& plosives = wordPlosiveGestures.Add_GetRef(buildPlosiveGestures(config, word));
        applyPlosiveBlendTiming(plosives, word);
        wordTongueGestures.Add(buildTongueGestures(config, word));
        TArray<int32>& poseIndices = wordPoseIndices.AddDefaulted_GetRef();
        poseIndices.Reserve(word.visemes.Num());
        for (int32 index = 0; index < word.visemes.Num(); ++index)
        {
            const FFaceCorrectionVisemeBlock& block = word.visemes[index];
            if (block.isNull(config.nullVisemeId))
            {
                poseIndices.Add(INDEX_NONE);
                continue;
            }
            const FFaceCorrectionVisemeDefinition* definition =
                config.findViseme(block.visemeId);
            if (definition == nullptr)
            {
                errorMessage = FString::Printf(
                    TEXT("Viseme %s is missing from the Mouth Correction config."),
                    *block.visemeId.ToString());
                return nullptr;
            }
            const TSoftObjectPtr<UAnimSequence>& animationRef =
                selectVisemeAnimation(*definition, ruleSet, word, index);
            const FSoftObjectPath animationPath = animationRef.ToSoftObjectPath();
            if (const int32* existingPose = poseByAnimation.Find(animationPath))
            {
                poseIndices.Add(*existingPose);
                continue;
            }
            UAnimSequence* animation = animationRef.LoadSynchronous();
            if (animation == nullptr || animation->GetDataModel() == nullptr)
            {
                errorMessage = FString::Printf(
                    TEXT("Viseme %s does not resolve to an Animation Sequence (%s)."),
                    *block.visemeId.ToString(),
                    *animationPath.ToString());
                return nullptr;
            }

            const int32 poseIndex = poses.AddDefaulted();
            poseByAnimation.Add(animationPath, poseIndex);
            poseIndices.Add(poseIndex);
            FVisemePose& visemePose = poses[poseIndex];
            for (const FName curveName : curveNames)
            {
                const FAnimationCurveIdentifier curveId(
                    curveName,
                    ERawCurveTrackTypes::RCT_Float);
                const FFloatCurve* curve = animation->GetDataModel()->FindFloatCurve(curveId);
                visemePose.curves.Add(curveName, curve != nullptr ? curve->Evaluate(0.0f) : 0.0f);
            }

            if (applyJaw)
            {
                const USkeleton* skeleton = animation->GetSkeleton();
                if (skeleton == nullptr ||
                    skeleton->GetReferenceSkeleton().FindBoneIndex(config.jawBone) == INDEX_NONE)
                {
                    errorMessage = FString::Printf(
                        TEXT("Viseme %s does not contain jaw bone %s."),
                        *block.visemeId.ToString(),
                        *config.jawBone.ToString());
                    return nullptr;
                }
                FAnimPose pose;
                UAnimPoseExtensions::GetAnimPoseAtTime(
                    animation,
                    0.0,
                    makeEvaluationOptions(),
                    pose);
                if (!UAnimPoseExtensions::IsValid(pose))
                {
                    errorMessage = FString::Printf(
                        TEXT("Could not evaluate jaw pose for viseme %s."),
                        *block.visemeId.ToString());
                    return nullptr;
                }
                visemePose.jaw = UAnimPoseExtensions::GetBonePose(
                    pose,
                    config.jawBone,
                    EAnimPoseSpaces::Local);
            }
        }
    }

    const IAnimationDataModel* sourceData = source.GetDataModel();
    const FFrameRate samplingRate = source.GetSamplingFrameRate();
    const int32 frameCount = source.GetNumberOfSampledKeys();
    if (sourceData == nullptr || !samplingRate.IsValid() || frameCount < 1)
    {
        errorMessage = TEXT("The source animation has no valid animation data or frame rate.");
        return nullptr;
    }
    const double frameRate = samplingRate.AsDecimal();

    UAnimSequence* output = DuplicateObject<UAnimSequence>(
        &source,
        GetTransientPackage(),
        MakeUniqueObjectName(
            GetTransientPackage(),
            UAnimSequence::StaticClass(),
            TEXT("FaceCorrectionPreview")));
    if (output == nullptr)
    {
        errorMessage = TEXT("Unreal could not create the Mouth Correction preview animation.");
        return nullptr;
    }
    output->ClearFlags(RF_Public | RF_Standalone);
    output->SetFlags(RF_Transient);

    IAnimationDataController& controller = output->GetController();
    IAnimationDataController::FScopedBracket bracket(
        controller,
        FText::FromString(TEXT("Apply Mouth Correction preview")),
        false);
    for (const FName curveName : curveNames)
    {
        const FAnimationCurveIdentifier curveId(
            curveName,
            ERawCurveTrackTypes::RCT_Float);
        const FFloatCurve* original = sourceData->FindFloatCurve(curveId);
        TArray<FRichCurveKey> keys = original != nullptr
            ? original->FloatCurve.GetCopyOfKeys()
            : TArray<FRichCurveKey>();

        for (int32 wordIndex = 0; wordIndex < words.Num(); ++wordIndex)
        {
            const FFaceCorrectionWordBlock& word = mouthWords[wordIndex];
            if (word.visemes.IsEmpty())
            {
                continue;
            }
            const double startTime = word.blendStartFrame / frameRate;
            const double endTime = word.blendEndFrame / frameRate;
            keys.RemoveAll(
                [startTime, endTime](const FRichCurveKey& key)
                {
                    return key.Time >= startTime && key.Time <= endTime;
                });
            for (int32 frame = word.blendStartFrame; frame <= word.blendEndFrame; ++frame)
            {
                const FVisemeBlend blend = evaluateVisemeBlend(
                    word,
                    wordPoseIndices[wordIndex],
                    wordTongueGestures[wordIndex],
                    frame);
                if (!blend.isValid())
                {
                    continue;
                }
                const float sourceValue = originalValue(original, frame / frameRate);
                float targetValue = evaluateCurveTarget(
                    blend,
                    poses,
                    curveName);
                for (const FFaceCorrectionPlosiveGesture& gesture : wordPlosiveGestures[wordIndex])
                {
                    targetValue = gesture.applyToCurve(curveName, frame, targetValue);
                }
                float tongueWeight = 0.0f;
                float tongueTarget = targetValue;
                for (const FFaceCorrectionTongueGesture& gesture : wordTongueGestures[wordIndex])
                {
                    if (const float* target = gesture.targets.Find(curveName))
                    {
                        const float weight = gesture.evaluateTongueWeight(frame);
                        if (weight > tongueWeight)
                        {
                            tongueWeight = weight;
                            tongueTarget = *target;
                        }
                    }
                }
                targetValue = FMath::Lerp(targetValue, tongueTarget, tongueWeight);
                const float wordWeight = word.evaluateWeight(
                    frame, config.wordBlendInCurve, config.wordBlendOutCurve);
                FRichCurveKey key(
                    static_cast<float>(frame / frameRate),
                    FMath::Lerp(sourceValue, targetValue, wordWeight));
                key.InterpMode = RCIM_Linear;
                keys.Add(key);
            }
        }

        keys.Sort(
            [](const FRichCurveKey& left, const FRichCurveKey& right)
            {
                return left.Time < right.Time;
            });
        if ((original == nullptr && !controller.AddCurve(
                curveId,
                AACF_DefaultCurve,
                false)) ||
            !controller.SetCurveKeys(curveId, keys, false))
        {
            errorMessage = FString::Printf(
                TEXT("Could not write preview curve %s."),
                *curveName.ToString());
            return nullptr;
        }
    }

    if (applyJaw)
    {
        const USkeleton* skeleton = source.GetSkeleton();
        if (skeleton == nullptr ||
            skeleton->GetReferenceSkeleton().FindBoneIndex(config.jawBone) == INDEX_NONE)
        {
            errorMessage = FString::Printf(
                TEXT("The source animation does not contain jaw bone %s."),
                *config.jawBone.ToString());
            return nullptr;
        }

        TArray<double> sampleTimes;
        sampleTimes.Reserve(frameCount);
        for (int32 frame = 0; frame < frameCount; ++frame)
        {
            sampleTimes.Add(samplingRate.AsSeconds(frame));
        }
        TArray<FAnimPose> sourcePoses;
        UAnimPoseExtensions::GetAnimPoseAtTimeIntervals(
            &source,
            sampleTimes,
            makeEvaluationOptions(),
            sourcePoses);
        if (sourcePoses.Num() != frameCount || sourcePoses.ContainsByPredicate(
                [](const FAnimPose& pose)
                {
                    return !UAnimPoseExtensions::IsValid(pose);
                }))
        {
            errorMessage = TEXT("Unreal could not evaluate the source jaw animation.");
            return nullptr;
        }

        TArray<FVector> translations;
        TArray<FQuat> rotations;
        TArray<FVector> scales;
        translations.Reserve(frameCount);
        rotations.Reserve(frameCount);
        scales.Reserve(frameCount);
        for (const FAnimPose& pose : sourcePoses)
        {
            const FTransform transform = UAnimPoseExtensions::GetBonePose(
                pose,
                config.jawBone,
                EAnimPoseSpaces::Local);
            translations.Add(transform.GetTranslation());
            rotations.Add(transform.GetRotation());
            scales.Add(transform.GetScale3D());
        }
        for (int32 wordIndex = 0; wordIndex < words.Num(); ++wordIndex)
        {
            const FFaceCorrectionWordBlock& word = mouthWords[wordIndex];
            if (word.visemes.IsEmpty())
            {
                continue;
            }
            for (int32 frame = word.blendStartFrame; frame <= word.blendEndFrame; ++frame)
            {
                if (!translations.IsValidIndex(frame))
                {
                    continue;
                }
                const FTransform current(
                    rotations[frame],
                    translations[frame],
                    scales[frame]);
                const FVisemeBlend blend = evaluateVisemeBlend(
                    word,
                    wordPoseIndices[wordIndex],
                    wordTongueGestures[wordIndex],
                    frame);
                if (!blend.isValid())
                {
                    continue;
                }
                const FTransform blended = blendTransform(
                    current,
                    evaluateJawTarget(blend, poses),
                    word.evaluateWeight(frame, config.wordBlendInCurve, config.wordBlendOutCurve));
                translations[frame] = blended.GetTranslation();
                rotations[frame] = blended.GetRotation();
                scales[frame] = blended.GetScale3D();
            }
        }

        IAnimationDataModel* outputData = output->GetDataModel();
        if (!outputData->IsValidBoneTrackName(config.jawBone) &&
            !controller.AddBoneCurve(config.jawBone, false))
        {
            errorMessage = FString::Printf(
                TEXT("Could not add jaw track %s."),
                *config.jawBone.ToString());
            return nullptr;
        }
        if (!controller.SetBoneTrackKeys(
                config.jawBone,
                translations,
                rotations,
                scales,
                false))
        {
            errorMessage = FString::Printf(
                TEXT("Could not write jaw track %s."),
                *config.jawBone.ToString());
            return nullptr;
        }
    }

    output->PostEditChange();
    return output;
}
