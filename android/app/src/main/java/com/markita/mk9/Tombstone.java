// android-port (2026-11-28): prints the tombstone Android 12+ attaches to a native crash's ApplicationExitInfo
// (system/core/debuggerd/proto/tombstone.proto) as text: signal, fault address, abort message, the crashing thread's
// registers and backtrace (rel_pc = offset in the library: llvm-symbolizer --obj=libmain.so <rel_pc>), the other
// threads' top frames and the last log lines. A small protobuf reader; unknown fields are skipped. If the bytes are not
// a tombstone proto (older Android: text), they are returned as text.
package com.markita.mk9;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

final class Tombstone {
    private Tombstone() {}

    /** One decoded field: number, wire type, varint value or bytes. */
    static final class F {
        int no, type;
        long v;
        byte[] b;
        String s() { return b == null ? "" : new String(b, StandardCharsets.UTF_8); }
    }

    static List<F> parse(byte[] d, int off, int end) {
        List<F> out = new ArrayList<>();
        int[] p = { off };
        while (p[0] < end) {
            long key = varint(d, p, end);
            F f = new F();
            f.no = (int) (key >>> 3);
            f.type = (int) (key & 7);
            switch (f.type) {
                case 0: f.v = varint(d, p, end); break;
                case 1: f.v = le(d, p[0], 8); p[0] += 8; break;
                case 5: f.v = le(d, p[0], 4); p[0] += 4; break;
                case 2: {
                    int len = (int) varint(d, p, end);
                    if (len < 0 || p[0] + len > end) throw new IllegalArgumentException("bad length");
                    f.b = new byte[len];
                    System.arraycopy(d, p[0], f.b, 0, len);
                    p[0] += len;
                    break;
                }
                default: throw new IllegalArgumentException("wire type " + f.type);
            }
            if (p[0] > end) throw new IllegalArgumentException("truncated");
            out.add(f);
        }
        return out;
    }

    static List<F> parse(byte[] d) { return parse(d, 0, d.length); }

