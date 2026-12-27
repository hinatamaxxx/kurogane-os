package com.kurogane.boot;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.wifi.WifiManager;
import android.os.Environment;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.Log;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

public class BootEngine {
    public static final String TAG = "KuroganeBoot";
    private static final String PREFS = "kurogane_boot_prefs";
    private static final String KEY_AUTOBOOT = "auto_boot_enabled";
    private static final String KEY_SETTLE_SEC = "settle_sec";
    private static final String KEY_LAST_ATTEMPT_MS = "last_attempt_ms";
    private static final String KEY_LAST_ATTEMPT_UPTIME_MS = "last_attempt_uptime_ms";

    public interface LogSink {
        void onLog(String line);
    }

    public static class ResolvedArtifact {
        public final String targetName;
        public final File overrideFile;
        public final String assetName;
        public final String sourceLabel;

        public ResolvedArtifact(String targetName, File overrideFile, String assetName, String sourceLabel) {
            this.targetName = targetName;
            this.overrideFile = overrideFile;
            this.assetName = assetName;
            this.sourceLabel = sourceLabel;
        }
    }

    public static class BootPlan {
        public File sdRoot;
        public ResolvedArtifact kernel;
        public ResolvedArtifact dtb;
        public ResolvedArtifact ramdisk;
        public ResolvedArtifact modCore;
        public ResolvedArtifact modArm64;
        public File cmdlineFile;
        public File uiHotSwapFile;
    }

