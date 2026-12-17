# Build, Security & Store-Compliance Audit — Hero Ping Pong VR

Branch: `feature/squad-game-review` · Scope: Android packaging (manifest, Gradle, wrapper), PowerShell ops scripts, CI, README, licensing/IP, host test suite.
Roles: forensic-ops / OWASP security / QA game-compliance / QA automation.

Line references are to the files as they were at `HEAD` (d8e8c84) before this review unless noted.

## 1. Findings

| # | Sev | File:line (HEAD) | Finding | Status |
|---|-----|------------------|---------|--------|
| F1 | High | `docs/ci.yml` (whole file) | The GitHub Actions workflow lived outside `.github/workflows/`, so **CI never ran**. Its secret scan excluded `.github/workflows/ci.yml` (a path that did not exist). | **Fixed**: moved to `.github/workflows/ci.yml`; self-exclusion is now correct. |
| F2 | High | `README.md:91-92` | README says "MIT, see LICENSE", but **there is no LICENSE file** in the repo or its history. The repo is therefore all-rights-reserved by default; the README claim was false. | **Partly fixed**: README now states no license has been chosen. **The owner must pick a license.** |
| F3 | High (store/legal) | `README.md:19-21,48-55`, `CoreTypes.h` `OpponentId`, `VisualPreset::YuasaInk`, `scripts/capture_quest2_media.ps1:113` | **Third-party IP**: the README positioned the game as "inspired by *Ping Pong the Animation*" and used that work's character names and real names (Smile/Tsukimoto, Peco/Hoshino, Dragon, Kong Wenge). A visual preset is named after the director (Yuasa), and the generated banner said "Ping Pong the Animation Universe". Using a franchise's names or character identities in a commercial store listing risks trademark/copyright claims and Meta content-review rejection. | **Flagged**. README: dropped the "inspired by" claim, the real names and the bios, and added a warning. Banner text in the generator script is now neutral. **Game content (opponent names, preset names) was not renamed: that is the owner's decision.** The committed `docs/media/hero_banner.png` still has the old text; regenerate it. |
| F4 | Medium | `app/build.gradle.kts:13-14` | `versionCode=1` and `versionName=1.0.0` did not match the released v1.9.3. The store needs a versionCode that only goes up. | **Fixed**: version 1.9.3, versionCode `10903` (MAJOR*10000+MINOR*100+PATCH). |
| F5 | Medium | `app/build.gradle.kts:25-27` | The release build type had no explicit `isDebuggable=false` or `isJniDebuggable=false`, no signing config and no native symbol level. | **Fixed**: both debuggable flags are explicitly false. Signing is read from the `HPP_KEYSTORE_*` env vars or an untracked `keystore.properties`; without them the APK is unsigned. `ndk.debugSymbolLevel=SYMBOL_TABLE`. |
| F6 | Medium | `AndroidManifest.xml:28` | `com.oculus.supportedDevices` included `quest` (Quest 1). The Horizon Store no longer accepts Quest 1 for new submissions. | **Fixed**: `quest2\|questpro\|quest3\|quest3s`. |
| F7 | Medium | `scripts/capture_quest2_media.ps1:9` | The user's personal profile path was hardcoded as the repo root (a privacy leak, and the script broke on any other machine or clone location). | **Fixed**: the root comes from `$PSScriptRoot`. CI now warns when a tracked file contains a user-profile path. |
| F8 | Medium | `scripts/capture_quest2_media.ps1:25` | `adb exec-out screencap -p > file` **corrupts the PNG** in Windows PowerShell 5.1, because the redirect re-encodes native output as text. | **Fixed**: the screenshot is captured on the device, then pulled with `adb pull` and removed from the device. |
| F9 | Medium | `scripts/deploy_quest2.ps1:19-35`, `capture_quest2_media.ps1` (all `adb` calls) | No device selection: with 2+ devices attached, `adb install` fails or targets the wrong headset. The APK path was relative to the current directory, not the repo. | **Fixed**: shared `scripts/_common.ps1` adds `Select-AdbDevice` (`-Serial` or `ANDROID_SERIAL`; refuses to guess when there are several devices; reports unauthorized/offline devices). Paths are repo-relative, and every native call checks its exit code. Device selection was tested against stub adb output. |
| F10 | Low | `scripts/build_apk.ps1:8-10` | Unconditionally overwrote `JAVA_HOME`/`ANDROID_HOME` with Android Studio defaults, and used `Set-Location` without restoring the directory. | **Fixed**: existing env vars are respected and the defaults are fallbacks only. Uses `Push-Location`/`Pop-Location`, adds `-Variant Debug\|Release`, propagates Gradle's exit code. |
| F11 | Low | `capture_quest2_media.ps1:47,118` | Temporary Python files were written into `scripts/`, where they could be committed by accident. In the crop script's `except` path, `im` could be undefined. | **Fixed**: temp files go to `%TEMP%` with a GUID name and are removed in `finally`. Python failures now fail the script. |
| F12 | Low | `README.md:19,39,43,44` | Inaccurate claims: "OpenSL ES" (the code uses AAudio only), "120Hz nativo" (the default is 90 Hz and 72/80/90/120 are selectable), "Nível 4 Max Performance Lock" (the default is SustainedHigh; Boost is optional). Only one game mode was implied, while the code has 7 modes plus Hero Time, replays, records, hand tracking and dual paddle. | **Fixed**: README rewritten from the code (`GameMode`, `GameSettings`, `XrEngine.cpp` extensions). |
| F13 | Low | `gradle/wrapper/gradle-wrapper.properties` | No `distributionSha256Sum`, so a tampered Gradle distribution would not be detected (supply chain). | **Open**: add the official SHA-256 for `gradle-8.11.1-bin.zip` from gradle.org/release-checksums. It was not added here because it could not be verified offline. |
| F14 | Low | `.github/workflows/ci.yml` | Third-party actions are pinned by tag (`actions/checkout@v4`), not by commit SHA. | **Open (recommendation)**: pin to SHA and let Dependabot update it. |
| F15 | Info | `app/src/main/cpp/CMakeLists.txt:35-40` | `-O2` is hardcoded for every build type, so debug builds are optimized too (harder to step through). No `-ffast-math` or `-Ofast` anywhere, which is **good** for physics determinism: keep it that way, because fast-math would break the NaN guards (`std::isfinite`) used across Physics and Settings. NDK defaults already supply stack protector, FORTIFY, RELRO/now and noexecstack. | Report only. CMake is owned by the C++ agents. |
| F16 | Info | `AndroidManifest.xml` | The `android.hardware.vulkan.level` feature was declared although the renderer is GLES 3.2 only. | **Fixed**: removed. Also added `installLocation="auto"`, `resizeableActivity="false"` and explanatory comments. |
| F17 | Info | `AndroidManifest.xml:44-46` | Activity meta-data `com.oculus.intent.category.VR=vr_only` is non-standard. The intent-filter category is what matters. | Left in place (harmless). |
| F18 | Info | `AndroidManifest.xml` | No `android:icon`. The store uses separately uploaded art, but the in-headset library and the APK show a default icon. | **Open**: add an `ic_launcher` resource. |
| F19 | Info | `.gitignore` | Missing ignores for `keystore.properties`, raw media captures, temp scripts and `.claude/settings.local.json`. | **Fixed**. |