    private static long varint(byte[] d, int[] p, int end) {
        long r = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (p[0] >= end) throw new IllegalArgumentException("truncated varint");
            int b = d[p[0]++] & 0xff;
            r |= (long) (b & 0x7f) << shift;
            if ((b & 0x80) == 0) return r;
        }
        throw new IllegalArgumentException("long varint");
    }

    private static long le(byte[] d, int o, int n) {
        long r = 0;
        for (int i = n - 1; i >= 0; i--) r = (r << 8) | (o + i < d.length ? d[o + i] & 0xff : 0);
        return r;
    }

    private static F first(List<F> fs, int no) {
        for (F f : fs) if (f.no == no) return f;
        return null;
    }

    private static String str(List<F> fs, int no) { F f = first(fs, no); return f == null ? "" : f.s(); }
    private static long num(List<F> fs, int no) { F f = first(fs, no); return f == null ? 0 : f.v; }

    static String format(byte[] data) {
        try {
            return formatProto(data);
        } catch (Throwable t) {
            String s = new String(data, StandardCharsets.UTF_8);
            if (s.contains("backtrace:") || s.contains("*** ***")) return CrashReport.tailLines(s, 400);
            return "  (tombstone not decoded: " + t + "; printable strings follow)\n" + strings(data);
        }
    }

    private static String formatProto(byte[] data) {
        List<F> t = parse(data);
        StringBuilder sb = new StringBuilder();
        long pid = num(t, 5), tid = num(t, 6);
        sb.append("  tombstone: pid ").append(pid).append(" tid ").append(tid).append(" uptime ")
          .append(num(t, 20)).append(" s, ").append(str(t, 4)).append('\n');
        List<String> cmd = new ArrayList<>();
        for (F f : t) if (f.no == 9) cmd.add(f.s());
        if (!cmd.isEmpty()) sb.append("  cmdline: ").append(String.join(" ", cmd)).append('\n');
        F sig = first(t, 10);
        if (sig != null && sig.b != null) {
            List<F> s = parse(sig.b);
            sb.append(String.format(Locale.ROOT, "  signal %d (%s), code %d (%s)", num(s, 1), str(s, 2), num(s, 3), str(s, 4)));
            if (num(s, 8) != 0) sb.append(String.format(Locale.ROOT, ", fault addr 0x%x", num(s, 9)));
            if (num(s, 5) != 0) sb.append(", from pid ").append(num(s, 7)).append(" uid ").append(num(s, 6));
            sb.append('\n');
        }
        String abort = str(t, 14);
        if (!abort.isEmpty()) sb.append("  abort message: ").append(abort).append('\n');
        for (F f : t) {
            if (f.no == 15 && f.b != null) sb.append("  cause: ").append(str(parse(f.b), 1)).append('\n');
        }
        // threads: map<uint32, Thread> = 16 -> entries {1: key, 2: Thread}
        List<List<F>> threads = new ArrayList<>();
        for (F f : t) {
            if (f.no != 16 || f.b == null) continue;
            F v = first(parse(f.b), 2);
            if (v != null && v.b != null) threads.add(parse(v.b));
        }
        for (List<F> th : threads) {
            if (num(th, 1) == tid) appendThread(sb, th, true);
        }
        for (List<F> th : threads) {
            if (num(th, 1) != tid) appendThread(sb, th, false);
        }
        // log_buffers = 18: {1 name, 2 logs {1 timestamp, 2 pid, 3 tid, 4 priority, 5 tag, 6 message}}
        for (F f : t) {
            if (f.no != 18 || f.b == null) continue;
            List<F> buf = parse(f.b);
            List<String> lines = new ArrayList<>();
            for (F m : buf) {
                if (m.no != 2 || m.b == null) continue;
                List<F> l = parse(m.b);
                lines.add(String.format(Locale.ROOT, "  %s %5d %5d %s %s: %s", str(l, 1), num(l, 2), num(l, 3),
                        "VDIWEF".charAt((int) Math.max(0, Math.min(5, num(l, 4) - 2))), str(l, 5), str(l, 6).trim()));
            }
            sb.append("  --- log buffer ").append(str(buf, 1)).append(" (last ").append(Math.min(80, lines.size())).append(") ---\n");
            for (int i = Math.max(0, lines.size() - 80); i < lines.size(); i++) sb.append(lines.get(i)).append('\n');
        }
        return sb.toString();
    }

    private static void appendThread(StringBuilder sb, List<F> th, boolean crashed) {
        sb.append(crashed ? "  >>> crashing thread " : "  thread ").append(num(th, 1)).append(" \"")
          .append(str(th, 2)).append("\"\n");
        if (crashed) {
            StringBuilder regs = new StringBuilder("   ");
            int n = 0;
            for (F f : th) {
                if (f.no != 3 || f.b == null) continue;
                List<F> r = parse(f.b);
                regs.append(String.format(Locale.ROOT, " %s %016x", str(r, 1), num(r, 2)));
                if (++n % 4 == 0) regs.append("\n   ");
            }
            sb.append(regs).append('\n');
            for (F f : th) if (f.no == 7) sb.append("    note: ").append(f.s()).append('\n');
        }
        int i = 0;
        for (F f : th) {
            if (f.no != 4 || f.b == null) continue;
            if (!crashed && i >= 6) { sb.append("    ...\n"); break; }
            List<F> fr = parse(f.b);
            String fn = str(fr, 4);
            sb.append(String.format(Locale.ROOT, "    #%02d pc %016x  %s", i, num(fr, 1), str(fr, 6)));
            if (!fn.isEmpty()) sb.append(" (").append(fn).append('+').append(num(fr, 5)).append(')');
            String bid = str(fr, 8);
            if (crashed && !bid.isEmpty()) sb.append(" (BuildId: ").append(bid).append(')');
            sb.append('\n');
            i++;
        }
    }

    private static String strings(byte[] d) {
        StringBuilder sb = new StringBuilder();
        int start = -1;
        for (int i = 0; i <= d.length && sb.length() < 60000; i++) {
            boolean pr = i < d.length && d[i] >= 0x20 && d[i] < 0x7f;
            if (pr && start < 0) start = i;
            if (!pr && start >= 0) {
                if (i - start >= 6) sb.append("  ").append(new String(d, start, i - start, StandardCharsets.US_ASCII)).append('\n');
                start = -1;
            }
        }
        return sb.toString();
    }
}
