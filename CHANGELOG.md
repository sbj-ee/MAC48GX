# Changelog

## 1.2.6 — Fix in-app update download on GitHub releases

- **Fixed in-app updater failing with "This release has no SHA256SUMS".**
  GitHub's Releases API includes a nested `uploader` object (and URI
  templates containing `{` and `}`) between each asset's `name` and
  `browser_download_url`. The asset URL parser previously scanned for the
  first `}` after `"name"`, which matched inside `uploader` and made
  `release_asset_url()` fail on every real release (affecting v1.2.0 through
  v1.2.5 on both macOS and Linux). The parser now walks the `assets` array
  properly, skipping nested objects and string values.
- Already-installed copies of v1.2.0–v1.2.5 need a one-time manual update to
  v1.2.6 (or v1.2.5); updates from v1.2.6 onward will install in place as
  intended.

## 1.2.5 — Linux updates install themselves

- **Linux: Install now installs the update in place.** After the new
  `.deb` is downloaded and its signature and SHA-256 are checked, MAC48GX
  checks it again and installs it with `pkexec apt-get install`. Your
  system asks for your password. Then it offers **Restart Now**, which
  saves your calculator state, quits, and starts the new version, as on
  macOS. Before, it only showed the `sudo apt install` command.
- If `pkexec` isn't available, you cancel the password prompt, or the
  install fails, MAC48GX keeps the verified `.deb` and shows the
  `sudo apt install` command, as before. The same happens when MAC48GX
  isn't running from the `.deb` install. If the package changed after it
  was verified, nothing is installed.
- The release signing key and the signed release files are unchanged.

## 1.2.4 — 2026-12-31 — macOS Developer ID signing and notarization

- **Signed and notarized macOS release.** The universal DMG (Apple Silicon
  and Intel) and the app inside it, including the SDL2 and SDL2_ttf
  frameworks, are signed with an Apple Developer ID certificate using the
  hardened runtime, then notarized by Apple and stapled. The release fails
  before publishing if any Apple signing secret is missing or a verification
  check fails.
- The minisign signature on `SHA256SUMS` and the in-app updater are unchanged.

## 1.2.3 — steady cursor blink

- **The command-line cursor blinks at the calculator's pace.** While you
  typed a number, the left-pointing cursor flickered about three times
  too fast. The calculator's timer now wakes the emulated CPU 16 times a
  second, as on the real hardware, instead of every 20 ms, so the cursor
  blinks about once a second.
- Right after a keypress the timer still runs at the old fast rate for
  a quarter of a second, so typing the same digit quickly (`999`) still
  registers every keypress.

## 1.2.2 — clearer key labels

- **Clearer key labels.** The purple and teal shift labels above the keys
  now use a sans-serif font (Helvetica on macOS, Liberation Sans or DejaVu
  Sans on Linux), with symbols such as → ∂ ∫ Σ ⁿ√y still drawn in the
  Asana-Math font. Labels that didn't fit used to be squashed to a smaller
  size, and pairs like `→NUM UNDO` ran into their neighbours. Now every
  label has the same size, chosen at startup as the largest at which all
  of them fit, and each pair sits like on the calculator: left label at
  the key's left edge, right label at its right edge.
- The title above the display no longer repeats the version (it is in the
  window title and the About screen, Cmd+I).

## 1.2.1 — Linux .deb

- **Linux package.** `make deb` builds `mac48gx_<version>_<arch>.deb`:
  the program, ROM, RAM and Asana-Math font in `/usr/lib/mac48gx/`, a
  `/usr/bin/mac48gx` launcher, desktop entry and icon. Dependencies come
  from `dpkg-shlibdeps`. Releases now ship the amd64 .deb (built on Ubuntu
  24.04) next to the .dmg, and both are in the signed `SHA256SUMS`.
- **Updates on Linux.** Install picks the platform's package: the .deb on
  Linux, where it is verified (signature, tag, SHA-256, no downgrades)
  and kept, and the dialog gives the `sudo apt install` command.
- The math font is also found next to the executable, so the shift labels
  keep their symbols when installed from the .deb.
- Release workflow: the .dmg and .deb build in separate jobs; a third job
  signs one `SHA256SUMS` for both and publishes. CI also builds the .deb.

