#!/usr/bin/env bash
# Microsoft's Linux DXC release into the layout XenosRecomp's dxc-bin and gpu.cmake expect (bin/x64/dxc-linux, lib/x64).
set -euo pipefail
D="$GITHUB_WORKSPACE/app/thirdparty/reblue-XenosRecomp/thirdparty/dxc-bin"
[ -x "$D/bin/x64/dxc-linux" ] && exit 0
T=$(mktemp -d)
gh release download v1.9.2602.24 -R microsoft/DirectXShaderCompiler -p 'linux_dxc_*.x86_64.tar.gz' -D "$T"
mkdir -p "$T/x" && tar -xzf "$T"/linux_dxc_*.tar.gz -C "$T/x"
mkdir -p "$D/bin/x64" "$D/lib/x64"
cp "$(find "$T/x" -path '*bin/dxc' -type f | head -1)" "$D/bin/x64/dxc-linux"
cp -a $(find "$T/x" -path '*lib/*.so*') "$D/lib/x64/"
chmod +x "$D/bin/x64/dxc-linux"
LD_LIBRARY_PATH="$D/lib/x64" "$D/bin/x64/dxc-linux" --version
echo "LD_LIBRARY_PATH=$D/lib/x64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" >> "$GITHUB_ENV"
