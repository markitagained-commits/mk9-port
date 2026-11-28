#!/usr/bin/env bash
# xex-extractor (2026-11-28): checks the app's Java shader scanner (Ue3ShaderScan) against the C++ one
# (shaders/tools/ue3_shader_scan.cpp) on synthetic packages (make_ue3_test_iso.py, real LZO1X from liblzo2; no game
# data), through the whole path: ISO -> mk9_shaders.bin -> tools/mk9_shaders_import.py -> {vs,ps}_<fnv64>.bin.
# Needs a JDK, a C++17 compiler (CXX, default g++) and liblzo2 (LZO_LIB or the system library).
# Run from the repository root: bash android/xex-extractor/test/run_shader_tests.sh
set -euo pipefail
T=out/shader-test; rm -rf "$T"; mkdir -p "$T/classes"
SRC=android/xex-extractor
J=$SRC/app/src/main/java/com/markita/mk9/extractor
javac -d "$T/classes" $J/Xdvdfs.java $J/Ue3ShaderScan.java $J/ShaderPack.java $J/ShaderExtract.java $SRC/test/ShaderScanTest.java
java -cp "$T/classes" ShaderScanTest unit
${CXX:-g++} -std=c++17 -O2 shaders/tools/ue3_shader_scan.cpp -o "$T/ue3_shader_scan"
python3 $SRC/test/make_ue3_test_iso.py "$T/ue3.iso" "$T/pkgs" --big
mapfile -t PKGS < "$T/pkgs/list.txt"
"$T/ue3_shader_scan" "$T/cpp" "${PKGS[@]}" | tee "$T/cpp.txt"
n=$(ls "$T/cpp" | wc -l)
[ "$n" -ge 30 ] || { echo "the synthetic packages gave only $n containers"; exit 1; }
for w in 0 64 4093 65536 1048576; do
  java -cp "$T/classes" ShaderScanTest iso "$T/ue3.iso" "$T/pack_$w.bin" $w | tee "$T/java_$w.txt"
  python3 tools/mk9_shaders_import.py "$T/pack_$w.bin" --out "$T/java_$w" | tee "$T/import_$w.txt"
  diff <(head -1 "$T/cpp.txt") <(head -1 "$T/import_$w.txt")
  diff -r "$T/cpp" "$T/java_$w"
  echo "window $w: same summary, same $n files, byte for byte"
done
ls -la "$T"/pack_0.bin
echo "ShaderScanTest: Java scanner == C++ ue3_shader_scan: all OK"