### Secret scan (local run of the CI regexes over `git ls-files`)
- Tokens, private keys and hardcoded passwords: **0 findings** (46 tracked files).
- MAC addresses: **0 findings**.
- Forbidden tracked files (`local.properties`, keystores, `.env`, apk/aab, test exe): **0**. `local.properties` exists locally but is gitignored.
- Full git history (`git log --all -p`): no token or key patterns, except the regex literal inside the CI file itself.
- User-profile paths: **1**, in `scripts/capture_quest2_media.ps1:9` (F7, now fixed).

## 2. Meta Quest VRC / Horizon Store checklist

| Item | Status | Evidence |
|------|--------|----------|
| `com.oculus.intent.category.VR` launcher category | ✅ | Manifest intent-filter |
| `com.oculus.supportedDevices` = quest2\|questpro\|quest3\|quest3s | ✅ (fixed) | Manifest |
| `android.hardware.vr.headtracking` required=true, version=1 | ✅ | Manifest |
| Hand tracking: `com.oculus.permission.HAND_TRACKING` + `oculus.software.handtracking` required=false, consistent with optional `XR_EXT_hand_tracking` | ✅ | `XrEngine.cpp:446` (tryEnable), Manifest |
| Minimal permissions (no INTERNET, storage or mic) | ✅ | Settings stored in `internalDataPath` (`main.cpp:95-101`) |
| `allowBackup=false` + `dataExtractionRules` excluding all | ✅ | Manifest, `res/xml/data_extraction_rules.xml` |
| Only the launcher activity is exported (`exported=true` required for MAIN/LAUNCHER) | ✅ | Manifest |
| `screenOrientation=landscape`, full VR `configChanges` set, `launchMode=singleTask` | ✅ | Manifest |
| `hasCode=false` + `android.app.lib_name=heropingpong` matches the CMake target | ✅ | `CMakeLists.txt:17` |
| Release not debuggable | ✅ (fixed, explicit) | `app/build.gradle.kts` |
| targetSdk ≥ 32 (Meta store policy) | ✅ (34) | Re-check Meta's current policy before submitting. |
| minSdk 29 | ✅ | |
| 64-bit only (arm64-v8a) | ✅ | `abiFilters` |
| Release signed with a private upload key | ⚠️ Open | Signing plumbing exists, but **the owner must create and keep the keystore**. |
| versionCode monotonic | ✅ (10903) | |
| Pauses gameplay and audio when not FOCUSED (system menu, headset off, Guardian) | ✅ | `main.cpp:229-233` (`SetPaused`), `main.cpp:348` (`uiBlocksGameplay`) |
| App icon in APK | ⚠️ Open | F18 |
| Content: third-party IP in names and marketing | ❌ Risk | F3 |
| License for distributed source | ❌ Missing | F2 |