    public static SharedPreferences prefs(Context ctx) {
        return ctx.getApplicationContext().getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    public static boolean isAutoBootEnabled(Context ctx) {
        return prefs(ctx).getBoolean(KEY_AUTOBOOT, true);
    }

    public static void setAutoBootEnabled(Context ctx, boolean enabled) {
        prefs(ctx).edit().putBoolean(KEY_AUTOBOOT, enabled).commit();
    }

    public static int getSettleSec(Context ctx) {
        return prefs(ctx).getInt(KEY_SETTLE_SEC, 20);
    }

    public static void setSettleSec(Context ctx, int sec) {
        prefs(ctx).edit().putInt(KEY_SETTLE_SEC, sec).commit();
    }

    private static final String KEY_FAIL_STREAK = "fail_streak";

    private static File getPendingMarkerFile() {
        File sd = detectSdCardRoot();
        if (sd != null) {
            File dir = new File(sd, "kurogane-boot");
            if (!dir.exists()) dir.mkdirs();
            if (dir.isDirectory()) return new File(dir, ".boot_pending");
        }
        return null;
    }

    public static boolean didRecentAttemptBootloop(Context ctx) {
        SharedPreferences p = prefs(ctx);
        File marker = getPendingMarkerFile();
        if (marker != null && !marker.exists()) {
            if (p.getInt(KEY_FAIL_STREAK, 0) != 0) {
                p.edit().putInt(KEY_FAIL_STREAK, 0).commit();
            }
            return false;
        }
        return p.getInt(KEY_FAIL_STREAK, 0) >= 2;
    }

    public static void clearBootloopFlag(Context ctx) {
        File marker = getPendingMarkerFile();
        if (marker != null && marker.exists()) marker.delete();
        prefs(ctx).edit().putLong(KEY_LAST_ATTEMPT_MS, 0L).putInt(KEY_FAIL_STREAK, 0).commit();
    }

    private static void recordBootAttempt(Context ctx) {
        SharedPreferences p = prefs(ctx);
        int streak = p.getInt(KEY_FAIL_STREAK, 0) + 1;
        File marker = getPendingMarkerFile();
        if (marker != null) {
            try (FileOutputStream fos = new FileOutputStream(marker)) {
                fos.write(("attempt=" + streak + "\n").getBytes(StandardCharsets.UTF_8));
                fos.flush();
            } catch (Throwable ignored) {}
        }
        p.edit()
                .putInt(KEY_FAIL_STREAK, streak)
                .putLong(KEY_LAST_ATTEMPT_MS, System.currentTimeMillis())
                .putLong(KEY_LAST_ATTEMPT_UPTIME_MS, SystemClock.elapsedRealtime())
                .commit();
    }

    public static File detectSdCardRoot() {
        File storage = new File("/storage");
        File[] children = storage.listFiles();
        if (children != null) {
            for (File c : children) {
                String n = c.getName();
                if ("emulated".equals(n) || "self".equals(n)) continue;
                if (c.isDirectory() && c.canRead()) return c;
            }
        }
        return null;
    }

    public static List<File> getOverrideDirs() {
        List<File> dirs = new ArrayList<>();
        File sd = detectSdCardRoot();
        if (sd != null) dirs.add(new File(sd, "kurogane-boot"));
        File ext = Environment.getExternalStorageDirectory();
        if (ext != null) dirs.add(new File(ext, "kurogane-boot"));
        return dirs;
    }

    public static boolean isEscapeHatchPresent() {
        for (File d : getOverrideDirs()) {
            if (new File(d, "DISABLE_AUTOBOOT").exists()) return true;
        }
        File sd = detectSdCardRoot();
        if (sd != null && new File(sd, "DISABLE_AUTOBOOT").exists()) return true;
        return false;
    }

    private static ResolvedArtifact resolveOne(String targetName, String assetName, String... candidateNames) {
        File sd = detectSdCardRoot();
        String sdPrefix = (sd != null) ? sd.getAbsolutePath() : null;
        for (File dir : getOverrideDirs()) {
            if (!dir.isDirectory()) continue;
            for (String cand : candidateNames) {
                File f = new File(dir, cand);
                if (f.isFile() && f.canRead() && f.length() > 1024) {
                    boolean isSd = (sdPrefix != null && dir.getAbsolutePath().startsWith(sdPrefix));
                    String tag = isSd ? ("SD カスタム: " + dir.getName() + "/" + cand)
                                      : ("内部カスタム: " + dir.getName() + "/" + cand);
                    return new ResolvedArtifact(targetName, f, assetName, tag);
                }
            }
        }
        return new ResolvedArtifact(targetName, null, assetName, "内蔵ゴールデン (APK)");
    }

    public static BootPlan inspectPlan() {
        BootPlan p = new BootPlan();
        p.sdRoot = detectSdCardRoot();
        p.ramdisk = resolveOne("ramdisk.cpio.gz", "boot/ramdisk.bin",
                "ramdisk.cpio.gz", "ramdisk-kurogane-os.cpio.gz");
        p.kernel = resolveOne("kernel.Image", "boot/kernel.Image", "kernel.Image", "Image");
        p.dtb = resolveOne("matching.dtb", "boot/matching.dtb", "matching.dtb", "keyaki-sbm-memfix.dtb");
        p.modCore = resolveOne("kexec_mod.ko", "boot/kexec_mod.ko", "kexec_mod.ko");
        p.modArm64 = resolveOne("kexec_mod_arm64.ko", "boot/kexec_mod_arm64.ko", "kexec_mod_arm64.ko");

        for (File dir : getOverrideDirs()) {
            File cf = new File(dir, "cmdline.txt");
            if (cf.isFile() && cf.canRead() && cf.length() > 0) {
                p.cmdlineFile = cf;
                break;
            }
        }
        if (p.sdRoot != null) {
            File ui = new File(p.sdRoot, "kurogane-bin/kurogane-ui");
            if (ui.isFile()) p.uiHotSwapFile = ui;
        }
        return p;
    }

    private static void copyStream(InputStream in, File dst) throws Exception {
        File tmp = new File(dst.getAbsolutePath() + ".tmp");
        try (OutputStream out = new FileOutputStream(tmp)) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            out.flush();
        }
        if (dst.exists()) dst.delete();
        if (!tmp.renameTo(dst)) throw new Exception("rename failed: " + dst.getAbsolutePath());
    }

