#!/usr/bin/env bash
# Packages out/android/libmain.so into out/app-arm64.apk without Gradle: aapt2 for resources and the manifest,
# javac + d8 for SDL's and the app's Java, zipalign + apksigner with the debug key in ci/.
set -euo pipefail
source "$GITHUB_WORKSPACE/ci/env.sh"
S=$GITHUB_WORKSPACE; BT=$ANDROID_HOME/build-tools/35.0.0; JAR=$ANDROID_HOME/platforms/android-35/android.jar
W=$S/out/apkwork; rm -rf "$W"; mkdir -p "$W/res" "$W/classes" "$W/dex" "$W/lib/arm64-v8a" "$W/assets"
python3 - "$S/android/app/src/main/AndroidManifest.xml" "$W/AndroidManifest.xml" <<'PY'
import sys
s = open(sys.argv[1]).read()
tag = '<manifest xmlns:android="http://schemas.android.com/apk/res/android">'
assert tag in s
s = s.replace(tag, tag[:-1] + ' package="com.markita.mk9" android:versionCode="1" android:versionName="1.0.6-android.0">\n'
              '    <uses-sdk android:minSdkVersion="29" android:targetSdkVersion="35" />', 1)
open(sys.argv[2], 'w').write(s)
PY
"$BT/aapt2" compile --dir "$S/android/app/src/main/res" -o "$W/res/res.zip"
cp "$S/app/mk9_game_files.txt" "$S/app/mk9_android.toml" "$W/assets/"
"$BT/aapt2" link -o "$W/base.apk" -I "$JAR" --manifest "$W/AndroidManifest.xml" --java "$W/gen" -A "$W/assets" "$W/res/res.zip" \
  --min-sdk-version 29 --target-sdk-version 35 --version-code 1 --version-name 1.0.6-android.0 --no-compress-regex '\.so$'
find "$S/sdk/thirdparty/sdl3/android-project/app/src/main/java" "$S/android/app/src/main/java" "$W/gen" -name '*.java' > "$W/sources.txt"
javac -nowarn -source 17 -target 17 -encoding UTF-8 -cp "$JAR" -d "$W/classes" @"$W/sources.txt"
"$BT/d8" --release --min-api 29 --lib "$JAR" --output "$W/dex" $(find "$W/classes" -name '*.class')
"$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" --strip-unneeded -o "$W/lib/arm64-v8a/libmain.so" "$B/libmain.so"
cd "$W"; cp base.apk unaligned.apk
zip -q -j unaligned.apk dex/classes*.dex
zip -q -0 unaligned.apk lib/arm64-v8a/libmain.so
"$BT/zipalign" -f -P 16 4 unaligned.apk aligned.apk
"$BT/apksigner" sign --ks "$S/ci/debug.jks" --ks-key-alias mk9 --ks-pass "file:$S/ci/debug.pass" --out "$S/out/app-arm64.apk" aligned.apk
"$BT/apksigner" verify --verbose "$S/out/app-arm64.apk" | head -5
"$BT/zipalign" -c -P 16 4 "$S/out/app-arm64.apk" && echo "zipalign ok (16 KB pages)"
ls -la "$S/out/app-arm64.apk"
