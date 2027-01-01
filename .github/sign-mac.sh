#!/usr/bin/env bash
# The unsigned app of a release run gets its signature and Apple's ticket, and so does the disk image made of it (workflows/release.yml, job sign;
# docs/development.md, "The release run"). Nothing of the app starts here: what works on it is the system's own codesign, hdiutil, notarytool and stapler.
# sign-mac.sh <zip of the app> <folder> [--trial] writes <folder>/JAGE-Hub-<version>-macos.zip and <folder>/JAGE-Hub-<version>.dmg.
# --trial: no secret is read, the signature names nobody and Apple is not asked.
set +x
set -euo pipefail

ZIP=${1:-} OUT=${2:-} TRIAL=${3:-}
TEAM=${APPLE_TEAM:-}
SECRETS=(MACOS_CERTIFICATE_P12 MACOS_CERTIFICATE_PASSWORD AC_API_KEY_P8 AC_API_KEY_ID AC_API_ISSUER_ID)
IDENTIFIER=io.jage.hub

die() { printf 'sign-mac: %s\n' "$*" >&2; exit 1; }
say() { printf 'sign-mac: %s\n' "$*"; }
[ -f "$ZIP" ] && [ -n "$OUT" ] || die "name the zip of the app and the folder for the signed files"
[ -z "$TRIAL" ] || [ "$TRIAL" = --trial ] || die "the third word is --trial or nothing"

WORK=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/sign-mac.XXXXXX")
KEYCHAIN=
leave() { [ -z "$KEYCHAIN" ] || security delete-keychain "$KEYCHAIN" > /dev/null 2>&1 || true; rm -rf "$WORK"; }
trap leave EXIT
trap 'exit 1' HUP INT TERM

said() { grep -i -m1 error "$WORK/said" || tail -1 "$WORK/said"; }
did() { "$@" > "$WORK/said" 2>&1 || die "$1 ${2:-}: $(said)"; }

# The certificate goes into a keychain of this run alone, and the values leave the environment before any other program starts.
take_secrets() {
    local password name
    [[ $TEAM =~ ^[A-Z0-9]{10}$ ]] || die "the variable APPLE_TEAM is not the ten characters of the signing team"
    for name in "${SECRETS[@]}"; do
        [ -n "${!name:-}" ] || die "the environment release-signing has no secret $name"
    done
    (umask 077; printf '%s' "$MACOS_CERTIFICATE_P12" | base64 --decode > "$WORK/certificate.p12"; printf '%s' "$AC_API_KEY_P8" | base64 --decode > "$WORK/notary.p8")
    LOGIN=(--key "$WORK/notary.p8" --key-id "$AC_API_KEY_ID" --issuer "$AC_API_ISSUER_ID")
    password=$(openssl rand -hex 24)
    KEYCHAIN=$WORK/signing.keychain-db
    security create-keychain -p "$password" "$KEYCHAIN"
    security set-keychain-settings -lut 21600 "$KEYCHAIN"
    security unlock-keychain -p "$password" "$KEYCHAIN"
    security import "$WORK/certificate.p12" -P "$MACOS_CERTIFICATE_PASSWORD" -T /usr/bin/codesign -f pkcs12 -k "$KEYCHAIN" > /dev/null 2> "$WORK/said" || die "the certificate was not taken: $(said)"
    rm -f "$WORK/certificate.p12"
    security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$password" "$KEYCHAIN" > /dev/null
    security list-keychains -d user -s "$KEYCHAIN" login.keychain-db
    unset "${SECRETS[@]}"
    IDENTITY=$(security find-identity -v -p codesigning "$KEYCHAIN" | grep "\"Developer ID Application: .*($TEAM)\"" | awk '{ print $2 }' | sort -u || true)
    [ "$(printf '%s' "$IDENTITY" | grep -c .)" -eq 1 ] || die "the keychain holds not exactly one valid Developer ID Application certificate of team $TEAM"
    xcrun notarytool history "${LOGIN[@]}" --output-format json > /dev/null 2> "$WORK/said" || die "Apple does not take the login: $(said)"
}

# $1 is what a person opens, $2 the file Apple gets of it
apple_checks() {
    local id status
    [ -z "$TRIAL" ] || return 0
    xcrun notarytool submit "$2" "${LOGIN[@]}" --wait --timeout 2h --output-format json > "$WORK/answer" 2> "$WORK/said" || say "notarytool ended with an error: $(said)"
    id=$(plutil -extract id raw "$WORK/answer" 2> /dev/null || true) status=$(plutil -extract status raw "$WORK/answer" 2> /dev/null || true)
    if [ "$status" != Accepted ]; then
        [ -z "$id" ] || xcrun notarytool log "$id" "${LOGIN[@]}" >&2 || true
        die "Apple answers ${status:-nothing} for ${1##*/}"
    fi
    did xcrun stapler staple "$1"
    did xcrun stapler validate "$1"
    say "Apple accepts ${1##*/} (submission $id)"
}

if [ -n "$TRIAL" ]; then IDENTITY=- STAMP=--timestamp=none; else STAMP=--timestamp; take_secrets; fi

did ditto -x -k "$ZIP" "$WORK/app"
APP="$WORK/app/JAGE Hub.app"
[ "$(ls -A "$WORK/app")" = "JAGE Hub.app" ] && [ "$(ls -A "$APP/Contents/MacOS")" = $'JAGE Hub\njage-launcher' ] || die "${ZIP##*/} does not hold JAGE Hub.app with its two programs alone"
[ "$(plutil -extract CFBundleIdentifier raw "$APP/Contents/Info.plist")" = $IDENTIFIER ] || die "the app is not $IDENTIFIER"
VERSION=$(plutil -extract CFBundleShortVersionString raw "$APP/Contents/Info.plist")
[[ $VERSION =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] && [[ ${ZIP##*/} == "JAGE-Hub-$VERSION-"* ]] || die "the app is the version $VERSION, and its file is named ${ZIP##*/}"
xattr -cr "$APP"

did codesign --force --sign "$IDENTITY" $STAMP --options runtime "$APP/Contents/MacOS/jage-launcher"
did codesign --force --sign "$IDENTITY" $STAMP --options runtime --identifier $IDENTIFIER "$APP"
did ditto -c -k --keepParent "$APP" "$WORK/app.zip"
apple_checks "$APP" "$WORK/app.zip"

mkdir -p "$OUT" "$WORK/image"
IMAGE="$WORK/JAGE-Hub-$VERSION.dmg"
did ditto "$APP" "$WORK/image/JAGE Hub.app"
ln -s /Applications "$WORK/image/Applications"
did hdiutil create -quiet -volname "JAGE Hub" -srcfolder "$WORK/image" -fs HFS+ -format UDZO "$IMAGE"
did codesign --force --sign "$IDENTITY" $STAMP "$IMAGE"
apple_checks "$IMAGE" "$IMAGE"

did ditto -c -k --norsrc --noextattr --noacl --keepParent "$APP" "$OUT/JAGE-Hub-$VERSION-macos.zip"
mv "$IMAGE" "$OUT/"
say "signed JAGE Hub $VERSION: the app and ${IMAGE##*/}"
