#!/usr/bin/env bash
# KernelSU module release pipeline of this repo (its own copy, maintained here).
#
#   module-ci.sh build <workdir>    no forge token: build the zip from the dispatched commit
#                                   (the build runs as an unprivileged user)
#   module-ci.sh release <workdir>  forge token: version + updateJson into the zip,
#                                   draft -> upload -> download back and verify ->
#                                   publish at the dispatched commit -> commit update.json
# The release step runs this script and the config as fetched from the dispatched
# commit, never the copies in the build workspace. A failure before publish
# deletes the draft once the forge confirms it is still one (a lost reply to the
# draft request is logged instead). Upstream is never fetched or merged here: it reaches a
# release only through a merge committed to main before the dispatch.
#
# Per-repo settings: .forgejo/module-ci.conf (sourced shell)
#   UPSTREAM_URL, UPSTREAM_BRANCH   not read by this script (the upstream the fork syncs by hand)
#   ZIP_PREFIX                      release zip name prefix
#   VERSION_CODE_FLOOR              lowest versionCode allowed to release
#   VERSION_CODE_OFFSET             added to the built versionCode (default 0); the result is raised
#                                   above main's update.json and the published releases
#   UPDATE_JSON_PATH                update.json path in main (default .forgejo/update.json)
#   SYNC_ROOT_PROP                  fork-owned module.prop in main kept at the released version
#   CHANGELOG_PATH                  changelog file in the tree ("" = none); its last section (from its last
#                                   "## " or "### " heading to the end) is added to the release text
#   build()                         runs in the tree, leaves the module zip at "$OUT/module.zip"
#   prebuilt()                      instead of build: puts an upstream release zip at
#                                   "$OUT/module.zip" and a one-line source note in "$OUT/upstream-desc"
#   release_files()                 optional, release step: writes extra fork-only files for the
#                                   update.json commit (in-app update feeds) and lists them in
#                                   RELEASE_FILES; sees VERSION VC TAG ZIP_NAME ZIP_URL ZIP_SHA ZIP_SIZE
#                                   BUILT_VERSION SRC_SHA BODY CHANGELOG_URL UPDATE_URL
set -euo pipefail
# a command that stops the script under set -e names itself in the log: file, line, command text
# (unexpanded, so no secret value) and exit status; set -E carries the trap into functions, subshells
# and command substitutions
set -E
trap 'mci_rc=$?; printf "ERROR: %s line %s: %s exited %s\n" "${BASH_SOURCE[0]##*/}" "$LINENO" "$BASH_COMMAND" "$mci_rc" >&2' ERR
# git has no timeout of its own: a fetch/clone/push whose server stops sending fails after
# 60 s below 1 KiB/s instead of holding the runner until the job timeout (values set by the
# caller are kept)
export GIT_HTTP_LOW_SPEED_LIMIT="${GIT_HTTP_LOW_SPEED_LIMIT:-1024}" GIT_HTTP_LOW_SPEED_TIME="${GIT_HTTP_LOW_SPEED_TIME:-60}"

# bash hands environment entries whose names are no shell identifier (X-TOKEN=...) to every child
# and cannot unset them: release mode starts once more with those entries removed (names only, never
# values, in argv); MCI_ENV_CLEAN stops a second round
if [ "${1:-}" = release ] && [ -z "${MCI_ENV_CLEAN:-}" ]; then
    MCI_UNSET=()
    while IFS= read -r -d '' e; do
        [[ "${e%%=*}" =~ ^[A-Za-z_][A-Za-z0-9_]*$ ]] || MCI_UNSET+=("--unset=${e%%=*}")
    done < "/proc/$$/environ"
    [ "${#MCI_UNSET[@]}" -eq 0 ] || exec env "${MCI_UNSET[@]}" MCI_ENV_CLEAN=1 "$BASH" "$0" "$@"
