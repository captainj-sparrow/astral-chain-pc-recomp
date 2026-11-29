#!/bin/bash
# Usage: notarize_launcher_macos.sh TOOLS_ROOT RELEASE_DIR IDENTITY KEYCHAIN_PROFILE
set -euo pipefail
if [[ $# != 4 || $3 != "Developer ID Application: "* || -z $4 ]]; then
    echo "Expected tools root, new release directory, Developer ID Application identity and notarytool profile" >&2
    exit 2
fi
tools_root=$1
release=$2
identity=$3
profile=$4
script_dir=$(cd "$(dirname "$0")" && pwd)
mkdir "$release"
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
app="$stage/Astral Chain Launcher.app"
image="$release/Astral Chain Launcher.dmg"
python3 "$script_dir/make_launcher_macos.py" --tools-root "$tools_root" --out "$app" --identity "$identity"
"$app/Contents/Resources/python/bin/python3.12" -IB -c 'import numpy, lz4.frame, zstandard, _cffi_backend, cryptography.hazmat.bindings._rust'
codesign --verify --deep --strict "$app"
hdiutil create -fs HFS+ -volname "Astral Chain Launcher" -format UDZO -srcfolder "$stage" "$image"
codesign --force --sign "$identity" --timestamp "$image"
codesign --verify --strict "$image"
receipt="$release/submission.json"
xcrun notarytool submit "$image" --keychain-profile "$profile" --output-format json > "$receipt"
submission=$(plutil -extract id raw "$receipt")
echo "Apple submission $submission"
xcrun notarytool wait "$submission" --keychain-profile "$profile" --output-format json > "$release/result.json"
if [[ $(plutil -extract status raw "$release/result.json") != Accepted ]]; then
    xcrun notarytool log "$submission" --keychain-profile "$profile" "$release/notary-log.json"
    exit 1
fi
xcrun stapler staple "$image"
xcrun stapler validate "$image"
spctl --assess --type open --context context:primary-signature --verbose=2 "$image"
