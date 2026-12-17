# XR / Render / Comfort Audit (Quest 2)

Scope: `XrEngine.*`, `Renderer.*`, `Shaders.h`, `MeshBuilder.*`, `main.cpp`, `CMakeLists.txt`.
Branch: `feature/squad-game-review`. Static review only. Every changed file passed an NDK clang++
`-fsyntax-only -Wall -Wextra` check (aarch64-linux-android29, OpenXR 1.1.65 prefab headers).
All 33 GLSL stages also compile with NDK `glslc --target-env=opengl` (2-pass variants; glslang
does not support the multiview extension).

## Findings

| # | Location | Severity | Issue | Status |
|---|----------|----------|-------|--------|
| 1 | main.cpp:243 (was `break` after `ANativeActivity_finish`) and init-failure `return`s (123/132) | **Critical** (ANR/hang on exit) | `android_main` returned before `APP_CMD_DESTROY`. The glue's `onPause`/`onStop` then block forever in `android_app_set_activity_state`, so the UI thread hangs and Android raises an ANR on every XR-initiated exit (EXITING / LOSS_PENDING / instance loss) and on init failure. | Fixed: `FinishAndDrainUntilDestroy()` shuts down the subsystems, finishes the activity and keeps pumping the looper until destroy. |
| 2 | main.cpp:204 | High (battery/thermal) | Poll timeout was 0 ms while RESUMED even with no running session (IDLE after STOPPING, or before READY). Nothing throttled the loop (no `xrWaitFrame`), so it busy-spun a CPU core. | Fixed: block for 100 ms whenever the session is not running. |
| 3 | main.cpp:234 | High (VRC Functional: pause on system menu) | Audio was paused only on `APP_CMD_PAUSE`. Music and SFX kept playing under the Universal Menu or Guardian, or when the session lost focus. | Fixed: audio pauses unless the app is RESUMED, the session is running and the session is FOCUSED. RESUME no longer un-pauses audio directly. |
| 4 | main.cpp:383 | Medium (frame hitch) | `SettingsStore::Save` (fopen + fprintf + rename) ran on the render thread on every career record, which can mean every hit during a record rally. | Fixed: the save is debounced. It is written between points (after at least 5 s), forced after 30 s, and always flushed on pause and on exit. |
| 5 | XrEngine.cpp:1591 | Medium | `xrLocateViews` `viewStateFlags` were not checked. When tracking was lost the frame was rendered with invalid or identity eye poses. | Fixed: frames without a valid orientation submit 0 layers (Wait/Begin/End pairing is kept). |
| 6 | Renderer.cpp:715 | Medium (black screen in the fallback path) | If the multiview shaders failed to compile while the swapchain was a 2-layer array, the 2-pass fallback attached a `TEXTURE_2D_ARRAY` with `glFramebufferTexture2D`. The FBO was incomplete, so nothing rendered. | Fixed: the fallback attaches per-eye layers with `glFramebufferTextureLayer`. |
| 7 | Renderer.cpp:1560 | Low-Med (TBDR ghosting/stall) | The UI-line instance VBO was overwritten mid-frame by the trajectory preview after a draw had already consumed it, which cost two uploads and two draws. | Fixed: one upload and one instanced draw, with the same shader, state and order (visuals unchanged). |
| 8 | Renderer.cpp:461 | Low (latent corruption) | 16-bit indices had no vertex-count guard. Largest mesh now: dojo 8,776 vertices, opponent 1,822, so no current overflow. | Guard plus error log added. |
| 9 | Renderer.cpp / MeshBuilder.cpp / Shaders.h:356 | UX (reported "blue lines around character") | The additive aura shell and the cyan rim/accent on the opponent body looked like a collision debug overlay. Faces, glasses, hair and chest emblem were also present. | Fixed: opponents are faceless SUPERHOT mannequins (new `matType 8`) with one solid colour each (Smile #2F8FD8, Peco #F07D1A, Dragon #C8102E, Kong #10B981) in all presets. Aura, eyes and chest are no longer drawn or uploaded. The dark ink outline is kept. No debug hitbox or collider drawing exists. |
| 10 | XrEngine.cpp:1196 | Low | LOSS_PENDING leads to exit (no session re-create). This is acceptable for Quest. | Open (by design) |
| 11 | XrEngine.cpp (no `xrRequestExitSession`) | Low | There is no in-app Quit, so the app never initiates exit. If a Quit button is added, it must call `xrRequestExitSession` and wait for EXITING. | Open |
| 12 | Shaders.h:1029 (`kSpeedlinesFrag`) | Comfort (medium) | Head-locked peripheral speedlines scroll radially, which is a vection source. Central dead zone r<0.62, alpha <=0.30, user toggle, off in TournamentClean. | Open: recommend default OFF or a static (non-scrolling) pattern. Needs user comfort test. |
| 13 | Renderer.cpp `RenderFrame` timeSec | Low | Float seconds since start lose precision after hours. High-frequency `sin(t*48)` VFX may jitter in very long sessions. | Open |
| 14 | Renderer.cpp clear and shaders | Low | Shaders linearise sRGB by hand and rely on an `GL_SRGB8_ALPHA8` swapchain. If the runtime ever falls back to `GL_RGBA8`, gamma is wrong (too dark). | Open (Quest always offers sRGB) |
| 15 | Renderer.cpp `PushObjectUbo` | Low (CPU) | About 60-90 `glBufferSubData` calls per frame, doubled in 2-pass mode. Fine on XR2, but could be batched into one mapped upload. | Open (optimisation) |
| 16 | Transparent pass | Low | Transparent objects are not depth-sorted. They are mostly additive, so artefacts are minor. | Open |

### Verified OK
- **Frame loop:** `xrWaitFrame` / `xrBeginFrame` / `xrEndFrame` are paired on every path; `EndFrame` always follows a successful `BeginFrame`.
- **Swapchain images:** acquire/wait/release are paired, including the error cleanup paths.
- **Pose timing and validity:** `predictedDisplayTime` is used for all locates, and validity flags are checked for the HMD, grip, aim and hand joints.
- **Input and haptics:** `xrSyncActions` runs only while FOCUSED, and haptics are skipped when not focused.
- **Extensions:** checked before `xrGetInstanceProcAddr`.
- **Refresh rate:** snapped to the enumerated supported rates.
- **Session lifecycle:** handled on READY, STOPPING, EXITING and LOSS_PENDING, plus `REFERENCE_SPACE_CHANGE_PENDING`, which triggers a recenter.
- **GL resources:** freed in `Shutdown`.
- **FBOs:** completeness is logged, and the FBO cache is invalidated per swapchain generation.
- **Shaders:** compile and link errors are logged.
- **Framebuffer invalidation:** `glInvalidateFramebuffer(depth)` is called per pass.
- **Precision:** fragment precision qualifiers are present.
- **Depth range:** depth is 24-bit with near 0.05 and far 100.
- **Replay comfort:** the 3D replay never moves the camera or the world. Views always come from `xrLocateViews`, and the replay only animates the ghost paddle, ball and trail in world space.
- **Flashes:** no full-screen flashes or strobes. Pulses are at or below 1.3 Hz and small-area.

## Estimated frame-time risks (Quest 2, 90 Hz budget 11.1 ms)
- **GPU (main risk):** the toon fragment shader is ALU-heavy (procedural floor, walls, hatching). The dojo floor and walls cover most pixels, and MSAA 4x plus FFR HighTop help. Expect 6-9 ms GPU at a 1.0 scale. At 120 Hz the budget is likely exceeded.
- **CPU render:** about 70 draws in multiview and about 140 in 2-pass, with small uploads. Expect under 1.5 ms.
- **Hitches removed:** settings file I/O during play (#4) and redundant mid-frame VBO re-uploads (#7).
- **Swapchain recreate on resolution change:** `glFinish` plus the swapchain rebuild costs one dropped frame. This only happens from the menu, which is acceptable.

## Quest VRC readiness checklist

| VRC area | Status |
|----------|--------|
| App exits cleanly with no ANR (Functional) | Fixed (#1). Verify on device. |
| Pause and mute when the Universal Menu or focus is lost (Functional/Input) | Fixed (#3). Gameplay is blocked while not focused. |
| No rendering with invalid tracking poses | Fixed (#5) |
| Frame rate meets the display rate (Performance) | Needs OVR Metrics validation at 72/90/120 Hz |
| Recenter and reference-space change are handled | OK |
| Controllers plus hand-tracking fallback | OK (palm pose, pinch trigger) |
| Haptics only while focused | OK |
| No forced camera motion or roll; replay is comfortable | OK |
| Peripheral vection (speedlines) | Open (#12) |
| No photosensitive flashes | OK (static review) |
| World-locked UI at a comfortable distance | Owned by VrUi; no issue seen in the renderer |
| Battery when idle, no spin loop | Fixed (#2) |

## On-device validation commands
```
adb logcat -s HeroPingPongXR HeroPingPongMain HeroPingPongRenderer VrApi OpenXR AndroidRuntime ActivityManager
adb shell setprop debug.oculus.enableOvrMetrics 1   # or OVR Metrics Tool overlay: FPS, GPU%, CPU/GPU level, stale frames
adb shell dumpsys activity anr ; adb shell ls /data/anr   # after quitting via Universal Menu -> Quit
adb logcat | grep -E "FBO incomplete|Shader compile error|Program link error|UploadMesh"
adb shell "logcat -d | grep -i 'Session state'"   # expect 1..5 then 6(STOPPING) 7(EXITING) on quit
```
Scenarios to run:
- Quit from the Universal Menu, and check that no ANR is reported.
- Open and close the system menu mid-rally, and check that audio pauses and resumes.
- Take the headset off and put it back on.
- Play a long record rally and check that no frame spikes appear in OVR Metrics.
- Switch resolution scale and MSAA.
- Check the mannequin colours in all four presets.
