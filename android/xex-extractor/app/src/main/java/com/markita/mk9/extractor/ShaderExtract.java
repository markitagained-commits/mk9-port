// xex-extractor (2026-11-28): the "Extract shaders" job without Android classes (the app and the host-JVM test both
// call it): every *.xxx under the disc's Asset folder (subfolders too; the whole disc when there is no Asset folder)
// through Ue3ShaderScan into one mk9_shaders.bin (ShaderPack).
package com.markita.mk9.extractor;

import java.io.IOException;
import java.io.OutputStream;
import java.util.List;

public final class ShaderExtract {
    /** MK9 (Komplete Edition, 575207FD): 1,184 packages in Asset/, 4,219,240,448 bytes (app/mk9_game_files.txt). */
    public static final int MK9_PACKAGES = 1184;
    public static final long MK9_PACKAGE_BYTES = 4_219_240_448L;

    public interface Progress { void update(long done, long total, int file, int files, String path); }

    public static final class Result {
        public int packages;
        public long packageBytes;
        public String folder;
        public Ue3ShaderScan scan;
        public ShaderPack pack;
    }

    private ShaderExtract() {}

    public static Result run(Xdvdfs fs, OutputStream out, Progress progress, String app, int windowSize)
            throws IOException, Xdvdfs.XdvdfsException {
        String folder = "Asset";
        List<Xdvdfs.PathEntry> files = fs.findFiles(folder, ".xxx");
        if (files == null || files.isEmpty()) {
            folder = "";
            files = fs.findFiles("", ".xxx");
        }
        if (files == null || files.isEmpty()) {
            throw new Xdvdfs.XdvdfsException(Xdvdfs.Kind.NOT_FOUND, "No Unreal packages (*.xxx) on this disc: is it "
                    + "Mortal Kombat Komplete Edition?");
        }
        long total = 0;
        for (Xdvdfs.PathEntry p : files) total += p.entry.size;
        Ue3ShaderScan scan = windowSize > 0 ? new Ue3ShaderScan(windowSize) : new Ue3ShaderScan();
        ShaderPack pack = new ShaderPack(out);
        long before = 0;
        for (int i = 0; i < files.size(); ++i) {
            final Xdvdfs.PathEntry p = files.get(i);
            final long base = before;
            final long sum = total;
            final int idx = i;
            final int count = files.size();
            if (progress != null) progress.update(base, sum, idx, count, p.path);
            scan.scanPackage(fs.source(p.entry), pack,
                    progress == null ? null : done -> progress.update(base + done, sum, idx, count, p.path));
            before += p.entry.size;
        }
        pack.finish(scan, total, app);
        out.flush();
        Result r = new Result();
        r.packages = files.size();
        r.packageBytes = total;
        r.folder = folder.isEmpty() ? "(whole disc)" : folder + "/";
        r.scan = scan;
        r.pack = pack;
        return r;
    }
}
