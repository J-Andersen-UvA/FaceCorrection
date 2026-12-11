#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "FaceCorrectionTypes.h"
#include "FaceCorrectionConfig.generated.h"

class UAnimSequence;
class UFaceCorrectionRuleSet;

UENUM(BlueprintType)
enum class EFaceCorrectionPlosiveReleaseCurve : uint8
{
    Automatic,
    Smooth,
    QuickRelease
};

USTRUCT(BlueprintType)
struct FACECORRECTION_API FFaceCorrectionVisemeDefinition
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    FName visemeId;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    TSoftObjectPtr<UAnimSequence> animation;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    TMap<FName, TSoftObjectPtr<UAnimSequence>> alternativeAnimations;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction",
        meta = (DisplayName = "L Tongue Targets", ToolTip = "Tongue blendshape values at the peak of /l/ when the mouth is in this pose. Include these channels in Apply To Blendshapes."))
    TMap<FName, float> lTongueTargets;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction",
        meta = (ToolTip = "Blendshape targets for the buildup before a plosive releases. Include these channels in Apply To Blendshapes."))
    TMap<FName, float> plosivePressureTargets;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction",
        meta = (ToolTip = "Blendshape targets for the movement just after a plosive releases. Include these channels in Apply To Blendshapes."))
    TMap<FName, float> plosiveReleaseTargets;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction",
        meta = (ToolTip = "Automatic uses Quick Release for T and D and Smooth for B and P. Quick Release briefly holds the release target before easing out."))
    EFaceCorrectionPlosiveReleaseCurve plosiveReleaseCurve = EFaceCorrectionPlosiveReleaseCurve::Automatic;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction", meta = (ClampMin = "1"))
    int32 defaultDurationFrames = 4;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    FLinearColor color = FLinearColor(0.12f, 0.42f, 0.57f, 1.0f);
};

USTRUCT(BlueprintType)
struct FACECORRECTION_API FFaceCorrectionPhonemeMapping
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction")
    FString phoneme;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouth Correction", meta = (GetOptions = "getVisemeOptions"))
    FName visemeId;
};

UCLASS(BlueprintType)
class FACECORRECTION_API UFaceCorrectionConfig : public UDataAsset
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Mouthing Rules")
    TSoftObjectPtr<UFaceCorrectionRuleSet> mouthingRuleSet;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Phonemes", meta = (AllowedClasses = "/Script/PiperTTS.PiperVoiceProfile"))
    TSoftObjectPtr<UObject> phonemeProfile;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Visemes")
    FString visemeFolder;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Visemes")
    TArray<FFaceCorrectionVisemeDefinition> visemes;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Visemes")
    TArray<FFaceCorrectionPhonemeMapping> phonemeMappings;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Visemes")
    FName nullVisemeId = TEXT("NULL");

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Application")
    TArray<FName> applyToBlendshapes;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Application")
    FName jawBone;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Timeline",
        meta = (ClampMin = "0.0", ClampMax = "1.0", ToolTip = "Shade frames where the average of the configured blendshapes on the source animation is below this value."))
    float mouthingActivityThreshold = 0.05f;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Timeline", meta = (ClampMin = "1"))
    int32 fallbackVisemeDurationFrames = 4;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Timeline", meta = (ClampMin = "1"))
    int32 minimumWordDurationFrames = 8;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Timeline", meta = (ClampMin = "0"))
    int32 defaultBlendInFrames = 3;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Timeline", meta = (ClampMin = "0"))
    int32 defaultBlendOutFrames = 3;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Timeline",
        meta = (ToolTip = "How the correction fades in from the captured animation for every word using this config."))
    EFaceCorrectionWordBlendCurve wordBlendInCurve = EFaceCorrectionWordBlendCurve::CubicEaseInOut;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Timeline",
        meta = (ToolTip = "How the correction fades out to the captured animation for every word using this config."))
    EFaceCorrectionWordBlendCurve wordBlendOutCurve = EFaceCorrectionWordBlendCurve::CubicEaseInOut;

    UPROPERTY(BlueprintReadOnly, Category = "Timeline", meta = (DeprecatedProperty, DeprecationMessage = "Default viseme transitions now blend between viseme midpoints."))
    int32 defaultVisemeBlendFrames = 2;

    FName findVisemeId(const FString& phoneme) const;
    static FString normalizePhoneme(const FString& phoneme);
    static bool hasPhonemeLengthMarker(const FString& phoneme);
    const FFaceCorrectionVisemeDefinition* findViseme(FName visemeId) const;
    TArray<FName> getVisemeIds() const;

    UFUNCTION()
    TArray<FString> getVisemeOptions() const;
};
