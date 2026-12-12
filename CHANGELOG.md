# Changelog

## Unreleased — self-installing updates (same flow as ztodo/zterminal)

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
- CI and release builds move to the `macos-15` runner; GitHub no longer
  accepts `macos-14`.
- Updater tests: 33 → 80.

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
