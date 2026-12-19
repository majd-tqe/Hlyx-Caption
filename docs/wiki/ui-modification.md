# UI Modification add-on

UI Modification is an **experimental, separately built** Windows x64 plugin
for a host built with the Plugins API. It is disabled unless explicitly listed
in the host's `resources/plugins.ini`. No plugin binary is included in the
source checkout or older releases.

## Current scope

- `HUDMessages` replaces supported ordinary `game_text` HUD text.
- `TutorialMessages` separately handles verified named tutorial/message titles,
  not parameterized network `game_text` messages.
- `WeaponNames` replaces eligible selected weapon names, not weapon icons,
  boxes or slot numbers. TextScan reveals complete shaping clusters only.
- Supported text is **one line**, effects 0/1, no native background box,
  and covered Arabic/Latin text and the limited punctuation ranges in the
  implementation. Other scripts, multiline messages, effect 2, native boxes,
  custom engine fonts, missing glyphs, icons and unsupported client profiles
  remain on the engine path.

The host shapes text using configured caption fonts. This plugin selects an em
size using the primary face's line metrics and centers the ink in the game's
reported line height; this is an approximation, not the reference
implementation's full primary/fallback calibration. Placement, overlap, effects
and fade appearance require live-game verification. No successful live-game
test is claimed.

Weapon names require the exact verified selected-name call path, complete UTF-8
capture and native conversion, font metrics and prepared resources. Truncated,
multiline, uncovered or unverified names stay native. If normalization changes
the source while TextScan is partial, the native path is retained rather than
guessing character positions. The plugin never suppresses unrelated surface
calls.

The add-on reuses the reference HUD/tutorial client discovery and rejection
checks. Unknown or ambiguous client layouts, unavailable rendering resources,
uncovered text or a failed preparation leave the engine renderer in control.
Like the underlying overlay, a resource can be invalidated after a replacement
is prepared; an intervening device reset or missed frame may briefly omit it
until the next engine update. The add-on refuses common pre-existing detour
entry patterns, but its hook registry is separate from other modules' and
cannot guarantee detection of every conflict. Do not combine incompatible
mods targeting the same game functions.

## Build and install

Build the core with the Plugins API, then build this independent project with
Visual Studio 2022 and the x64 C++ toolchain:

```powershell
msbuild addons/UI_Modification/UI_Modification.vcxproj `
  -p:Configuration=Release -p:Platform=x64
```

The default output is
`addons/UI_Modification/x64/Release/UI_Modification.dll`; the build does not
deploy it to the game.

With the game closed, place the resulting `UI_Modification.dll` and the source
`addons/UI_Modification/settings.ini` in
`game/bin/win64/addons/UI_Modification/`. Add this explicit opt-in to
`game/bin/win64/resources/plugins.ini`:

```ini
[Plugins]
UI_Modification=1
```

The host does not scan for plugins. Use only a trusted binary and dependencies:
native plugins run with the game's permissions and are not sandboxed. Restart
the game after installing or changing settings. To disable the add-on, change
the entry to `0` or remove it; remove the directory only after exiting the game.
There is no hot unload.

## Settings

The add-on reads its own `addons/UI_Modification/settings.ini` once at startup:

```ini
[UIModification]
Enabled=1
HUDMessages=1
WeaponNames=1
TutorialMessages=1
```

`Enabled=0` disables all three features; each switch can also be set
independently to `0`. If the file or a key is missing, its feature defaults
off. A host without the optional viewport-query export leaves weapon names
native. Diagnostic messages are sent to Windows debugger output. If a
compatible client is not present when the plugin starts, it leaves native text
in place and does not retry discovery until the next launch.
