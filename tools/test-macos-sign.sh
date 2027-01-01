#!/usr/bin/env bash
# Tests for the Apple signing secret checks. Uses dummy values only.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
script="$root/tools/macos_sign_notarize.sh"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

names=(
  MACOS_CERT_P12_BASE64
  MACOS_CERT_PASSWORD
  APPLE_TEAM_ID
  ASC_KEY_ID
  ASC_ISSUER_ID
  ASC_KEY_P8_BASE64
)

set_all() {
  local n
  for n in "${names[@]}"; do
    export "$n=dummy-value-$n"
  done
}

export RUNNER_TEMP="$tmp/runner"
export GITHUB_OUTPUT="$tmp/output"
mkdir -p "$RUNNER_TEMP"

fail() { echo "FAIL: $*" >&2; exit 1; }

expect_failure() {
  local command="$1"
  shift
  : > "$GITHUB_OUTPUT"
  local out rc=0 n
  out="$(bash "$script" "$command" 2>&1)" || rc=$?
  [[ "$rc" != 0 ]] || fail "$command succeeded with missing secrets"
  [[ "$out" == *"::error::"* ]] || fail "$command did not print ::error::"
  [[ ! -s "$GITHUB_OUTPUT" ]] || fail "$command wrote output after failing"
  for n in "$@"; do
    [[ "$out" == *"$n"* ]] || fail "$command did not name $n"
  done
  [[ "$out" != *"dummy-value-"* ]] || fail "$command printed a secret value"
}

for command in detect setup-keychain; do
  for n in "${names[@]}"; do unset "$n"; done
  expect_failure "$command" "${names[@]}"
  for n in "${names[@]}"; do
    set_all
    export "$n="
    expect_failure "$command" "$n"
  done
done

set_all
: > "$GITHUB_OUTPUT"
out="$(bash "$script" detect 2>&1)"
[[ "$(cat "$GITHUB_OUTPUT")" == "notarize=true" ]] || fail "detect failed with all secrets present"
[[ "$out" != *"dummy-value-"* ]] || fail "detect printed a secret value"

state="$RUNNER_TEMP/mac48gx-notarize"
mkdir -p "$state"
printf 'dummy' > "$tmp/test.dmg"
printf '-' > "$state/identity"
if bash "$script" notarize-dmg "$tmp/test.dmg" >"$tmp/adhoc.log" 2>&1; then
  fail "notarize-dmg accepted an ad-hoc identity"
fi
grep -q '::error::' "$tmp/adhoc.log" || fail "ad-hoc refusal did not print ::error::"

printf 'dummy' > "$state/developer-id.p12"
printf 'dummy' > "$state/AuthKey.p8"
printf 'dummy' > "$state/keychain-pass"
bash "$script" cleanup >/dev/null
bash "$script" cleanup >/dev/null
for f in developer-id.p12 AuthKey.p8 keychain-pass identity; do
  [[ ! -e "$state/$f" ]] || fail "cleanup left $f"
done

echo "macOS signing secret checks passed"