## 3. IP & licensing risks (owner decisions)
1. **No LICENSE.** Decide between proprietary (keep the repo private or add a "All rights reserved" notice) and an OSS license. Check the OpenXR loader's (Apache-2.0) notice obligations when you distribute the APK.
2. **Franchise references.** The opponent identities `Smile`, `Peco`, `Dragon` and `Kong` match characters from *Ping Pong the Animation*, which adapts a manga by another author, so publisher and studio rights are involved. The `YuasaInk` preset name and the banner/README marketing also refer to it. For a store release, rename the characters and presets to original names, and remove franchise references from store copy, screenshots and the banner (`docs/media/hero_banner.png` must be regenerated). Alternatively, get a license. I did not change game strings.
3. **"SUPERHOT" mode name.** *SUPERHOT* is a registered trademark of SUPERHOT Team (and a VR title on the same store). The `SuperhotTime` mode and `SuperhotCrystal` preset names, plus the "SUPERHOT TIME" banner, are a trademark risk on the Horizon Store. Rename them before publishing (for example "Time Freeze").

## 4. CI changes (`.github/workflows/ci.yml`)
- Moved out of `docs/` so it actually runs. Added `workflow_dispatch`, `concurrency` and `timeout-minutes`. Permissions stay `contents: read`.
- **security-secrets-gate**: NUL-safe file list (`mapfile` + `xargs -0`, so paths with spaces work) and a correct self-exclusion (`:!:.github/workflows/ci.yml`). `keystore.properties`, `signing.properties`, `*.apk` and `*.aab` added to the forbidden files. New warning-only check for hardcoded user-profile paths.
- **cpp-core-tests** matrix:
  - `release-werror`: `-O2 -Wall -Wextra -Werror`.
  - `asan-ubsan`: `-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all`, with `detect_leaks=1` and `halt_on_error=1`.
- **Simulation tests**: every `tests/sim/*.cpp` is compiled to its own binary (linked with the core sources) and run, in both matrix variants. The step skips cleanly when there are no files (`nullglob`).
- Build outputs go to `build-tests/` and no longer go into `tests/`.
- Suggested next step: an Android `assembleDebug` job (setup-java 17 plus `sdkmanager "ndk;29.0.14206865"`). It was not added because the NDK pin could not be validated on hosted runners from here.

## 5. Tests added (`tests/test_core_suite.cpp`, appended)
- `SettingsStore_Ext`:
  - Clamping of the v1.9 fields: ballSpeedScale, slowMoMode, grip yaw/roll, musicVolume, botReturnStyle and the records.
  - Defaults are already valid, and `Sanitize` is idempotent.
  - Save/Load round trip of the replay, dual-paddle, hand-tracking, music and record fields, including overwriting an existing file and sanitizing before write (NaN never reaches disk).
  - Tolerant/strict parsing: whitespace, CRLF, `0.5abc` rejected, `yes` rejected, `FALSE` accepted, msaa 3→4, out-of-range ints rejected, unknown keys ignored.
  - An empty file gives defaults, and a failed Load resets the output to defaults.
  - A 9 KB binary file with no newline does not hang.
- `VrUi_Edge`: a laser aimed outside the panel with the trigger pulled does nothing. Untracked hands cannot click. A closed menu ignores clicks. Menu/toggle works on the left hand. A held hover fires haptic feedback only once and never changes settings.
- Result: `26569 passed, 0 failed` (latest run, after the other agents finished their AiOpponent edits) (g++ `-O2 -Wall -Wextra -Werror -static`). The total includes concurrent additions by other agents.
