# Changelog

## Unreleased

- **Fixed Cmd+V paste.** Pasting digits 4–9 or a minus sign released the
  wrong key, which left keys stuck down, and each key was pressed and
  released too quickly for the calculator to notice. Paste now sends one key
  at a time with the same hold and gap as a real press, enters the minus
  sign as +/- after the mantissa or exponent, and understands `e`/`E`
  (EEX), thousands commas, and several numbers at once.
- **Fixed lost key events.** The key event queue (64 entries) overwrote
  itself when full and then looked empty, dropping every queued press and
  release. It now holds 1024 entries and refuses new events when full.
- 10 new headless tests for paste (158 total).
- **Fixed dropped repeated keys** (the "flaky" CI failure that also stopped
  the v1.1.0 release: `1E-6` entered as `1E-5`, `1000000` as `100000`).
  `GetEvent()` emptied the whole key event queue at once. When the emulator
  thread fell behind, a release and the next press of the same key were
  applied together, so the ROM never saw the key go up. It now applies one
  event at a time, each held for at least 3 emulator timer ticks (about
  60 ms of emulator time). 4 new tests queue whole numbers at once
  (162 total).
- Linux builds: button labels fall back to Liberation Sans or DejaVu Sans
  Bold when the macOS system fonts are missing (they rendered blank), and
  the Makefile links `-lm` on Linux.

## 1.1.0 — signed in-app updates (macOS)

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
