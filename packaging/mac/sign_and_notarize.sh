#!/bin/bash
# Signs AirProc.app with a Developer ID certificate, has Apple notarise it
# through the Apple account signed in to Xcode (Xcode > Settings > Accounts;
# no app-specific password or API key is used), staples the ticket and wraps
# the app in a disk image.
#
#   packaging/mac/sign_and_notarize.sh <AirProc.app> <out.dmg>
#   SIGN_ONLY=1 packaging/mac/sign_and_notarize.sh <AirProc.app> <out.app>   (sign only, to try the signed app)
#
# The disk image is left unsigned on purpose: Gatekeeper checks the notarised
# app inside, while a signed image that is not itself notarised would be flagged.
set -euo pipefail
src="$1"; out="$2"
here="$(cd "$(dirname "$0")" && pwd)"
ent="$here/AirProc.entitlements"
id="${SIGN_ID:-$(security find-identity -v -p codesigning | sed -nE 's/.*"(Developer ID Application: [^"]+)".*/\1/p' | head -1)}"
[ -n "$id" ] || { echo "No Developer ID Application certificate in the keychain"; exit 1; }
team="$(sed -nE 's/.*\(([A-Z0-9]{10})\)$/\1/p' <<< "$id")"

work="$(mktemp -d)"
archive="$work/AirProc.xcarchive"
app="$archive/Products/Applications/AirProc.app"
mkdir -p "$archive/Products/Applications"
ditto "$src" "$app"

echo "Signing (team $team)"
# Inside out: the helper programs first, then the app.  The processor opens
# sound-card inputs itself, so it carries the audio-input entitlement too.
codesign --force --options runtime --timestamp --sign "$id" "$app/Contents/Helpers/ffmpeg"
codesign --force --options runtime --timestamp --entitlements "$ent" --sign "$id" "$app/Contents/Helpers/airproc"
codesign --force --options runtime --timestamp --entitlements "$ent" --sign "$id" "$app"
codesign --verify --strict --deep --verbose=2 "$app"
if [ -n "${SIGN_ONLY:-}" ]; then
    ditto "$app" "$out"
    echo "Wrote $out (signed, not notarised)"
    exit 0
fi

plist="$app/Contents/Info.plist"
ver="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$plist")"
bundle="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$plist")"
cat > "$archive/Info.plist" <<EOT
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>ApplicationProperties</key><dict>
    <key>ApplicationPath</key><string>Applications/AirProc.app</string>
    <key>Architectures</key><array><string>arm64</string><string>x86_64</string></array>
    <key>CFBundleIdentifier</key><string>$bundle</string>
    <key>CFBundleShortVersionString</key><string>$ver</string>
    <key>CFBundleVersion</key><string>$ver</string>
    <key>SigningIdentity</key><string>$id</string>
    <key>Team</key><string>$team</string>
  </dict>
  <key>ArchiveVersion</key><integer>2</integer>
  <key>CreationDate</key><date>$(date -u +%Y-%m-%dT%H:%M:%SZ)</date>
  <key>Name</key><string>AirProc</string>
  <key>SchemeName</key><string>AirProc</string>
</dict></plist>
EOT
cat > "$work/export.plist" <<EOT
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>method</key><string>developer-id</string>
  <key>destination</key><string>upload</string>
  <key>teamID</key><string>$team</string>
  <key>signingStyle</key><string>manual</string>
  <key>signingCertificate</key><string>Developer ID Application</string>
</dict></plist>
EOT

echo "Uploading to Apple for notarisation..."
xcodebuild -exportArchive -archivePath "$archive" -exportOptionsPlist "$work/export.plist" \
           -exportPath "$work/upload" -allowProvisioningUpdates -quiet

# Apple usually answers in 1-15 minutes; the export succeeds once it has.
for i in $(seq 1 60); do
    if result="$(xcodebuild -exportNotarizedApp -archivePath "$archive" -exportPath "$work/notarized" 2>&1)"; then
        break
    fi
    if grep -qiE 'invalid|rejected' <<< "$result"; then echo "$result"; exit 1; fi
    [ "$i" -eq 60 ] && { echo "Apple did not finish within 30 minutes"; exit 1; }
    sleep 30
done
notarized="$work/notarized/AirProc.app"
xcrun stapler validate "$notarized"
spctl -a -t exec -vv "$notarized" 2>&1 | sed -E 's/(origin=).*/\1<signer>/'

mkdir "$work/stage"
ditto "$notarized" "$work/stage/AirProc.app"
ln -s /Applications "$work/stage/Applications"
hdiutil create -volname "AirProc" -srcfolder "$work/stage" -format UDZO -ov "$out" -quiet
hdiutil verify "$out" -quiet
echo "Wrote $out (notarised, stapled)"
