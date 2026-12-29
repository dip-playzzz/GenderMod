# GenderMod

A customizable, skin-matched body model with bounce physics for Minecraft Bedrock on Android,
built as a native mod for [LeviLauncher](https://github.com/LiteLDev/LeviLaunchroid).
It is client-side and visual only: it changes nothing about gameplay and sends nothing to servers.

The runtime (signature scanning, hooks, config, mod menu) comes from
[BedrockTools](https://github.com/QYCottage/BedrockTools) (MIT).

Targets Minecraft Bedrock **1.26.71**. Signatures are version-specific, so other versions will not load it.

## Settings

Everything shows up under **Gender Mod** in the LeviLauncher mod menu.

| Setting | Meaning |
|---|---|
| Show Self / Show Others | Draw on your character (third person only) / on other players (off by default) |
| Preset | Female, Male, Subtle or Custom |
| Use Skin Colors | Color the parts from the player's real skin |
| Skin Detail | Low (1 color), Medium (2x2) or High (4x4) pixels per face |
| Skin Color | Fallback color when skin sampling is off or fails |
| Opacity | 0.05 to 1 |
| Size Scale | Overall size, applies to every preset |
| Width / Height / Depth Scale, Spacing, Height Percent | Shape controls, **Custom preset only** |
| Physics (+ Spring, Damping, Bounce, Sway Strength) | Spring physics on or off, and how it moves |
| Diagnostics | Writes per-second render statistics to the log |
| Debug Bright / Primitive / Material | Rendering tests, see below |

## How the skin matching works

The mod reads the player's skin image and takes the 4x4 texel chest area on each side of the
front torso (including the jacket layer), so the parts show the skin's real pixels at low
resolution. It supports standard skins whose width is a multiple of 64. If the skin cannot be
read it falls back to **Skin Color**. True UV-textured models are not possible without a
model-level hook.

## Diagnostics

Startup is always logged. Each line goes to `gendermod.log` and to Android logcat (tag `GenderMod`).
The file is next to `config.json` in the mod's config folder, with `/sdcard/games/GenderMod/` as a
fallback. The previous session is kept as `gendermod.old.log`. The first lines tell you the full path.

A healthy start looks like this:

```
GenderMod v0.2.0 by dip-playzzz loading
process: 'org.levimc.launcher', launcher context: yes
signatures: N of 232 resolved in libminecraftpe.so
hook NormalTick (local player tick, REQUIRED): ok
hook ClientInstance update (REQUIRED): ok
install: menu registration finished, startup complete
Gender Mod enabled; world-render subscription: ok
```

| If the log shows | It means |
|---|---|
| No `gendermod.log` at all | The launcher never loaded the mod: check it is imported and enabled, then restart |
| `launcher context: NO` | The process name was not recognised, so the mod stays idle |
| `NOTHING matched` / `signatures NOT FOUND` | The game version is not supported by this build |
| `hook ... REQUIRED ... FAILED` | A required hook failed, so no menu appears |
| `menu: registering 'Gender Mod' ... FAILED` | The launcher refused the menu entry |
| `first draw` with no `first draw finished` after it | The game crashed while drawing |
| `skin sample ... FAILED` | Skin could not be read, so the fallback color is used |

Turn on **Diagnostics** in the menu to add a report and a statistics line every second:
frames, parts drawn, vertices, skipped frames and why, skin results and render cost.

The title-screen version label is also replaced with `GenderMod vX by Y`. If you see it,
the mod is loaded and hooked.

## Known limits

- Parts are shaded boxes, not a real model, and the body direction is estimated from the head direction.
- If nothing is visible, use the rendering tests below (no rebuild needed).

## If you can't see the parts

The log shows whether the mod is *submitting* geometry (`drawn=`, `parts=`, `verts=` in the
statistics lines). If those are non-zero but nothing is visible, try these in the mod menu, one at a time,
in third person:

1. **Debug Bright** on: solid bright magenta parts. If they appear, rendering works and the
   skin colors were simply too close to the clothing, so try Size Scale 2 or a different skin.
2. **Debug Primitive** = Quads (the other way the game accepts vertices).
3. **Debug Material** = Selection box (the material the hitbox outlines use).

Each change is logged, so the log shows which combination was active. Tell me which one works.

## Building

Requirements: Android NDK r28c, xmake, Python 3.

```sh
xmake f -y -p android -a arm64-v8a -m release --ndk=/path/to/android-ndk-r28c --ndk_sdkver=28 --ndk_stdcxx=c++_shared
xmake -r -y
```

This produces `libGenderMod.so` and `GenderMod.mcmod`. Pushing to `main` also builds it with
GitHub Actions: download the `GenderMod-mcmod` artifact from the Actions tab.

## Install

Import `GenderMod.mcmod` in LeviLauncher's mod manager, enable it, and **restart the game completely**.
Then open the mod menu and switch **Gender Mod** on.

Do not use this to violate Mojang or Microsoft's user agreements.