    private static void stageArtifact(Context ctx, File stageDir, ResolvedArtifact art, LogSink sink) throws Exception {
        File dst = new File(stageDir, art.targetName);
        if (art.overrideFile != null) {
            sink.onLog("  [OVERRIDE] " + art.targetName + " <- " + art.overrideFile.getAbsolutePath());
            try (InputStream in = new FileInputStream(art.overrideFile)) { copyStream(in, dst); }
        } else {
            sink.onLog("  [BUILT-IN] " + art.targetName + " <- APK " + art.assetName);
            try (InputStream in = ctx.getAssets().open(art.assetName)) { copyStream(in, dst); }
        }
        dst.setReadable(true, false);
    }

    private static String readExtraCmdline(File cmdlineFile) {
        if (cmdlineFile == null || !cmdlineFile.isFile()) return "";
        try (BufferedReader br = new BufferedReader(new InputStreamReader(new FileInputStream(cmdlineFile), StandardCharsets.UTF_8))) {
            String line = br.readLine();
            return (line != null) ? line.trim() : "";
        } catch (Throwable t) {
            return "";
        }
    }

    public static boolean testSu98Only(Context ctx, LogSink sink) {
        try {
            File nativeDir = new File(ctx.getApplicationInfo().nativeLibraryDir);
            File su98 = new File(nativeDir, "libkurogane_su98.so");
            sink.onLog("=== su98 一時 root 診断テスト ===");
            if (!su98.exists()) { sink.onLog("ERROR: libkurogane_su98.so missing"); return false; }
            ProcessBuilder pb = new ProcessBuilder(su98.getAbsolutePath());
            pb.redirectErrorStream(true);
            Process proc = pb.start();
            try (OutputStream stdin = proc.getOutputStream()) {
                stdin.write("echo ROOT_TEST_OK; id; getenforce; exit 0\n".getBytes(StandardCharsets.UTF_8));
                stdin.flush();
            }
            boolean gotUid0 = false;
            try (BufferedReader br = new BufferedReader(new InputStreamReader(proc.getInputStream()))) {
                String line;
                while ((line = br.readLine()) != null) {
                    sink.onLog("  " + line);
                    if (line.contains("uid=0(")) gotUid0 = true;
                }
            }
            int rc = proc.waitFor();
            sink.onLog("su98 exit=" + rc + " uid0=" + gotUid0);
            return gotUid0;
        } catch (Throwable t) {
            sink.onLog("EXCEPTION: " + t.getMessage());
            return false;
        }
    }