fi
MODE="${1:?mode}"; WORK="$(cd "${2:?workdir}" && pwd)"
: "${SERVER_URL:?}" "${REPOSITORY:?}" "${BASE_SHA:?}"
BUILD_UID=1000
OUT="$WORK/.ci-out"
export GIT_AUTHOR_NAME="Ivan Angelov" GIT_AUTHOR_EMAIL="ivangotoy@gmail.com"
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"

log() { printf '==> %s\n' "$*" >&2; }
die() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }
# first value of a key; the reader takes all its input (head -n1 would leave sed to die of SIGPIPE
# under pipefail on a key with many lines: status 141, no error line)
prop_get() { sed -n "s/^$1=//p" "$2" | sed -n 1p | tr -d '\r'; }
sha() { sha256sum "$1" | cut -d' ' -f1; }
# device, inode, type and mode, owner, size and sha256 of a regular file that is no link
file_state() { [ -f "$1" ] && [ ! -L "$1" ] && stat -c '%d %i %f %u:%g %s' "$1" && sha "$1"; }
sedq() { printf '%s' "$1" | sed 's/[\\|&]/\\&/g'; }  # text for the replacement of a s|...|...| command
jget() { python3 -I -c 'import json,sys;d=json.load(sys.stdin)
for k in sys.argv[1].split("."): d=d[int(k)] if k.isdigit() else d[k]
print(d)' "$1"; }
pack_paths() { (cd "$WORK" && zip -qr9 -X "$OUT/module.zip" "$@" -x '*/.gitkeep'); }
load_conf() {
    ZIP_PREFIX="${REPOSITORY#*/}" VERSION_CODE_FLOOR=0 VERSION_CODE_OFFSET=0
    UPDATE_JSON_PATH=".forgejo/update.json" SYNC_ROOT_PROP="" CHANGELOG_PATH=""
    . "$1"
}

if [ "$MODE" = build-user ]; then
    # unprivileged part of the build step
    cd "$WORK"; load_conf .forgejo/module-ci.conf
    if declare -F prebuilt >/dev/null; then prebuilt; else build; fi
    exit 0
fi

if [ "$MODE" = build ]; then
    cd "$WORK"; load_conf .forgejo/module-ci.conf
    rm -rf "$OUT"; mkdir -p "$OUT"
    git checkout -q -B main "$BASE_SHA"
    printf '.ci-out/\n.ci-home/\n' >> .git/info/exclude
    DESC=""
    mkdir -p "$WORK/.ci-home"
    # The runner makes these files with mode 0666 and gives every later step what they say, the Release step with
    # its token too (FORGEJO_* names the same files): closed to the build user, and compared after his end
    CMD_FILES=() CMD_STATES=()
    for k in ENV PATH OUTPUT STATE STEP_SUMMARY; do
        k="GITHUB_$k"; f="${!k:-}"
        if [ -z "$f" ]; then
            case "$k:${GITHUB_ACTIONS:-}:${FORGEJO_ACTIONS:-}" in
                GITHUB_ENV:*true*|GITHUB_PATH:*true*) die "$k is not set in a runner" ;;
            esac
            continue
        fi
        [ -f "$f" ] && [ ! -L "$f" ] && [ -O "$f" ] || die "$k: $f is not a regular file of the user of this step"
        d="$(dirname "$f")"
        [ -O "$d" ] && [ $((0$(stat -L -c %a "$d") & 022)) -eq 0 ] || die "$k: others can write to $d"
        chmod 0600 "$f"
        s="$(file_state "$f")" || die "$k: $f is unreadable"
        CMD_FILES+=("$f"); CMD_STATES+=("$s")
    done
    chown -R "$BUILD_UID:$BUILD_UID" "$WORK" "$OUT"
    log "building $BASE_SHA as uid $BUILD_UID"
    # The build user gets exactly the variables below (no cache dir that outlives the run, no secrets):
    # unset every other exported variable, export these with the builtin, and let env(1) drop by name
    # whatever bash cannot unset (readonly variables, names that are not identifiers, exported functions).
    (   keep=" PATH SERVER_URL REPOSITORY BASE_SHA "
        drop=()
        for v in $(compgen -e); do
            case "$keep" in *" $v "*) ;; *) unset "$v" 2>/dev/null || drop+=(-u "$v") ;; esac
        done
        while IFS= read -r -d '' e; do
            [[ "${e%%=*}" =~ ^[A-Za-z_][A-Za-z0-9_]*$ ]] || drop+=(-u "${e%%=*}")
        done < "/proc/$BASHPID/environ"
        export PATH HOME="$WORK/.ci-home" LANG=C.UTF-8 \
            SERVER_URL="$SERVER_URL" REPOSITORY="$REPOSITORY" BASE_SHA="$BASE_SHA" OUT="$OUT"
        exec env ${drop[@]+"${drop[@]}"} setpriv --reuid="$BUILD_UID" --regid="$BUILD_UID" --clear-groups \
            bash "$WORK/.forgejo/module-ci.sh" build-user "$WORK"
    ) || build_rc=$?
    # nothing the build user started outlives the build, whether it failed or not
    # With the "--": the kill of procps-ng 4.0.4 (Ubuntu) refuses "-9 -1". A failure stops the step below
    kill_rc=0
    setpriv --reuid="$BUILD_UID" --regid="$BUILD_UID" --clear-groups kill -9 -- -1 || kill_rc=$?
    [ "${build_rc:-0}" = 0 ] || die "build failed"
    [ "$kill_rc" = 0 ] || die "cannot end the processes of the build user (exit $kill_rc): the next step would run beside them"
    for i in "${!CMD_FILES[@]}"; do
        [ "$(file_state "${CMD_FILES[i]}")" = "${CMD_STATES[i]}" ] || die "${CMD_FILES[i]} was changed during the build"
    done
    # OUT belonged to the build user until the kill above: a link left in it would turn the read
    # and the write below into root's read or write of any file (a hard link as well). Only a real
    # directory and, for each name, nothing or a regular file with one link are used.
    [ -d "$OUT" ] && [ ! -L "$OUT" ] || die "$OUT is not a directory"
    for f in module.zip upstream-desc desc; do
        [ ! -L "$OUT/$f" ] && { [ ! -e "$OUT/$f" ] || { [ -f "$OUT/$f" ] && [ "$(stat -c %h "$OUT/$f")" = 1 ]; }; } ||
            die "$OUT/$f is not a regular file with one link"
    done
    [ -f "$OUT/module.zip" ] || die "build left no $OUT/module.zip"
    [ -f "$OUT/upstream-desc" ] && DESC="$(head -n1 "$OUT/upstream-desc")"
    printf '%s\n' "$DESC" > "$OUT/desc"
    log "build done"
    exit 0
