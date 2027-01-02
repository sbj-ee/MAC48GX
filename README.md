# MAC48GX

A macOS calculator emulator based on [droid48](https://github.com/shagr4th/droid48) and the classic [x48](http://x48.berlios.de/) Saturn CPU emulator by Eddie C. Dost.

This port compiles the C emulator core natively for macOS and replaces the Android JNI/UI layer with an SDL2-based application styled after the original calculator.

## Features

- Full Saturn CPU emulation (unchanged C core from x48/droid48)
- SDL2 window with calculator face — rounded buttons, proper math symbols (÷ × ∂ ∫ Σ π ∠ →)
- Left-shift (purple) and right-shift (green) overlay labels using Asana-Math font
- Mouse click and keyboard input with hand cursor on buttons (Retina/HiDPI-accurate)
- Sound output (speaker beeps and tones via SDL2 audio)
- Button press effect (physical 2px depression)
- Copy/paste: Cmd+C copies stack to clipboard, Cmd+V pastes numbers
- Keyboard shortcut overlay (Cmd+K) and About screen (Cmd+I)
- Signed in-app updates: Check for Updates (Cmd+U), plus a quiet check at launch (at most once a day) that only speaks up when a newer version exists. Install verifies the release and replaces the app, then offers Restart Now. Set `MAC48GX_NO_UPDATE_CHECK=1` to disable the launch check.
- HiDPI/Retina display support
- Universal binary (x86_64 + arm64) — runs natively on Intel and Apple Silicon
- Native `.app` bundle and DMG installer
- Calculator state saved to `~/.droid48/` on quit
- 162 automated tests with headless and visual modes

## Prerequisites

- macOS (tested on macOS Sonoma)
- Xcode Command Line Tools (`xcode-select --install`)
- Or Linux (Debian/Ubuntu, see [Linux](#linux))

## Building

### Native build (current architecture only)

Install SDL2 via [Homebrew](https://brew.sh):

```bash
brew install sdl2 sdl2_ttf
cd macos
make              # build binary
make bundle       # create MAC48GX.app
make dmg          # create DMG installer
make test         # run 162 headless tests
```

### Linux

Releases include `mac48gx_<version>_amd64.deb`, built on Ubuntu 24.04 (it
needs glibc 2.38 or newer: Ubuntu/Pop!_OS 24.04+, Debian 13+). Install it
with `sudo apt install ./mac48gx_<version>_amd64.deb`, then start
**MAC48GX** from the applications menu or run `mac48gx`.

To build the package yourself:

```bash
sudo apt install build-essential libsdl2-dev libsdl2-ttf-dev
cd macos
make              # build binary (build/MAC48GX)
make test         # run 162 headless tests
make deb          # create build/mac48gx_<version>_<arch>.deb
```

The package installs the program, ROM, RAM and math font in
`/usr/lib/mac48gx/`, the `mac48gx` launcher in `/usr/bin/`, and a desktop
entry and icon. Calculator state is kept in `~/.droid48/`, as on macOS.

On Linux, **Install** in the update dialog downloads and verifies the new
`.deb` (signature and SHA-256), checks it again, and installs it in place
with `pkexec /usr/bin/apt-get install -y` (the system asks for your
password). Then it offers **Restart Now**, which saves your calculator
state, quits, and starts the new version through `/usr/bin/mac48gx`. If
`pkexec` isn't available, the password prompt is canceled, authorization
isn't granted, or apt fails, MAC48GX keeps the verified `.deb` in its
private temporary folder and shows the `sudo apt install` command for it.
The same happens when MAC48GX isn't running from the `.deb` install
(`/usr/lib/mac48gx/MAC48GX`).

### Apple Silicon only (arm64)

Use this when you only need to run on Apple Silicon, or when Homebrew SDL2
is x86_64-only (Intel Homebrew at `/usr/local`):

```bash
curl -LO https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.dmg
curl -LO https://github.com/libsdl-org/SDL_ttf/releases/download/release-2.24.0/SDL2_ttf-2.24.0.dmg
hdiutil attach SDL2-2.32.10.dmg -mountpoint /Volumes/SDL2
hdiutil attach SDL2_ttf-2.24.0.dmg -mountpoint /Volumes/SDL2_ttf

cd macos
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

### Universal build (x86_64 + arm64)

Download the official prebuilt universal SDL2 framework DMGs from the SDL GitHub releases, then build with both architecture slices:

```bash
curl -LO https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.dmg
curl -LO https://github.com/libsdl-org/SDL_ttf/releases/download/release-2.24.0/SDL2_ttf-2.24.0.dmg
hdiutil attach SDL2-2.32.10.dmg -mountpoint /Volumes/SDL2
hdiutil attach SDL2_ttf-2.24.0.dmg -mountpoint /Volumes/SDL2_ttf

cd macos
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

Binary: `macos/build/MAC48GX`
App bundle: `macos/build/MAC48GX.app`
DMG: `macos/build/MAC48GX-<version>.dmg`

## Running

```bash
./macos/build/MAC48GX           # run directly
open macos/build/MAC48GX.app    # run as native app (no terminal)
```

On first launch, ROM and RAM files are copied to `~/.droid48/`.

### macOS: first launch from the downloaded DMG

Download `MAC48GX-<version>.dmg` from the
[GitHub releases](https://github.com/sbj-ee/MAC48GX/releases), open it, and
drag `MAC48GX.app` to Applications. This DMG is universal and runs on both
Apple Silicon and Intel Macs.

Starting with version 1.2.4, the DMG and `MAC48GX.app` are signed with an Apple
Developer ID certificate and notarized by Apple, so the app opens normally.

Older releases (1.2.3 and earlier) are not notarized. macOS marks apps
downloaded from the internet with a quarantine flag, and if Gatekeeper doesn't
recognize the app it may refuse to open it. If that happens with one of those
older versions, remove the flag from the installed app:

```bash
xattr -dr com.apple.quarantine /Applications/MAC48GX.app
```

If MAC48GX.app isn't in `/Applications`, change the path to where you
installed it.

### Apple Developer ID signing (maintainers)

Every release starting with `v1.2.4` requires all six secrets below. Before pushing the
`v1.2.4` tag, add them under the repository's **Settings > Secrets and
variables > Actions > Repository secrets**. They are repository secrets, not
environment secrets. If any one is missing on a `v*` tag push (or a manual run
of the release workflow on a tag), the workflow fails before publishing and
prints a `::error::` naming the missing secrets. A signing, notarization,
stapling, or Gatekeeper check failure also fails the release. Pull request
dry runs and manual runs on a branch build the DMG without these secrets and
do not publish it. Normal CI does not use these secrets either.

| Secret | Format |
| --- | --- |
| `MACOS_CERT_P12_BASE64` | Base64 of a Developer ID Application certificate and its private key, exported as a `.p12` file |
| `MACOS_CERT_PASSWORD` | The password chosen when exporting that `.p12` file |
| `APPLE_TEAM_ID` | The 10-character Apple Developer Team ID |
| `ASC_KEY_ID` | The App Store Connect API key ID |
| `ASC_ISSUER_ID` | The App Store Connect issuer ID (a UUID) |
| `ASC_KEY_P8_BASE64` | Base64 of the downloaded `AuthKey_XXXX.p8` file |

To create them:

1. In the Apple Developer account, create a **Developer ID Application**
   certificate if you do not already have one, and install it in the login
   keychain.
2. In Keychain Access, open **login**, select **My Certificates**, expand the
   Developer ID Application certificate so its private key is included, and
   export it as a `.p12` file with a password. That password is
   `MACOS_CERT_PASSWORD`.
3. Encode the `.p12` file and copy the result:

   ```sh
   base64 -i cert.p12 | pbcopy
   ```

   Save it as `MACOS_CERT_P12_BASE64`.
4. The Team ID is shown under Membership details in the Apple Developer
   account. Save it as `APPLE_TEAM_ID`.
5. In App Store Connect, open **Users and Access > Integrations > App Store
   Connect API**, and create a key with the **Developer** role. Download the
   `AuthKey_XXXX.p8` file. Apple lets you download it only once. The key ID is
   `ASC_KEY_ID`, and the issuer ID on that page is `ASC_ISSUER_ID`.
6. Encode the `.p8` file and save it as `ASC_KEY_P8_BASE64`:

   ```sh
   base64 -i AuthKey_XXXX.p8 | pbcopy
   ```

The workflow imports the certificate into a temporary keychain, signs the
bundled SDL2 and SDL2_ttf frameworks and then the app inside-out with the
hardened runtime and no additional entitlements, and submits the app and the
DMG to Apple's notary service. It staples both tickets and checks the result
with `codesign`, `stapler`, and `spctl` before publishing. It then deletes
the temporary keychain and the decoded key files. The minisign signature on
`SHA256SUMS` is unchanged, and the checksums are computed after stapling, so
they match the published DMG.

## Numeric Precision

MAC48GX runs the original HP 48 ROM on an emulated Saturn CPU, so its arithmetic is exactly that of a real HP 48: 12 significant decimal digits. Round trips can therefore show an error in the last digits. For example, `45 LOG 10^x` gives `45.0000000005`, not `45`. LOG 45 has to be rounded to `1.65321251378`, and 10^x magnifies that tiny error. A real HP 48 gives the same result, so this is not an emulator bug.

To hide these trailing digits:

- **Display fewer digits.** Choose MODES → FMT → FIX, or type `4 FIX`. The full 12-digit value is still stored. The setting is saved with the calculator state when you quit normally.
- **Round the value itself** with MTH → REAL → RND, e.g. `9 RND`.

## Testing

```bash
make test                              # headless (CI)
./macos/build/MAC48GX --test           # visual (watch tests run)
./macos/build/MAC48GX --test --delay 30  # visual with countdown
```

162 automated tests covering arithmetic, trig, inverse trig, hyperbolic (via menus), logarithms, exponentials, powers, roots, polar conversions, atan2, angle modes (DEG/RAD), EEX notation, stack manipulation (SWAP/DROP/DUP/CLEAR), probability (COMB/PERM/factorial via MTH menu), π constant, clipboard paste, and edge cases.

See [MANUAL_TESTS.md](MANUAL_TESTS.md) for manual tests covering vectors, matrices, complex numbers, base modes, and display modes.

## Keyboard Shortcuts

| Key | Function | | Key | Function |
|-----|----------|---|-----|----------|
| `0`-`9` `.` `SPC` | Number entry | | `Cmd+C` | Copy stack to clipboard |
| `+ - * /` | Arithmetic | | `Cmd+V` | Paste number |
| `Enter` | ENTER / DUP | | `Cmd+K` | Keyboard help overlay |
| `Backspace` | Backspace / DROP | | `Cmd+I` | About overlay |
| `Delete` | DEL | | `Cmd+U` | Check for updates |
| `Escape` | ON / CANCEL | | `Cmd+Q` | Quit |
| Arrow keys | Cursor / nav | | | |
| `F1`-`F6` | Menu keys A-F | | | |
| `s` `c` `t` | SIN COS TAN | | | |
| `a` `e` `n` | ALPHA / EEX / ±  | | | |

## Architecture

```
macos/
├── main_sdl.c      SDL2 main, rendering, audio, events, overlays
├── x48_sdl.c       Buttons, thread-safe event queue, GetEvent()
├── lcd_mac.c       LCD display buffer (lcd.c without JNI)
├── test_harness.c  Headless test runner (no SDL2)
├── test_cases.h    Shared test functions (162 tests)
├── Info.plist      macOS app bundle metadata
├── MAC48GX.icns    App icon
├── Makefile        Build: all, bundle, dmg, test, clean
└── CMakeLists.txt  Alternative CMake build

app/src/main/jni/   Emulator core (from droid48)
├── emulate.c       Saturn CPU instruction execution
├── actions.c       SHUTDN, interrupts, keyboard
├── memory.c        Memory management and I/O
├── device.c        Hardware + speaker
├── init.c          State file loading/saving
├── rpl.c           RPL object decoding (used by tests)
└── ...

app/src/main/assets/
├── Asana-Math.ttf  Math symbol font for overlay labels
└── ...
```

### Threading Model

- **Main thread**: SDL2 event loop, rendering (~60 fps), audio update
- **Emulator thread**: Saturn CPU via `emulate()` in a tight loop
- **Audio thread**: SDL2 callback generates square wave from speaker
- **Test thread** (--test): sends button events, reads RPL stack

### Key Design Decisions

- Button events **only processed in the emulator thread** via event queue — prevents race conditions with SHUTDN handler
- SIGALRM handler only sets `got_alarm = 1` — async-signal-safe
- `blockConditionVariable()` uses `pthread_cond_timedwait` (20ms)
- LCD buffer only copied to texture when `flipable` is set

## Credits and Acknowledgements

### x48 — The Original Emulator
- **Eddie C. Dost** (ecd@dressler.de) — x48, the original emulator for X11 (1994-2005). Saturn CPU core, memory, devices, LCD, RPL, debugger. GPL v2+.
- **G. Allen Morris III** — x48 build system.

### droid48 — The Android Port
- **Arnaud Brochard** (shagr4th) — [droid48](https://github.com/shagr4th/droid48), Android port. JNI bridge, touch input, audio. GPL-3.0.
- **Denis Bernard** — droid48 contributor.

### MAC48GX — This macOS Port
- SDL2-based display, input, audio. Native .app bundle. 162 automated tests.
- All new code in `macos/` licensed under GPL-3.0.

### Other
- **Jamie Zawinski** — xscreensaver resource code (MIT).
- **SDL2** / **SDL2_ttf** — zlib license.
- **Asana-Math** — math symbol font from droid48 assets.

## Changelog

Full details in [CHANGELOG.md](CHANGELOG.md).

### v1.2.4
- Universal macOS DMG signed with Apple Developer ID and notarized by Apple.

### v1.2.2
- Clearer key labels: one sans-serif size for all shift labels (symbols stay in the math font), laid out like the calculator's faceplate with no overlaps.

### v1.2.1
- Linux package: `mac48gx_<version>_amd64.deb` (Ubuntu/Pop!_OS 24.04+, Debian 13+), signed in `SHA256SUMS` with the .dmg. On Linux, Install in the update dialog verifies the new .deb, installs it in place with `pkexec apt-get install` (the system password prompt), and offers Restart Now. If `pkexec` isn't available, the password prompt is canceled, or the install fails, it keeps the verified .deb and shows the `sudo apt install` command.

### v1.2.0
- Signed in-app updates that install themselves: Install verifies the release (minisign signature bound to the tag, SHA-256, no downgrades), replaces MAC48GX.app and offers Restart Now. Also Skip This Version, release notes in the dialog, and a startup check at most once a day. 1.1.0 was tagged but never published, so this is the first release with signed updates.
- Fixed Cmd+V paste (stuck keys, wrong keys for 4–9 and minus) and added exponents, thousands commas and several numbers at once.
- Fixed dropped repeated keys when the emulator falls behind (e.g. `1000000` entered as `100000`), and lost events when the key queue filled.
- 162 automated tests.

### v1.0.2
- Fixed mouse button clicks on Retina/HiDPI displays: SDL2 with `SDL_WINDOW_ALLOW_HIGHDPI` delivers mouse events in physical pixels while rendering uses logical coordinates — all clicks missed by 2×. Fixed with `SDL_RenderWindowToLogical`.
- Fixed single-click reliability: press and release events sent back-to-back before the HP-48 keyboard timer could fire. Release now deferred ≥80ms to match emulator timing requirements.
- Added snap-to-nearest fallback in hit-test to bridge inter-button gaps.

### v1.0.1
- Fixed `-rpath @executable_path/../Frameworks` missing from DMG build LDFLAGS (app crashed on launch with missing SDL2 library).
- Added `*.dmg` to `.gitignore`.

### v1.0.0
- Initial release: SDL2 port with full Saturn CPU emulation, 148 automated tests, universal binary (x86_64 + arm64), DMG installer.

## License

**GNU General Public License v3.0** (GPL-3.0). Core emulator: GPL v2+.
See [COPYING](COPYING).

## Updates

Cmd+U checks GitHub for a newer release; a quiet check also runs at startup,
at most once a day (Cmd+Shift+U turns it off). The dialog shows the release
notes and offers **Install**, **Release Page**, **Skip This Version** and
**Later**. **Install** downloads the .dmg and verifies the release's
minisign-signed `SHA256SUMS` against the key built into the app. It also
checks that the signature names this release, that the .dmg matches its
SHA-256, and that the version is newer than the running one. It then
replaces the running MAC48GX.app and offers **Restart Now**. If the app
can't replace itself, it opens the verified .dmg instead. See
[USER_GUIDE.md](USER_GUIDE.md#updates) and [CHANGELOG.md](CHANGELOG.md).
