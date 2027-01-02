# CLAUDE.md — Project Guide for MAC48GX

## What is this project?

MAC48GX is a macOS calculator emulator based on droid48/x48. The Android JNI/UI layer is replaced with SDL2. The C emulator core from `app/src/main/jni/` is compiled unchanged (with minimal `#ifdef MAC_BUILD` guards).

## Build

```bash
cd macos && make              # build binary (native arch)
cd macos && make bundle       # create MAC48GX.app
cd macos && make dmg          # create DMG installer
cd macos && make deb          # Linux: create build/mac48gx_<ver>_<arch>.deb
cd macos && make test         # updater tests (82 checks), then 162 headless emulator tests
cd macos && make test-update  # updater tests only (no SDL, no network)
./macos/build/MAC48GX --test  # run tests with visible GUI
./macos/build/MAC48GX --test --delay 30  # with countdown
```

Native build requires: `brew install sdl2 sdl2_ttf` (macOS) or `sudo apt install libsdl2-dev libsdl2-ttf-dev` (Linux; `make deb` also needs `dpkg-dev`)

### Universal binary (x86_64 + arm64)

Homebrew SDL2 is single-arch. For a universal build, use the official prebuilt SDL2 framework DMGs from the SDL GitHub releases (they contain fat binaries):

```bash
curl -LO https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.dmg
curl -LO https://github.com/libsdl-org/SDL_ttf/releases/download/release-2.24.0/SDL2_ttf-2.24.0.dmg
hdiutil attach SDL2-2.32.10.dmg -mountpoint /Volumes/SDL2
hdiutil attach SDL2_ttf-2.24.0.dmg -mountpoint /Volumes/SDL2_ttf

make dmg \
  ARCH="-arch x86_64 -arch arm64" \
  "CFLAGS=-std=gnu11 -O2 -arch x86_64 -arch arm64 -I. -I../app/src/main/jni \
   -DMAC_BUILD=1 -DLINUX=1 -DSYSV_TIME=1 \
   -DAPP_VERSION='\"$(git describe --tags --abbrev=0)\"' \
   -I/Volumes/SDL2/SDL2.framework/Headers \
   -Wno-implicit-function-declaration -Wno-incompatible-pointer-types \
   -Wno-int-conversion -Wno-unused-variable -Wno-unused-function \
   -Wno-deprecated-non-prototype" \
  "LDFLAGS=-arch x86_64 -arch arm64 \
   -F/Volumes/SDL2 -framework SDL2 \
   -F/Volumes/SDL2_ttf -framework SDL2_ttf -lpthread \
   -rpath @executable_path/../Frameworks" \
  "FRAMEWORK_DIRS=/Volumes/SDL2 /Volumes/SDL2_ttf"

hdiutil detach /Volumes/SDL2 && hdiutil detach /Volumes/SDL2_ttf
```

### Apple Silicon only (arm64)

Use this when you only need to run on Apple Silicon and want a faster build. Also required
when Homebrew SDL2 is x86_64-only (Intel Homebrew at `/usr/local`).

```bash
curl -LO https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.dmg
curl -LO https://github.com/libsdl-org/SDL_ttf/releases/download/release-2.24.0/SDL2_ttf-2.24.0.dmg
hdiutil attach SDL2-2.32.10.dmg -mountpoint /Volumes/SDL2
hdiutil attach SDL2_ttf-2.24.0.dmg -mountpoint /Volumes/SDL2_ttf

make dmg \
  ARCH="-arch arm64" \
  "CFLAGS=-std=gnu11 -O2 -arch arm64 -I. -I../app/src/main/jni \
   -DMAC_BUILD=1 -DLINUX=1 -DSYSV_TIME=1 \
   -DAPP_VERSION='\"$(git describe --tags --abbrev=0)\"' \
   -I/Volumes/SDL2/SDL2.framework/Headers \
   -Wno-implicit-function-declaration -Wno-incompatible-pointer-types \
   -Wno-int-conversion -Wno-unused-variable -Wno-unused-function \
   -Wno-deprecated-non-prototype" \
  "LDFLAGS=-arch arm64 \
   -F/Volumes/SDL2 -framework SDL2 \
   -F/Volumes/SDL2_ttf -framework SDL2_ttf -lpthread \
   -rpath @executable_path/../Frameworks" \
  "FRAMEWORK_DIRS=/Volumes/SDL2 /Volumes/SDL2_ttf"

hdiutil detach /Volumes/SDL2 && hdiutil detach /Volumes/SDL2_ttf
```