fi

[ "$MODE" = release ] || die "unknown mode $MODE"
log "release run ${RUN_NUMBER:-} of $REPOSITORY at $BASE_SHA"
: "${RELEASE_TOKEN:?}" "${RUN_NUMBER:?}"
# the token stays a shell variable: no child process (curl, git, python3, unzip) gets it in its
# environment
# nor does the forge's automatic token (FORGEJO_TOKEN, GITHUB_TOKEN, in every step's environment),
# which is not used here at all: every *TOKEN* variable loses its export
for v in $(compgen -e); do case "$v" in *TOKEN*) export -n "$v" ;; esac; done
API="$SERVER_URL/api/v1/repos/$REPOSITORY"
# The token never goes into argv: curl reads the header from a 0600 file that is removed
# on exit, git gets it through GIT_CONFIG_* environment variables
AUTH_DIR="$(mktemp -d)"
trap 'rm -rf "$AUTH_DIR"' EXIT
AUTH_H="$AUTH_DIR/header"
(umask 077; printf 'Authorization: token %s\n' "$RELEASE_TOKEN" > "$AUTH_H")
auth() { printf 'Authorization: token %s' "$RELEASE_TOKEN"; }
# Only reads are retried: a retried POST/PATCH/DELETE can repeat a change the forge made. The answer goes
# through a file: curl empties it before a retry, in a pipe a failed answer stays in front of the good one
api() {
    local m="$1" p="$2" r=""; shift 2
    case "$m" in GET|HEAD) r="--retry 3 --retry-all-errors" ;; esac
    curl -sS --connect-timeout 30 --max-time 600 --fail-with-body $r -X "$m" -H "@$AUTH_H" -o "$AUTH_DIR/answer" "$@" "$API$p" || return
    cat "$AUTH_DIR/answer"
}
http_code() { curl -sS --connect-timeout 30 --max-time 600 --retry 3 --retry-all-errors -o "$AUTH_DIR/answer" -w '%{http_code}' -H "@$AUTH_H" "$API$1"; }
git_auth() {
    (n="${GIT_CONFIG_COUNT:-0}"
     export GIT_CONFIG_COUNT=$((n + 1)) "GIT_CONFIG_KEY_$n=http.extraHeader" "GIT_CONFIG_VALUE_$n=$(auth)"
     git "$@")
}

