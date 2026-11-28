#!/usr/bin/env bash
# xex-extractor (2026-11-28): builds synthetic images (tools/make_test_iso.py; no game data) and runs XdvdfsTest.
# Run from the repository root: bash android/xex-extractor/test/run_tests.sh
set -euo pipefail
T=out/xex-test; rm -rf "$T"; mkdir -p "$T/classes"
SRC=android/xex-extractor
javac -d "$T/classes" $SRC/app/src/main/java/com/markita/mk9/extractor/Xdvdfs.java \
  $SRC/app/src/main/java/com/markita/mk9/extractor/Ue3ShaderScan.java $SRC/test/XdvdfsTest.java
python3 tools/make_test_iso.py "$T/xgd2.iso"
python3 -c "import sys; sys.path.insert(0,'tools'); import make_test_iso as m; open('$T/expected.xex','wb').write(m.fake_xex())"
# Other partition layouts: the same generator with another base offset.
for base in 0x00000000 0x02080000; do
  sed "s/^BASE = 0x0FD90000/BASE = $base/" tools/make_test_iso.py > "$T/mk_$base.py"
  python3 "$T/mk_$base.py" "$T/base_$base.iso"
done
patch() {  # patch <in> <out> <old> <new>: rename an entry in the image (same length)
  cp --sparse=always "$1" "$2"
  python3 - "$2" "$3" "$4" <<'PY'
import sys
p, old, new = sys.argv[1], sys.argv[2].encode(), sys.argv[3].encode()
with open(p, "r+b") as f:
    f.seek(0x0FD90000); data = f.read()
    i = data.index(old); f.seek(0x0FD90000 + i); f.write(new)
PY
}
patch "$T/xgd2.iso" "$T/upper.iso" default.xex DEFAULT.XEX
patch "$T/xgd2.iso" "$T/missing.iso" default.xex default.xey
head -c 300000 /dev/urandom > "$T/random.bin"
{ printf 'CISO'; head -c 300000 /dev/zero; } > "$T/fake.ciso"
J="java -cp $T/classes XdvdfsTest"
$J "$T/xgd2.iso" ok "$T/expected.xex"
$J "$T/base_0x00000000.iso" ok "$T/expected.xex"
$J "$T/base_0x02080000.iso" ok "$T/expected.xex"
$J "$T/upper.iso" ok "$T/expected.xex"
$J "$T/missing.iso" NOT_FOUND
$J "$T/random.bin" NOT_XBOX_ISO
$J "$T/fake.ciso" COMPRESSED
echo "XdvdfsTest: all OK"
