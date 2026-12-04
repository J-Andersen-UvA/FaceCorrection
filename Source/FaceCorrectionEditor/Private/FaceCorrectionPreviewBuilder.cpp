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

bool matchesVariantCondition(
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
        const bool longVowel = block.sourcePhoneme.EndsWith(TEXT("\u02D0")) ||
            block.sourcePhoneme.EndsWith(TEXT(":"));
        matches = condition.matchValues.Contains(longVowel ? TEXT("long") : TEXT("short"));
        break;
    }
    default:
        return false;
    }
    return matches != condition.invert;
}

const TSoftObjectPtr<UAnimSequence>& selectVisemeAnimation(
    const FFaceCorrectionVisemeDefinition& definition,
    const UFaceCorrectionRuleSet* ruleSet,
    const FFaceCorrectionWordBlock& word,
    const int32 index)
{
    const TSoftObjectPtr<UAnimSequence>* selected = &definition.animation;
    if (ruleSet == nullptr || definition.alternativeAnimations.IsEmpty())
    {
        return *selected;
    }
    for (const TArray<FGuid>* ruleIds : {&word.appliedRuleIds, &word.visemes[index].appliedRuleIds})
    {
        for (const FGuid& ruleId : *ruleIds)
        {
            const FFaceCorrectionRuleDefinition* rule = ruleSet->rules.FindByPredicate(
                [&ruleId](const FFaceCorrectionRuleDefinition& candidate)
                {
                    return candidate.ruleId == ruleId;
                });
            if (rule == nullptr || !rule->enabled || rule->conditions.ContainsByPredicate(
                    [&word, index](const FFaceCorrectionRuleCondition& condition)
                    {
                        return !matchesVariantCondition(condition, word, index);
                    }))
            {
                continue;
            }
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
    const double frame)
{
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
    wordPoseIndices.Reserve(words.Num());
    for (const FFaceCorrectionWordBlock& word : words)
    {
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
            const FFaceCorrectionWordBlock& word = words[wordIndex];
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
                    frame);
                if (!blend.isValid())
                {
                    continue;
                }
                const float sourceValue = originalValue(original, frame / frameRate);
                const float targetValue = evaluateCurveTarget(
                    blend,
                    poses,
                    curveName);
                FRichCurveKey key(
                    static_cast<float>(frame / frameRate),
                    FMath::Lerp(sourceValue, targetValue, word.evaluateWeight(frame)));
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
            const FFaceCorrectionWordBlock& word = words[wordIndex];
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
                    frame);
                if (!blend.isValid())
                {
                    continue;
                }
                const FTransform blended = blendTransform(
                    current,
                    evaluateJawTarget(blend, poses),
                    word.evaluateWeight(frame));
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