REL="$(pwd)/rel"
rm -rf "$REL"; mkdir -p "$REL"
git_auth clone -q --branch main "$SERVER_URL/$REPOSITORY.git" "$REL/repo" ||
    { sleep 5; git_auth clone -q --branch main "$SERVER_URL/$REPOSITORY.git" "$REL/repo"; }
cd "$REL/repo"
git cat-file -e "$BASE_SHA^{commit}" && git merge-base --is-ancestor "$BASE_SHA" HEAD || die "base $BASE_SHA not in main"
git show "$BASE_SHA:.forgejo/module-ci.conf" > "$REL/module-ci.conf"
load_conf "$REL/module-ci.conf"

# build results are data owned by the build user: regular files only, checked before use
regular() { [ -f "$1" ] && [ ! -L "$1" ] || die "$1 is not a regular file"; }
regular "$OUT/desc"; regular "$OUT/module.zip"
# the release is of the dispatched commit: the build step builds it as it is
SRC_SHA="$BASE_SHA"
# sed reads to the end: a reader that exits after the first line (head -n1) can kill the writer with
# SIGPIPE, and pipefail would stop the release on it
DESC="$(head -c 200 "$OUT/desc" | sed -n 1p | tr -cd '[:print:]')"
cp "$OUT/module.zip" "$REL/module.zip"

# version and updateJson inside the zip
unzip -p "$REL/module.zip" module.prop > "$REL/built.prop" || die "zip has no module.prop at its root"
BUILT_VERSION="$(prop_get version "$REL/built.prop")"
BUILT_VC="$(prop_get versionCode "$REL/built.prop")"
case "$BUILT_VC" in ''|*[!0-9]*) die "built versionCode '$BUILT_VC' is not a number" ;; esac
VERSION="$(printf '%s' "$BUILT_VERSION" | sed -E 's/-(fork|ci)[0-9]+$//')-ci$RUN_NUMBER"
VC=$((BUILT_VC + VERSION_CODE_OFFSET))
# the updater offers only a versionCode above the one it knows: stay above main's update.json (read at
# main's tip, the branch update.json is pushed to) and every published release (a re-dispatch of the same
# commit, or a build whose count did not grow); anything unreadable stops here, before a release exists
LAST_VC=0
if git cat-file -e "main:$UPDATE_JSON_PATH" 2>/dev/null; then
    LAST_VC="$(git show "main:$UPDATE_JSON_PATH" | python3 -I -c 'import json,sys
v=json.load(sys.stdin)["versionCode"]
if type(v) is not int or v < 0: sys.exit("versionCode is not a non-negative integer")
print(v)')" || die "$UPDATE_JSON_PATH on main has no integer versionCode"
fi
# the versionCode line is read from the release text above its first empty line: the changelog section below it
# is never read as one
# $REL/commits: tag and commit of each published release
REL_VC="$(api GET "/releases?limit=50" | python3 -I -c 'import json,re,sys
best=0
rels=json.load(sys.stdin)
with open(sys.argv[1], "w") as f:
    for r in rels:
        c=r.get("target_commitish") or ""
        if not r.get("draft") and re.fullmatch("[0-9a-f]{40}", c):
            print(re.sub("[^A-Za-z0-9._-]", "?", r.get("tag_name") or "?"), c, file=f)