    public static boolean executeKexecBoot(Context ctx, LogSink sink) {
        PowerManager pm = (PowerManager) ctx.getSystemService(Context.POWER_SERVICE);
        PowerManager.WakeLock wl = null;
        try {
            if (pm != null) {
                wl = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "KuroganeBoot:KexecLock");
                wl.acquire(120_000L);
            }
            try {
                WifiManager wm = (WifiManager) ctx.getApplicationContext().getSystemService(Context.WIFI_SERVICE);
                if (wm != null && wm.isWifiEnabled()) {
                    sink.onLog("Stock Wi-Fi OFF に切替中...");
                    wm.setWifiEnabled(false);
                    Thread.sleep(3000L);
                }
            } catch (Throwable ignored) {}

            File nativeDir = new File(ctx.getApplicationInfo().nativeLibraryDir);
            File su98 = new File(nativeDir, "libkurogane_su98.so");
            File kexecBin = new File(nativeDir, "libkurogane_kexec.so");
            if (!su98.exists() || !kexecBin.exists()) {
                sink.onLog("ERROR: native su98/kexec binary missing");
                return false;
            }

            File stageDir = new File(ctx.getFilesDir(), "stage");
            if (!stageDir.exists()) stageDir.mkdirs();

            BootPlan plan = inspectPlan();
            sink.onLog("=== ブートファイルを ext4 へステージング中 ===");
            stageArtifact(ctx, stageDir, plan.modArm64, sink);
            stageArtifact(ctx, stageDir, plan.modCore, sink);
            stageArtifact(ctx, stageDir, plan.kernel, sink);
            stageArtifact(ctx, stageDir, plan.dtb, sink);
            stageArtifact(ctx, stageDir, plan.ramdisk, sink);

            String extraCmd = readExtraCmdline(plan.cmdlineFile);
            String sdir = stageDir.getAbsolutePath();
            String kexecPath = kexecBin.getAbsolutePath();
            String script = "#!/system/bin/sh\n"
                    + "set -e\n"
                    + "svc wifi disable 2>/dev/null || true\n"
                    + "sync\n"
                    + "if [ ! -c /dev/kexec ]; then\n"
                    + "  insmod \"" + sdir + "/kexec_mod_arm64.ko\" || true\n"
                    + "  insmod \"" + sdir + "/kexec_mod.ko\" || true\n"
                    + "fi\n"
                    + "i=0\n"
                    + "while [ \"$i\" -lt 10 ] && [ ! -c /dev/kexec ]; do sleep 1; i=$((i+1)); done\n"
                    + "test -c /dev/kexec\n"
                    + "BASE_CMDLINE=\"$(cat /proc/cmdline)\"\n"
                    + "echo STEP=KEXEC_LOAD_BEGIN\n"
                    + "\"" + kexecPath + "\" -l -c \"" + sdir + "/kernel.Image\" "
                    + "--initrd=\"" + sdir + "/ramdisk.cpio.gz\" "
                    + "--dtb=\"" + sdir + "/matching.dtb\" --no-checks "
                    + "--command-line=\"$BASE_CMDLINE enforcing=0 androidboot.selinux=permissive maxcpus=1 panic=5 slab_nomerge clk_ignore_unused " + extraCmd + "\"\n"
                    + "echo STEP=KEXEC_LOAD_OK\n"
                    + "for c in 1 2 3; do echo 0 > /sys/devices/system/cpu/cpu$c/online 2>/dev/null || true; done\n"
                    + "if [ -b /dev/block/mmcblk1 ]; then dd if=/dev/block/mmcblk1 of=/dev/null bs=4096 count=1 2>/dev/null || true; fi\n"
                    + "sync\n"
                    + "sleep 1\n"
                    + "echo STEP=KEXEC_EXEC_BEGIN\n"
                    + "\"" + kexecPath + "\" -e --no-ifdown\n";

            File goSh = new File(stageDir, "go.sh");
            try (FileOutputStream fos = new FileOutputStream(goSh)) {
                fos.write(script.getBytes(StandardCharsets.UTF_8));
                fos.flush();
            }
            goSh.setExecutable(true, false);
            goSh.setReadable(true, false);

            recordBootAttempt(ctx);

            sink.onLog("=== su98 + kexec 実行開始 (Kurogane OS へ切替) ===");
            ProcessBuilder pb = new ProcessBuilder(su98.getAbsolutePath());
            pb.redirectErrorStream(true);
            Process proc = pb.start();
            try (OutputStream stdin = proc.getOutputStream()) {
                stdin.write(("sh \"" + goSh.getAbsolutePath() + "\"\nexit $?\n").getBytes(StandardCharsets.UTF_8));
                stdin.flush();
            }
            try (BufferedReader br = new BufferedReader(new InputStreamReader(proc.getInputStream()))) {
                String line;
                while ((line = br.readLine()) != null) sink.onLog("  " + line);
            }
            int rc = proc.waitFor();
            sink.onLog("kexec process returned rc=" + rc);
            return false;
        } catch (Throwable t) {
            sink.onLog("ERROR: " + t.getMessage());
            return false;
        } finally {
            if (wl != null && wl.isHeld()) {
                try { wl.release(); } catch (Throwable ignored) {}
            }
        }
    }
}
