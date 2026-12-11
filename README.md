# FaceCorrection

`FaceCorrection` is an Unreal Engine 5.7 plugin for non-destructive facial animation post-processing. Its first workflow is a human-in-the-loop Dutch word-mouthing timeline. Text is converted to phonemes, the user reviews the phoneme-to-viseme list, and editable viseme blocks are placed inside a movable and scalable word block.

## Current state

The repository currently provides the plugin foundation:

- A runtime module and editor module.
- `UFaceCorrectionProfile`, an Unreal Data Asset containing the curve allowlist and per-curve mapping settings.
- `FFaceCorrectionBlock`, a timeline correction with transition frames, text and generated curve samples.
- Project settings for machine-specific Audio2Face and text-to-speech configuration.
- Evaluation helpers for profile mapping and correction envelopes.
- `UFaceCorrectionConfig`, an Unreal Data Asset containing the Piper profile, phoneme mappings, viseme animations, colors and default timing.
- A soft HandposeTimeline extension that adds Mouth Correction settings and a shared timeline lane.
- Text entry, Piper phoneme conversion and a draggable phoneme/viseme review dialog.
- Editable parent word blocks, child viseme blocks and non-destructive avatar preview.

Viseme reconstruction refinements, baking and the future automatic NGT ruleset are tracked in [TODO.md](TODO.md).

## Repository layout

This repository is the plugin root. Link the entire directory into an Unreal project's `Plugins` directory:

```text
Reallusion/Plugins/FaceCorrection -> this repository
```

Generated Unreal files, Audio2Face binaries and models are excluded from Git.

## Mouth correction profiles

Create a profile in Unreal through:

```text
Content Browser -> Add -> Miscellaneous -> Data Asset -> FaceCorrectionProfile
```

Each enabled curve rule is part of the allowlist. A rule maps one generated source curve to an avatar target curve and can apply a multiplier, offset, blend mode and clamp range. Curves not listed in the profile are never changed.

Profiles contain artistic and rig-specific settings. Machine-specific paths belong in:

```text
Project Settings -> Plugins -> Mouth Correction
```

## Mouth correction timeline config

Create the timeline config through:

```text
Content Browser -> Add -> Miscellaneous -> Data Asset -> FaceCorrectionConfig
```

Set its Piper voice profile. In the config Details panel, click `Populate Visemes from Folder`, choose the Content Browser folder containing the viseme animation sequences, and the plugin fills the viseme array recursively with distinct colors. Click `Populate Dutch Phoneme Mappings` to add the Dutch phoneme inventory and fill confident mappings from the available visemes. Unmatched phonemes remain empty so they can be assigned manually or set to `NULL`.

Create a Data Asset using `FaceCorrectionRuleSet` and assign it to `Mouthing Rule Set` in the Mouth Correction config. Keep a rule `Enabled` and tick `Enabled by Default` to evaluate it automatically against each viseme in the preview and bake. Right-click a word or viseme and open `Block Mouthing Rules` to turn a default rule off for that block. Turning it off on the word turns it off for all of its visemes. Use `Add Rule` for manual assignments. Default rules run in ruleset order, followed by rules manually assigned to the word and then the viseme.

Automatic evaluation supports duration scaling, animation variants, procedural L tongue motion, and plosive release. `Scale Duration` multiplies a viseme’s share of the word duration when laying out the word. To use a named alternative animation, add an `Assign Animation Variant` action and set `Animation Variant` to the key in `Alternative Animations`. See [the relaxed final n example](DUTCH_NGT_VISEME_RULES.md#rule-12-use-a-relaxed-pose-for-word-final-n).

For plosive timing, the design reference describes the closure, pressure buildup, and release of oral stops. [“Stop articulations”, *Principles of Phonetics*, Cambridge University Press](https://www.cambridge.org/core/books/abs/principles-of-phonetics/stop-articulations/C811DF5E419CF3807CD06980A37EF622)

Set **Plosive Pressure Targets** and **Plosive Release Targets** on `bp` for `/b/` and `/p/`, and on `tdn` for `/t/` and `/d/`. Include those channels in **Apply To Blendshapes**. Click an affected block to edit its three timing diamonds. [BP plosive release setup](DUTCH_NGT_VISEME_RULES.md#rule-7-bp-has-a-plosive-release)

Add the mouth curves that Mouth Correction is allowed to replace to `Apply To Blendshapes`. Curves outside this allowlist remain unchanged. Set `Jaw Bone` when the recorded viseme animations also contain the jaw pose. The jaw local transform is blended with the same timing as the blendshapes.

Under `Timeline`, set `Word Blend In Curve` and `Word Blend Out Curve` independently. The selected word’s influence graph updates as you change either curve. The preview and bake use the same fade weights for the blendshapes and jaw. Both settings default to `Cubic Ease In-Out`. Choose `SmoothStep` for a gentler S-curve at the same duration.

Rule 2 uses the average of the available `Apply To Blendshapes` curves on the source animation to suggest mouthing length. Set `Timeline → Mouthing Activity Threshold` in the config (default `0.05`). Frames below the threshold use the hand timeline's gap color. Frames at or above it keep the lane's regular color. Drag across the suggested range to set the word's duration. See [the mouthing rules](DUTCH_NGT_VISEME_RULES.md#rule-2-preserve-the-original-mouthing-duration-and-sequence).

Open HandposeTimeline, click `Mouth Correction`, choose the config in the settings menu, enable the timeline and click an empty part of the lane to insert a word. Drag the handle beside a review row to rearrange it. Selecting a word expands its influence graph. The first viseme curve shows the word blend-in, the last curve shows the word blend-out, and adjacent child visemes crossfade at their shared border. Drag a white timing triangle to move a shared border. Drag the two colored triangles beneath a crossfade to control its transition range. Right-click a transition handle to choose its interpolation type. The shared ruler above the scrollable lanes scrubs the preview animation and displays the trim range. Loading another animation clears the current Mouth Correction words. Select a word and press `Delete` to remove it.

## Limitations

Mouth Correction uses a shared set of visemes and timing rules across delivery styles. Whispering, screaming, muttering, mumbling, speaking while intoxicated, and singing may need manual adjustments to the pose, timing, and emphasis.

## Dependencies

HandposeTimeline and PiperTTS are optional plugin dependencies. The editor integration is compiled when those plugins are available. The deferred Audio2Face comparison path still requires separate redistribution review for NVIDIA, CUDA and TensorRT files.

## Build

The plugin targets the Reallusion Unreal Engine 5.7 project. Once linked into its `Plugins` directory, build the `ReallusionEditor` target normally.