for r in rels:
    head=(r.get("body") or "").replace("\r\n", "\n").split("\n\n", 1)[0]
    m=None if r.get("draft") else re.search(r"^versionCode ([0-9]+)$", head, re.M)
    if m: best=max(best, int(m.group(1)))
print(best)' "$REL/commits")" || die "release list unreadable"
# an old run that is run again brings its own old commit: with a versionCode above the newer release every device would be
# offered the older code
while read -r tag sha; do
    [ "$sha" = "$SRC_SHA" ] || ! git merge-base --is-ancestor "$SRC_SHA" "$sha" 2>/dev/null ||
        die "$tag already releases ${sha:0:12}, which is newer than ${SRC_SHA:0:12}: nothing is published"
done < "$REL/commits"
[ "$REL_VC" -le "$LAST_VC" ] || LAST_VC="$REL_VC"
if [ "$VC" -le "$LAST_VC" ]; then
    log "versionCode $VC is not above the published $LAST_VC: shipping $((LAST_VC + 1))"
    VC=$((LAST_VC + 1))
fi
[ "$VC" -ge "$VERSION_CODE_FLOOR" ] || die "versionCode $VC is below the floor $VERSION_CODE_FLOOR"
TAG="$(printf '%s' "$VERSION" | sed -E 's/[^A-Za-z0-9._-]+/-/g; s/-+/-/g; s/^-//; s/-$//')"
case "$TAG" in v*) ;; *) TAG="v$TAG" ;; esac
ZIP_NAME="$ZIP_PREFIX-$TAG.zip"
UPDATE_URL="$SERVER_URL/$REPOSITORY/raw/branch/main/$UPDATE_JSON_PATH"
ZIP_URL="$SERVER_URL/$REPOSITORY/releases/download/$TAG/$ZIP_NAME"
CHANGELOG_URL=""
if [ -n "$CHANGELOG_PATH" ] && git cat-file -e "$SRC_SHA:$CHANGELOG_PATH" 2>/dev/null; then
    CHANGELOG_URL="$SERVER_URL/$REPOSITORY/raw/commit/$SRC_SHA/$CHANGELOG_PATH"
    NOTES="$(git show "$SRC_SHA:$CHANGELOG_PATH" | python3 -I -c 'import re,sys
t=sys.stdin.read()
m=list(re.finditer(r"^#{2,3} ", t, re.M))
print(t[m[-1].start():].strip() if m else "")')" || die "$CHANGELOG_PATH unreadable"
else
    NOTES=""
fi
log "version $VERSION versionCode $VC tag $TAG"

python3 -I - "$REL/module.zip" "$REL/$ZIP_NAME" "$VERSION" "$VC" "$UPDATE_URL" <<'PY'
import hashlib, sys, zipfile
src, dst, version, vc, url = sys.argv[1:]
zin = zipfile.ZipFile(src)
lines, seen = [], set()
for line in zin.read("module.prop").decode().splitlines():
    k = line.split("=", 1)[0]
    if k in ("version", "versionCode", "updateJson"):
        if k in seen:
            continue
        seen.add(k)
        line = f"{k}=" + {"version": version, "versionCode": vc, "updateJson": url}[k]
    lines.append(line)
for k, v in (("version", version), ("versionCode", vc), ("updateJson", url)):
    if k not in seen:
        lines.append(f"{k}={v}")
