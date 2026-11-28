// android-port (2026-11-28): the XEX2 header fields the setup screen checks (tools/extract_iso.py print_xex_info).
package com.markita.mk9;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Locale;

final class XexInfo {
    int titleId;
    int mediaId;
    int version;

    String versionText() {
        return String.format(Locale.ROOT, "%d.%d.%d.%d", (version >>> 28) & 0xF, (version >>> 16) & 0xFFF,
                (version >>> 8) & 0xFF, version & 0xFF);
    }

    /** From the first bytes of default.xex (64 KB is plenty); null when it is not an XEX2 or has no execution info. */
    static XexInfo parse(byte[] head) {
        if (head.length < 0x18 || head[0] != 'X' || head[1] != 'E' || head[2] != 'X' || head[3] != '2') return null;
        ByteBuffer b = ByteBuffer.wrap(head).order(ByteOrder.BIG_ENDIAN);
        int count = b.getInt(0x14);
        if (count < 0 || count > 4096) return null;
        for (int i = 0; i < count; i++) {
            int at = 0x18 + i * 8;
            if (at + 8 > head.length) return null;
            int key = b.getInt(at);
            int value = b.getInt(at + 4);
            if (key == 0x00040006) {                     // execution info: media id, version, base version, title id
                if (value < 0 || value + 24 > head.length) return null;
                XexInfo x = new XexInfo();
                x.mediaId = b.getInt(value);
                x.version = b.getInt(value + 4);
                x.titleId = b.getInt(value + 12);
                return x;
            }
        }
        return null;
    }
}
