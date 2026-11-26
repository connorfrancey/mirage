# Beta Faith

Faith as the Mirror's Edge beta had her:

- **Arms.** The beta's first-person `SK_UpperBody` replaces the game's arms. It shows the beta's skin and its
  "Asia Fixer" sleeves with the beta textures.
- **Voice and body sounds.** Every wave in the beta's `A_Character_Female_01` and `A_Character_Oral` that differs from
  the game's copy replaces it: 99 waves of strains, impacts, breaths and falls. The game's cues still decide when each
  one plays.
- **Animations.** All 304 sequences of the beta's `AS_C1P_Unarmed` are included. The 281 that the game also has replace
  the game's versions while the mod is enabled. The 23 that only the beta has are added as new sequences, among them
  `cough`, `MeleePunchFinish1` to `4` and the crouch-sit turns. Lua or the Animation Browser can play those by name.

## Building the content

The beta packages are EA's, so they are not in this repository. `make_content.py` builds `content/` from your own
copies, which git ignores. It needs the installed game, which shows what the beta changed, and UnrealLib's
`UnrealPackageExtractor`.

```powershell
uv run python mods/beta-faith/make_content.py --beta <folder> --extractor <path to UnrealPackageExtractor.exe>
```

`<folder>` defaults to `Desktop/beta_faith`. It must contain the packages in the game's layout:

```text
Animations/AS_C1P_Unarmed.upk
Audio/A_Character_Female_01.upk
Audio/A_Character_Oral.upk
Characters/CH_TKY_Crim_Fixer_1P.upk
```

Then install the mod as usual with `uv run mirage mod install mods/beta-faith`.

## Limits

- The 9 waves that only the beta has (`Barge_*`, `Heave_02`, `land_01`, `land_03`, `Pre_Barge`) are skipped because no
  cue in the game plays them.
- The beta's own arm materials are not carried over. The arms use the game's lit character material
  (`CH_Materials.M_Generic_Diff_Spec_Norm`) with the beta textures, so they lack the skin shader's subsurface tint.
- Sounds replace a package's waves when the package opens. If a package is already open when the mod is enabled, its
  waves change only after the game restarts.
- Beta sequences that have a different frame count from the game's keep the game's notifies at their original times.
  Footstep and sound timings can drift on those sequences.