prop = ("\n".join(lines) + "\n").encode()
# install-time checks that pin module.prop (module.prop.sha256, verify scripts listing
# its sha256) are updated by replacing the old hash wherever an entry holds it
old_h = hashlib.sha256(zin.read("module.prop")).hexdigest().encode()
new_h = hashlib.sha256(prop).hexdigest().encode()
with zipfile.ZipFile(dst, "w") as zout:
    for info in zin.infolist():
        data = zin.read(info)
        if info.filename == "module.prop":
            data = prop
        elif old_h in data:
            data = data.replace(old_h, new_h)
            print(f"==> module.prop hash updated in {info.filename}", file=sys.stderr)
        zi = zipfile.ZipInfo(info.filename, info.date_time)
        zi.compress_type, zi.external_attr, zi.create_system = info.compress_type, info.external_attr, info.create_system
        zout.writestr(zi, data, compresslevel=9 if info.compress_type == zipfile.ZIP_DEFLATED else None)
# every <file>.sha256 entry must hold the hash of <file>
z = zipfile.ZipFile(dst)
names = set(z.namelist())
for n in names:
    if n != "module.prop" and old_h != new_h and old_h in z.read(n):
        sys.exit(f"{n} still holds the old module.prop hash")
for n in names:
    if n.endswith(".sha256") and n[:-7] in names:
        want = z.read(n).decode().split()[0].strip()
        got = hashlib.sha256(z.read(n[:-7])).hexdigest()
        if want != got:
            sys.exit(f"sidecar {n} does not match {n[:-7]}")
PY
ZIP="$REL/$ZIP_NAME"
unzip -tq "$ZIP" >/dev/null || die "zip test failed"
[ "$(unzip -p "$ZIP" module.prop | prop_get updateJson /dev/stdin)" = "$UPDATE_URL" ] || die "updateJson not set"
ZIP_SHA="$(sha "$ZIP")"
log "zip $ZIP_NAME sha256 $ZIP_SHA"

RELEASE_ID="" PUBLISHED=0 DRAFT_REQUESTED=0
cleanup() {
    rc=$?
    if [ "$rc" -ne 0 ] && [ -z "$RELEASE_ID" ] && [ "$DRAFT_REQUESTED" = 1 ]; then
        # a rejected request, or one the forge applied with its reply lost: no id to delete by
        log "failure: the draft request for $TAG failed or its reply was lost; the forge may hold that draft: check it by hand"
    fi
    if [ "$rc" -ne 0 ] && [ -n "$RELEASE_ID" ] && [ "$PUBLISHED" != 1 ]; then
        # a publish PATCH whose reply was lost may still have been applied: delete only a confirmed draft
        draft="$(api GET "/releases/$RELEASE_ID" | jget draft || true)"
        if [ "$draft" = True ]; then
            log "failure before publish: deleting draft release $RELEASE_ID"
            api DELETE "/releases/$RELEASE_ID" >/dev/null || true
        else
            log "failure: release $RELEASE_ID not deleted (draft state '${draft:-unreadable}'): check it by hand"
        fi
    fi
    rm -rf "$AUTH_DIR"
    exit "$rc"
}
trap cleanup EXIT

# draft release, upload, download back, verify
[ "$(http_code "/releases/tags/$TAG")" = 404 ] || die "release $TAG exists (or the check failed)"
[ "$(http_code "/tags/$TAG")" = 404 ] || die "tag $TAG exists (or the check failed)"
BODY="$(printf 'Built by module-release #%s from %s (%s).\nversionCode %s\nsha256 %s  %s\nupdateJson %s' \
    "$RUN_NUMBER" "${SRC_SHA:0:12}" "${DESC:-fork main}" "$VC" "$ZIP_SHA" "$ZIP_NAME" "$UPDATE_URL")"
[ -z "$NOTES" ] || BODY="$(printf '%s\n\n%s' "$BODY" "$NOTES")"
REQ="$(python3 -I -c 'import json,sys;print(json.dumps({"tag_name":sys.argv[1],"target_commitish":"main","name":sys.argv[2],"body":sys.argv[3],"draft":True}))' "$TAG" "$ZIP_PREFIX $VERSION" "$BODY")"
DRAFT_REQUESTED=1
RELEASE_ID="$(api POST /releases -H 'Content-Type: application/json' -d "$REQ" | jget id)"
log "draft release $RELEASE_ID, uploading $ZIP_NAME"
ASSET_ID="$(api POST "/releases/$RELEASE_ID/assets?name=$ZIP_NAME" -F "attachment=@$ZIP" | jget id)"
ASSET_URL="$(api GET "/releases/$RELEASE_ID/assets/$ASSET_ID" | jget browser_download_url)"
log "downloading back $ASSET_URL"
curl -sSL --connect-timeout 30 --max-time 600 --retry 3 --retry-all-errors --fail-with-body -H "@$AUTH_H" -o "$REL/back.zip" "$ASSET_URL"
[ "$(sha "$REL/back.zip")" = "$ZIP_SHA" ] || die "downloaded asset sha256 differs"
unzip -tq "$REL/back.zip" >/dev/null || die "downloaded asset fails zip test"

