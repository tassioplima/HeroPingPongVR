# Audio / UI / Settings / Haptics Audit

Scope: `AudioEngine.{cpp,h}`, `AdaptiveMusicSynth.h`, `VrUi.{cpp,h}`, `Settings.{cpp,h}`, `Haptics.{cpp,h}`, `BitmapFont.h`.
Branch: `feature/squad-game-review`. Lenses: game-audio engineer, game-feel/UX/accessibility, QA playtest.

Verification:
- Core suite (`g++ -std=c++17 -O2 -Wall -Wextra -Werror`): **26572 passed, 0 failed** before and after the changes. The baseline grew from the briefed 19974 because other agents changed files concurrently.
- NDK r29 `clang++ --target=aarch64-linux-android29 -std=c++17 -Wall -Wextra -Werror -fsyntax-only`: AudioEngine.cpp, VrUi.cpp, Settings.cpp, Haptics.cpp all pass.
- A scratch harness outside `tests/` checked the new VrUi behaviour: the 3-state off-hand cycle, the click-through capture flag, and automatic re-anchoring after turning around.

## Findings

| # | File:line (post-fix) | Severity | Finding | Status |
|---|---|---|---|---|
| A1 | AudioEngine.cpp:1040, 1153, 1160 | **High** | Audio could go permanently silent. Reopening was only tried from `EnqueueTrigger`, and only when `streamLost` was true. If `SetPaused(false)` tried to reopen and failed (device not ready right after headset wake), `stream` was left `nullptr` with `streamLost == false`, so no further retry ever happened. Also, with only music playing (idle menu), a disconnect was not recovered until a SFX fired. | **Fixed**: `TryRecoverStream()` retries on `streamLost` OR `stream == nullptr`. It now also runs from `UpdateMusicContext()`, which is called every frame. |
| A2 | AudioEngine.cpp:1055 | Medium | A fixed 250 ms reopen retry runs on the render thread. `AAudioStreamBuilder_openStream` blocks for tens of ms, so with no device available it caused judder in the HMD 4 times per second. | **Fixed**: exponential backoff 250 ms -> 4 s. It resets on success and on resume. |
| A3 | AudioEngine.cpp:948 | Medium | `ErrorCallback` ignored every error except `AAUDIO_ERROR_DISCONNECTED`. AAudio calls the error callback only when the stream is unusable (INTERNAL, TIMEOUT, ...), so those errors left the stream dead. | **Fixed**: any error sets `streamLost`. |
| A4 | AudioEngine.cpp:1112 | Medium | On resume, `requestStart` failures other than `DISCONNECTED` (for example `AAUDIO_ERROR_INVALID_STATE` after sleep) were ignored, which left the stream silent. | **Fixed**: any non-OK start reopens the stream. |
| A5 | main.cpp:294/43-51 (not owned) | Medium (VRC) | Audio pauses only on `APP_CMD_PAUSE`. When the Quest Universal Menu has focus (`sessionFocused == false`), music and SFX keep playing. Meta's VRC expects audio to pause or mute when focus is lost. | Open. Suggest `audio.SetPaused(!appState.resumed \|\| !frameInput.sessionFocused)` on focus change. |
| A6 | main.cpp:122-127 (not owned) | Low | If `AudioEngine::Initialize()` fails at boot, the app never retries, so the whole session has no audio. | Open. Retry Initialize on RESUME, or keep Impl alive and let `TryRecoverStream` handle it. This needs pause forwarding in main first. |
| A7 | AudioEngine.cpp:811-824 | Low | Voice stealing hard-resets the oldest voice, so with 16 voices busy a click is possible. Unlikely in practice because voices last 32-1250 ms. | Open. Suggested fix: a 64-sample fade on the stolen voice, or steal the voice with the lowest remaining envelope. |
| A8 | AdaptiveMusicSynth.h:892, 903, 918 | Low | Bass and pluck retriggers reset the attack envelope to 0 while the previous note is still about 25-45% loud, so output steps to 0 (micro-click). Arp jumps its envelope to 1 with no attack. These partly read as pluck transients. | Open (sound design call). Suggested fix: start the attack from the current level. |
| A9 | AudioEngine.cpp DataCallback | OK | Real-time safety is fine: no locks, allocation, logging or exceptions. The SPSC queue uses acquire/release correctly. Mix parameters are lock-free atomics, and the context is one 64-bit atomic. There is a tanh soft limiter, `SafeFinite` on output, and denormal flushes in the synth. SVF is TPT (unconditionally stable). Constant-power panning, a 64-sample tail fade, attack ramps on every partial, and the sample rate read back from the stream. | — |
| A10 | AudioEngine.cpp DataCallback | Info | Per-sample `std::tanh`/`exp`/`pow` in HeroSparkFire/SpinWhir voices plus the master tanh limiter. CPU use is acceptable on XR2 but should be profiled if the audio thread underruns. | Open (perf watch). |
| U1 | VrUi.h `CapturedInputThisFrame()`; VrUi.cpp:593 | **High (game feel)** | Click-through: clicking RESUME PLAY or REPLAY with the trigger closes the menu in that frame. `main.cpp` computes `uiBlocksGameplay` *after* `UpdateAndBuild`, so `GameLogic` receives the same `triggerJustPressed` and fires a serve toss or **activates Hero Time** (GameLogic.cpp:1390/1454/1553). | **Partially fixed**: `VrUi::CapturedInputThisFrame()` added (true on any frame the menu was open). **main.cpp:294 must use** `vrUi.IsMenuOpen() \|\| vrUi.CapturedInputThisFrame()` (owner: main.cpp). |
| U2 | VrUi.cpp:1244 | **High (accessibility regression)** | Commit 457e79b replaced the *ONE CONTROLLER* cell with *2-PADDLE*. `oneControllerMode` (one-handed play, still used by GameLogic) became unreachable from the UI. | **Fixed**: the cell now cycles `OFFHAND: BALL -> OFFHAND: PADDLE -> ONE CONTROLLER`. The layout is unchanged. |
| U3 | VrUi.cpp:480, 583 | Medium (soft-lock) | The menu is anchored once, when it opens. After a Quest system recenter, walking away, or turning around, the open menu (which blocks gameplay) can end up behind the player or far away. The player sees no panel and has to know to press B twice. | **Fixed**: the menu re-anchors when `recenterRequested` is set, when the panel is more than 3 m away, or when it has been behind the HMD for 1.5 s. |
| U4 | VrUi.cpp:40 (+4 RESUME buttons) | Medium (readability) | White text on the green CTA (#10B981) has about 2.4:1 contrast, below WCAG AA 4.5:1. "RESUME PLAY" is the most important button. | **Fixed**: dark ink text, about 7.5:1. |
| U5 | VrUi.cpp:1283, 1495; scoreboard hints | Low | Menu text is 0.020-0.022 m tall at 1.35 m (≈0.85°). The scoreboard hint "A/X: REPLAY" is 0.025 m at about 3.5 m (≈0.4°, about 8 px on Quest 2). Both are below the ~1° minimum Meta recommends for body text. | Open. Suggest a text-scale setting, or ≥0.030 m for the scoreboard hints. |
| U6 | VrUi.cpp hit-test | OK | The ray-plane test rejects back-facing and parallel rays (`denom < -1e-4`) and bounds t to (0.02, 4). Rect arrays are bounded at 24 (the worst tab uses 20). Text is clamped to a 64-char buffer. NaN poses fail comparisons safely. Hover feedback fires only when the hovered widget changes, so it never spams. | — |
| S1 | Settings.cpp:412-428 | Low | The atomic write (tmp, fflush, fclose, rename) has no `fsync` before `rename`. After a power loss, f2fs/ext4 can leave a 0-byte config, losing settings and career records. Not fixed on purpose: Save runs synchronously on the render thread (including mid-rally career-record saves in main.cpp:326), and fsync on flash can stall 5-50 ms. | Open. Move Save to a worker thread, then add `fsync(fileno(f))`. Also debounce record saves. |
| S2 | Settings.cpp:76-99, 326 | Info | `strtof`/`fprintf("%f")` depend on locale. Bionic's LC_NUMERIC is always "C", so this is safe on Quest. | — |
| S3 | Settings.cpp | Info | There is no explicit `configVersion` key; the version lives only in the header comment. Unknown keys are ignored and missing keys fall back to defaults, so forward and backward compatibility is fine today. | Open (nice to have): write `configVersion=1`. |
| S4 | Settings.cpp | OK | Robustness is fine: NaN/Inf are rejected, every float is clamped, enums are range-checked, overlong lines are drained, there is a 256-line cap, CRLF is trimmed, the path is joined under `internalDataPath`, and the tmp file is removed on failure. | — |
| H1 | Haptics.cpp | OK | Amplitude is clamped to [0.15, 1], duration to [15, 45] ms and frequency to [125, 320] Hz, all NaN-safe. Pulses are emitted only per event or per hover change. XrEngine applies them only while FOCUSED. | — |

## Accessibility checklist (Game Accessibility Guidelines, basic tier, VR-adapted)

| Guideline | Status | Notes |
|---|---|---|
| Controls can be remapped / alternative inputs | Partial | Handedness (`HAND: LEFT/RIGHT`) is supported, and hand tracking works without controllers. Buttons themselves cannot be remapped. |
| One-handed play | **Yes (restored)** | `ONE CONTROLLER` is reachable again in PADDLE/PHY (U2). |
| Seated / reduced-mobility play | Partial | Table height ranges 0.65-0.90 m, and there is RECENTER TABLE. There is no dedicated seated mode (for example, an auto-raised table or extended reach). |
| Adjustable difficulty / speed | Yes | Ball speed 50-120%, slow-mo modes up to INFINITE, opponent choice, machine interval. |
| Separate volume controls | Yes | Master, SFX and music, plus mute. Values are applied live through `UpdateMixSettings`. |
| Information not conveyed by colour alone | Partial | The serve badge uses text ("SRV"), and the power bars carry text and percentages. Opponent identity is shown by colour plus name. Ball and target colours have not been checked for colour-vision deficiency (owner: Renderer). |
| Colourblind-safe palette option | No | Needs a CoreTypes setting and Renderer work. Suggest a high-contrast ball/target preset (for example white ball + black outline, targets with shape cues). |
| Reduce flashes / VFX intensity | Partial | Speed lines, ball trail and outlines can be toggled. There is no global "reduce flashes" for Hero Time, fireball or glass-shatter VFX. Suggest a `reduceFlashes` setting in CoreTypes + Renderer. |
| Text legibility (size and contrast) | Partial | CTA contrast is fixed (U4). Text size is borderline (U5). |
| Haptics can be turned off | Yes | `HAPTICS: ON/OFF`. |
| Pause available at any time | Yes, with a caveat | Menu (B/Y/Menu) pauses gameplay. The audio focus-loss pause is still open (A5). |
| Menu cannot be lost / soft-locked | **Yes (fixed)** | Automatic re-anchoring (U3). |
| Subtitles / captions | N/A | No dialogue. Gameplay audio cues (heartbeat on match point, let) also have visual banners. |
| Settings persist | Yes | Saved atomically with tmp + rename. |