## 1.2.0 — self-installing updates, paste and key fixes

1.1.0 was tagged but never published (its release run failed on the
dropped-key bug fixed below), so 1.2.0 is the first release with signed
in-app updates.

### Updates (same flow as ztodo/zterminal)

- **Install replaces the app.** After the download is verified, MAC48GX
  mounts the .dmg read-only and copies its MAC48GX.app over the running one,
  then offers **Restart Now**. Restart Now saves the calculator state, quits
  and reopens. The swap goes through `MAC48GX.app.new` and
  `MAC48GX.app.old`, so a failure leaves the old app in place. If the app
  isn't in a bundle or the folder isn't writable, the verified .dmg is
  opened for a manual install as before.
- **Signature bound to the release.** The minisign trusted comment must be
  `MAC48GX <tag> SHA256SUMS`, which `release.yml` already writes, so a
  valid signature from another release is refused.
- **No downgrades.** A release that isn't newer than the running version
  is refused even if it is signed. Release tags must look like
  `v<number>...`.
- **Skip This Version** in the update dialog: the startup check stays quiet
  about that version (a newer one is offered again; Cmd+U still offers
  it). Stored in `~/.droid48/update-skipped-version`.
- **Startup check at most once a day** (`~/.droid48/update-last-check`).
- **Release notes** are shown in the update dialog.
- Downloads only follow https redirects and are capped at 512 MB.
- Updater tests: 33 → 80.

### Keyboard and paste

- **Fixed Cmd+V paste.** Pasting digits 4–9 or a minus sign released the
  wrong key, which left keys stuck down, and each key was pressed and
  released too quickly for the calculator to notice. Paste now sends one key
  at a time with the same hold and gap as a real press, enters the minus
  sign as +/- after the mantissa or exponent, and understands `e`/`E`
  (EEX), thousands commas, and several numbers at once.
- **Fixed lost key events.** The key event queue (64 entries) overwrote
  itself when full and then looked empty, dropping every queued press and
  release. It now holds 1024 entries and refuses new events when full.
- **Fixed dropped repeated keys** (the "flaky" CI failure that also stopped
  the v1.1.0 release: `1E-6` entered as `1E-5`, `1000000` as `100000`).
  `GetEvent()` emptied the whole key event queue at once. When the emulator
  thread fell behind, a release and the next press of the same key were
  applied together, so the ROM never saw the key go up. It now applies one
  event at a time, each held for at least 3 emulator timer ticks (about
  60 ms of emulator time).
- 14 new headless tests for paste and queued keys (162 total).

### Build and CI

- Linux builds: button labels fall back to Liberation Sans or DejaVu Sans
  Bold when the macOS system fonts are missing (they rendered blank), and
  the Makefile links `-lm` on Linux.
- CI and release builds move to the `macos-15` runner; GitHub no longer
  accepts `macos-14`.
- CI no longer retries failed headless tests.

## 1.1.0 — signed in-app updates (macOS) (tagged, not published)

- **Check for Updates (Cmd+U) can now install.** When a newer GitHub release
  exists, the dialog offers **Install**, **Release Page** and **Later**.
  Install downloads `SHA256SUMS`, `SHA256SUMS.minisig` and
  `MAC48GX-<tag>.dmg`, checks the minisign signature against the public key
  compiled into the app (Ed25519 via vendored Monocypher 4.0.2), checks the
  .dmg's SHA-256 against the signed list, and only then opens the disk image
  for a drag-to-Applications install. A release that is unsigned, has a bad
  signature, or a mismatched checksum is refused and the download is deleted.
- **Check at startup toggle:** Cmd+Shift+U turns the launch-time check on or
  off (saved in `~/.droid48/check-updates-at-startup`; on by default).
- Release workflow writes `SHA256SUMS` for the .dmg, signs it with minisign
  from the `MINISIGN_SECRET_KEY` / `MINISIGN_PASSWORD` repo secrets, verifies
  it against the embedded key, and attaches both files to the release.
- New headless test suite `make test-update` (33 checks), run by `make test`
  on macOS and Linux CI.

## 1.0.3

- Previous release.