## Project structure

- `macos/` — All Mac-specific code:
  - `main_sdl.c` — SDL2 main loop, rendering, audio, events, overlays, --test mode
  - `x48_sdl.c` — button table, thread-safe event queue, `GetEvent()`, X11 stubs, clipboard paste parser
  - `x48_sdl.h` — `sdl_push_event()` and `paste_text_to_buttons()` declarations
  - `lcd_mac.c` — LCD display buffer (lcd.c without JNI)
  - `update_check.c/.h` — in-app updater: GitHub release check, verified download, bundle swap / .deb hand-off, skip-version and once-a-day preferences
  - `update_verify.c/.h` — minisign signature check, SHA-256, trusted-URL policy, release asset names; embeds the release public key
  - `update_test.c` — updater tests (`make test-update`), fixtures in `tests/update/`
  - `third_party/monocypher/` — vendored Monocypher 4.0.2 (Ed25519 + BLAKE2b) for minisign
  - `test_harness.c` — headless test runner (no SDL2 dependency)
  - `test_cases.h` — shared test functions (162 tests)
  - `Info.plist` — macOS app bundle metadata
  - `MAC48GX.icns` — app icon
  - `linux/` — .deb files: `mac48gx` launcher, `.desktop` entry, icon (256px PNG from the .icns), `copyright`
  - `Makefile` — targets: `all`, `bundle`, `dmg`, `deb`, `test`, `clean`, `run`
- `app/src/main/jni/` — Emulator core (shared with Android). **Minimize changes** — use `#ifdef MAC_BUILD`.
- `app/src/main/assets/Asana-Math.ttf` — Math font for overlay symbols
- Data files: `~/.droid48/` at runtime; `app/src/main/jni/rom` and `ram` are source assets

## Key architecture rules

### Threading
- **Never call `button_pressed()` or `do_kbd_int()` from the SDL thread.** Use `sdl_push_event()`.
- **Never call `pthread_mutex_lock` from a signal handler.** SIGALRM only sets `got_alarm = 1`.
- `blockConditionVariable()` uses `pthread_cond_timedwait` (20ms).

### Idle timing (SHUTDN, timer 1)
- **While idle, timer 1 must wake the CPU at 16 Hz, not on every 20 ms SIGALRM** (`do_shutdown()` in `actions.c`, `#ifdef MAC_BUILD`). The ROM blinks the command-line cursor by counting these wake-ups (~7 per toggle, ~430 ms). The original x48 code let timer 1 expire on every alarm, so the blink rate followed the alarm rate and was ~3× too fast.
- Timer 1 counts down from its value at SHUTDN on a fixed 1/16 s grid of the monotonic clock (`t1_tick_now()`) and wakes only when it wraps past 0. Don't use `get_t1_t2().t1_ticks` for this: it jumps at every second boundary.
- **For 250 ms after an applied key event, timer 1 fires on every alarm again** (`T1_FAST_TICKS`, counter `sdl_key_events_applied` in `x48_sdl.c`). The ROM scans the keyboard in the timer 1 interrupt; at 16 Hz it misses a quick release + press of the same key and repeated digits get dropped. One extra interrupt per key event was not enough (1 failure in 3 runs); the window passed 4/4.
- To check the blink rate, hash the display memory (`read_nibble(display.disp_start + …)`) from a harness and log when the cursor rows (47–53) change. Dismiss the boot screen first, as `run_all_tests()` does.