# publish at the built commit
REQ="$(python3 -I -c 'import json,sys;print(json.dumps({"draft":False,"target_commitish":sys.argv[1]}))' "$SRC_SHA")"
api PATCH "/releases/$RELEASE_ID" -H 'Content-Type: application/json' -d "$REQ" >/dev/null
PUBLISHED=1
TAG_SHA="$(api GET "/tags/$TAG" | jget commit.sha)"
[ "$TAG_SHA" = "$SRC_SHA" ] || die "published tag $TAG points at $TAG_SHA, expected $SRC_SHA"
for i in 1 2 3 4 5; do curl -fsSL --connect-timeout 30 --max-time 600 -o "$REL/anon.zip" "$ZIP_URL" && break; sleep 5; done
[ "$(sha "$REL/anon.zip")" = "$ZIP_SHA" ] || die "anonymous download of $ZIP_URL differs"
log "published $TAG"

# update.json (and the fork-owned module.prop) in main; a push refused because main moved after the
# fetch (a push to main while the release ran) fetches again and makes the commit on the new tip
for try in 1 2 3; do
    git_auth fetch -q origin main || {
        [ "$try" -lt 3 ] || die "fetch of main failed (try $try of 3)"
        log "fetch of main failed (try $try of 3)"; sleep 5; continue
    }
    git checkout -q -B main FETCH_HEAD
    mkdir -p "$(dirname "$UPDATE_JSON_PATH")"
    python3 -I - "$UPDATE_JSON_PATH" "$VERSION" "$VC" "$ZIP_URL" "$CHANGELOG_URL" <<'PY'
import json, sys
path, version, vc, zip_url, changelog = sys.argv[1:]
with open(path, "w") as f:
    f.write(json.dumps({"version": version, "versionCode": int(vc), "zipUrl": zip_url, "changelog": changelog}, indent=2) + "\n")
PY
    git add -- "$UPDATE_JSON_PATH"
    if declare -F release_files >/dev/null; then
        RELEASE_FILES="" ZIP_SIZE="$(stat -c %s "$ZIP")"
        release_files
        for f in $RELEASE_FILES; do git add -- "$f"; done
    fi
    if [ -n "$SYNC_ROOT_PROP" ]; then
        sed -i -E "s|^version=.*|version=$(sedq "$VERSION")|; s|^versionCode=.*|versionCode=$VC|; s|^updateJson=.*|updateJson=$(sedq "$UPDATE_URL")|" "$SYNC_ROOT_PROP"
        git add -- "$SYNC_ROOT_PROP"
    fi
    # nothing to commit: the push before landed although it reported an error
    git diff --cached --quiet && break
    git commit -q -m "update.json: $VERSION (versionCode $VC)"
    git_auth push -q origin HEAD:refs/heads/main && break
    [ "$try" -lt 3 ] || die "push of update.json failed 3 times"
    log "push of update.json refused (try $try of 3): fetching main again"
done
got=""
for i in 1 2 3 4 5; do
    got="$(curl -fsS --connect-timeout 30 --max-time 600 "$UPDATE_URL" | jget versionCode || true)"
    [ "$got" = "$VC" ] && break; sleep 5
done
[ "$got" = "$VC" ] || die "$UPDATE_URL answers versionCode '$got', expected $VC"
log "done: $UPDATE_URL -> $TAG"
