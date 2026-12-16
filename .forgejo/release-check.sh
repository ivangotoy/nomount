#!/bin/bash
# Checks a published release of this repo as a user's device sees it, without a token:
#   .forgejo/release-check.sh <tag>
# - the release exists and is no draft, and its text names a versionCode, the zip's sha256 and name, and the updateJson URL
# - the release has that zip, and its anonymous download has that sha256
# - the zip's module.prop has that versionCode and updateJson
# - the update feed offers this release's zip with this versionCode, or another zip with a higher versionCode
# SERVER_URL and REPOSITORY name another forge or repo. Prints one line per check; exits 1 at the first failure.
set -euo pipefail
TAG="${1:?usage: release-check.sh <tag>}"
SERVER_URL="${SERVER_URL:-https://git.digtvbg.com}" REPOSITORY="${REPOSITORY:-ivangotoy/nomount}"
ok() { printf 'ok   %s\n' "$*"; }
fail() { printf 'FAIL %s\n' "$*" >&2; exit 1; }
get() { curl -fsSL --connect-timeout 30 --max-time 600 "$@"; }
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

get -o "$TMP/release.json" "$SERVER_URL/api/v1/repos/$REPOSITORY/releases/tags/$TAG" || fail "release $TAG not found"
# the release text's head (above its first empty line) is the one module-ci.sh writes
python3 -I - "$TMP/release.json" > "$TMP/release.txt" <<'PY' || fail "release $TAG: text or assets unreadable"
import json, re, sys
r = json.load(open(sys.argv[1]))
head = (r.get("body") or "").replace("\r\n", "\n").split("\n\n", 1)[0]
def one(rx, n=1):
    m = re.search(rx, head, re.M)
    return m.groups() if m else ("",) * n
vc, = one(r"^versionCode ([0-9]+)$")
sha, name = one(r"^sha256 ([0-9a-f]{64})  (\S+)$", 2)
url, = one(r"^updateJson (\S+)$")
urls = [a.get("browser_download_url", "") for a in r.get("assets") or [] if a.get("name") == name]
print("draft=" + ("1" if r.get("draft") else "0"))
print("vc=" + vc)
print("sha=" + sha)
print("name=" + name)
print("feed=" + url)
print("assets=" + str(len(urls)))
print("asset=" + (urls[0] if len(urls) == 1 else ""))
PY
val() { sed -n "s/^$1=//p" "$TMP/release.txt" | sed -n 1p; }
VC="$(val vc)" SHA="$(val sha)" NAME="$(val name)" FEED="$(val feed)" ASSET="$(val asset)"
[ "$(val draft)" = 0 ] || fail "release $TAG is a draft"
[ -n "$VC" ] && [ -n "$SHA" ] && [ -n "$NAME" ] && [ -n "$FEED" ] ||
    fail "release $TAG: text lacks a versionCode, sha256 or updateJson line (vc='$VC' sha='$SHA' name='$NAME' feed='$FEED')"
ok "release $TAG: versionCode $VC, $NAME sha256 $SHA"
[ "$(val assets)" = 1 ] || fail "release $TAG has $(val assets) assets named $NAME"
get -o "$TMP/zip" "$ASSET" || fail "download of $ASSET failed"
got="$(sha256sum "$TMP/zip" | cut -d' ' -f1)"
[ "$got" = "$SHA" ] || fail "$NAME downloads with sha256 $got, the release text says $SHA"
ok "$NAME: the download has the sha256 of the release text"
unzip -p "$TMP/zip" module.prop > "$TMP/module.prop" 2>/dev/null || fail "$NAME has no module.prop"
prop() { sed -n "s/^$1=//p" "$TMP/module.prop" | sed -n 1p | tr -d '\r'; }
[ "$(prop versionCode)" = "$VC" ] || fail "$NAME: module.prop versionCode '$(prop versionCode)', the release text says $VC"
[ "$(prop updateJson)" = "$FEED" ] || fail "$NAME: module.prop updateJson '$(prop updateJson)', the release text says $FEED"
ok "$NAME: module.prop has versionCode $VC and updateJson $FEED"
get -o "$TMP/update.json" "$FEED" || fail "update feed $FEED unreadable"
python3 -I - "$TMP/update.json" "$VC" "$TAG" "$NAME" <<'PY' || exit 1
import json, sys
path, vc, tag, name = sys.argv[1:]
vc = int(vc)
try:
    u = json.load(open(path))
    fvc, zurl = u["versionCode"], u["zipUrl"]
except (ValueError, KeyError, TypeError) as e:
    sys.exit(f"FAIL update feed unreadable: {e!r}")
if type(fvc) is not int:
    sys.exit(f"FAIL update feed versionCode {fvc!r} is no integer")
if zurl.endswith(f"/download/{tag}/{name}"):
    if fvc != vc:
        sys.exit(f"FAIL update feed offers this release with versionCode {fvc}, the release text says {vc}")
    print(f"ok   update feed offers this release, versionCode {vc}")
elif fvc > vc:
    print(f"ok   update feed offers a newer release, versionCode {fvc} ({zurl})")
else:
    sys.exit(f"FAIL update feed offers {zurl} with versionCode {fvc}, not above this release's {vc}")
PY