### Mouse input
- **Always convert mouse event coordinates with `SDL_RenderWindowToLogical` before `hit_test`.** On Retina/HiDPI displays, SDL delivers events in physical pixels (2× window size) while `SDL_RenderSetLogicalSize` maps rendering to logical coordinates. Without conversion every click misses by 2×.
- **`GetEvent()` applies one queued key event per call, at most one every `KEY_HOLD_TICKS` (3) emulator timer ticks** (`x48_sdl.c`). Ticks are counted on the emulator thread, so if it falls behind, events wait in the queue instead of being applied together. Don't go back to draining the whole queue: a release and the next press of the same key applied together are invisible to the ROM, and digits get lost (this was the "flaky dropped keypress" in CI).
- **Mouse release is deferred ≥80ms after press** (`pending_release` / `release_after_ms` in `main()`). The HP-48 keyboard timer must fire at least once while the key bit is set; press+release sent back-to-back in the same SDL poll pass are too fast and the keypress is silently dropped.

### Display
- Emulator writes RGB565 to `disp_buf_short[]` / `disp_buf_header_short[]`
- SDL render loop copies to texture only when `flipable` is set
- `update_display()` called by emulator via `check_devices()` — never from render thread

### Audio
- SDL2 audio callback generates square wave from `device.speaker_counter`
- `update_audio()` runs ~60x/sec in main thread, computes frequency

### Overlays and shortcuts
- Cmd+K: keyboard help, Cmd+I: about — skip `render()` when active
- Both draw on cleared screen with own `SDL_RenderPresent`
- Cmd+C copy, Cmd+V paste (`paste_text_to_buttons()`), Cmd+Q quit
- Cmd+U: check for updates; Cmd+Shift+U: toggle the check at startup

### In-app updates
- Same flow as ztodo/zterminal. The check runs on a background thread; the UI thread polls `update_check_poll()` / `update_install_poll()`. Never block the render loop on network or disk.
- Install downloads `SHA256SUMS` + `SHA256SUMS.minisig`, verifies the signature against `UPDATE_SIGNING_PUBLIC_KEY` (`update_verify.h`), requires the trusted comment `MAC48GX <tag> SHA256SUMS`, then checks the package's SHA-256. Unsigned, mis-signed, mismatched or non-newer (downgrade) releases are refused and the download is deleted.
- Only `https://github.com/sbj-ee/MAC48GX/releases/download/...` URLs are fetched (`update_url_trusted()`); tags must match `v<digit>…`, ≤40 chars.
- macOS: mounts the .dmg and swaps the running `MAC48GX.app` via `.app.new` / `.app.old` (failure leaves the old app in place), then offers Restart Now (saves state, relaunches). Not in a bundle or not writable → opens the verified .dmg instead.
- Linux: re-verifies the .deb and installs it in place with `/usr/bin/pkexec /usr/bin/apt-get install -y <deb>` (`posix_spawn`, no shell; the .deb is in a private 0700 folder), then offers Restart Now, which relaunches `/usr/bin/mac48gx`. Falls back to keeping the verified .deb and showing the `sudo apt install` command when pkexec/apt-get is missing, the prompt is canceled (126), authorization fails (127), apt fails, or the app isn't running from `/usr/lib/mac48gx/MAC48GX`. If the package changed after verification, nothing is installed and the download is deleted.
- State files in `~/.droid48/`: `check-updates-at-startup`, `update-last-check` (startup check at most once a day), `update-skipped-version`.
- Asset names are fixed: `MAC48GX-<tag>.dmg` and `mac48gx_<ver>_<arch>.deb`. Changing them in the Makefile or release workflow breaks updates for installed copies.

