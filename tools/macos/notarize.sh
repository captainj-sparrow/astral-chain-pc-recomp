#!/bin/bash
# Notarize and staple a disk image that tools/make_release_macos.py signed with a Developer ID.
#
#   tools/macos/notarize.sh "build/release-macos/Astral Chain Launcher.dmg"
#
# Credentials, either:
#   NOTARY_PROFILE                              a notarytool keychain profile (xcrun notarytool store-credentials)
#   NOTARY_KEY_PATH, NOTARY_KEY_ID, NOTARY_ISSUER   an App Store Connect API key (.p8), as the CI workflow passes it
# Apple's verdict and log go next to the image (notary-result.json, notary-log.json); SHA256SUMS is rewritten for the
# stapled image.
set -euo pipefail
image=${1:?usage: notarize.sh IMAGE}
[[ -f $image ]] || { echo "$image: not found" >&2; exit 2; }
if [[ -n ${NOTARY_PROFILE:-} ]]; then
    auth=(--keychain-profile "$NOTARY_PROFILE")
elif [[ -n ${NOTARY_KEY_PATH:-} && -n ${NOTARY_KEY_ID:-} && -n ${NOTARY_ISSUER:-} ]]; then
    auth=(--key "$NOTARY_KEY_PATH" --key-id "$NOTARY_KEY_ID" --issuer "$NOTARY_ISSUER")
else
    echo "Set NOTARY_PROFILE, or NOTARY_KEY_PATH, NOTARY_KEY_ID and NOTARY_ISSUER" >&2
    exit 2
fi
dir=$(cd "$(dirname "$image")" && pwd)
name=$(basename "$image")
codesign --verify --strict --verbose=2 "$image"
xcrun notarytool submit "$image" "${auth[@]}" --wait --timeout 2h --output-format json > "$dir/notary-result.json"
id=$(plutil -extract id raw "$dir/notary-result.json")
status=$(plutil -extract status raw "$dir/notary-result.json")
echo "Apple notarization $id: $status"
xcrun notarytool log "$id" "${auth[@]}" "$dir/notary-log.json" || true
if [[ $status != Accepted ]]; then
    echo "Notarization was not accepted; see $dir/notary-log.json" >&2
    exit 1
fi
xcrun stapler staple "$image"
xcrun stapler validate "$image"
spctl --assess --type open --context context:primary-signature --verbose=2 "$image"
(cd "$dir" && shasum -a 256 "$name" > SHA256SUMS)