### CI and releases
- `ci.yml`: macOS (`macos-15`, Homebrew SDL2) build + `make test` + bundle; Linux headless tests and .deb build. Failed tests are not retried.
- `release.yml` (on `v*` tag push): universal .dmg on `macos-15`, amd64 .deb on `ubuntu-24.04`, then one job writes `SHA256SUMS` for both, signs it with minisign (`MINISIGN_SECRET_KEY` / `MINISIGN_PASSWORD` secrets), verifies it against the key in `update_verify.h`, and publishes. The release fails if the secret is missing.
- On a `v*` tag, `tools/macos_sign_notarize.sh` signs and notarizes the universal DMG with Apple Developer ID before upload. It requires the six Apple repository secrets listed in the README; without them the release fails. Pull request dry runs and manual runs on a branch skip this step.
- Version comes from `git describe --tags`; add a `CHANGELOG.md` entry with each release.

### Files that differ between Android and Mac
| Android | Mac replacement | Purpose |
|---------|----------------|---------|
| `jni/main.c` | `macos/main_sdl.c` | Entry point, timing, UI, audio |
| `jni/x48.c` | `macos/x48_sdl.c` | Buttons, events, X11 stubs |
| `jni/lcd.c` | `macos/lcd_mac.c` | LCD without JNI functions |

### Compiler flags
- `-DMAC_BUILD=1 -DLINUX=1 -DSYSV_TIME=1`
- `-DAPP_VERSION='"$(VERSION)"'` — version from git tags
- Warning suppressions for old C code

## Testing

### Architecture
- `test_cases.h` — shared by `test_harness.c` (headless) and `main_sdl.c` (GUI --test)
- Tests send button presses via `sdl_push_event()`, read RPL stack via `decode_rpl_obj_2()`
- Test state in `~/.droid48-test/` (separate from user state)

### Updater tests (82 checks, `update_test.c`)
- minisign verification against real fixtures (prehashed and legacy), SHA-256, URL policy, release JSON parsing, the download → verify flow with a throwaway key and fake fetcher, bundle swap, version compare, preferences. No SDL, no network.

### Coverage (162 emulator tests)
- Arithmetic, decimals, negatives
- Powers, roots, squaring, reciprocal
- Trig (DEG), inverse trig, trig identities, roundtrips
- Logarithms, exponentials, log/power identities
- Angle modes (DEG/RAD toggle, π constant)
- ATAN2 via ATAN, polar/rectangular conversions
- Stack manipulation (SWAP, DROP, DUP, CLEAR)
- EEX scientific notation
- MTH PROB menu (COMB, PERM, factorial)
- Clipboard paste (Cmd+V key mapping, signs, exponents, multiple numbers)
- Key events queued faster than the emulator reads them (repeated digits)
- Shifted functions (LS+key, RS+key)
- Edge cases

### Known limitation
Alpha keyboard text entry timing is unreliable for automated tests. Matrix/vector/HYP/REAL menu tests require manual verification — see MANUAL_TESTS.md.

## Common tasks

### Changing window size
Adjust `SC_NUM`/`SC_DEN` (horizontal: 2/1=2x) and `SCV_NUM`/`SCV_DEN` (vertical: 13/10=1.3x).
Adjust `BTN_MARGIN` for left/right padding.

### Adding a test
Add `static void test_xxx(void)` in `test_cases.h`, then add to `run_all_tests()`.

### Adding a keyboard shortcut
Edit `keysym_to_button()` in `main_sdl.c`. Map `SDL_Keycode` → button index (0-48).

### Changing button appearance
Edit `render()` in `main_sdl.c`. Colors, rounded rect radius, fonts.

### Fonts
- Button text: Helvetica bold (22/30/17pt)
- Shift labels: sans-serif regular (Helvetica / Liberation Sans / DejaVu Sans) for letters, Asana-Math 16pt for symbols (∂ ∫ Σ π ∠ → ↵ ⁿ), drawn in runs on one baseline (`draw_label()`)
- Label size is chosen at startup: the largest (16 down to 11) at which every key's labels fit (`all_labels_fit()`); a label may be narrowed up to 8% (`LABEL_SQUEEZE`) but is never shrunk in height
- Layout (`draw_shift_labels()`): left label at the key's left edge, right label at its right edge; a wider pair is centred and may use the gaps to the neighbouring keys
- Title: HelveticaNeue bold 14pt
