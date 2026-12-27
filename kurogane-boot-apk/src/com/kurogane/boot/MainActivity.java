package com.kurogane.boot;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;

public class MainActivity extends Activity implements BootEngine.LogSink {
    private static final int COL_BG = 0xFF0A0A0D;
    private static final int COL_CARD = 0xFF15161C;
    private static final int COL_GOLD = 0xFFD8B064;
    private static final int COL_GOLD_DIM = 0xFF8B7346;
    private static final int COL_TEXT = 0xFFECEEF4;
    private static final int COL_SUB = 0xFF9EA3B2;
    private static final int COL_RED = 0xFFC93B3B;
    private static final int COL_GREEN = 0xFF2E8B57;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private TextView tvStatus;
    private TextView tvSources;
    private TextView tvLog;
    private ScrollView logScroll;
    private Button btnBootNow;
    private Button btnCancel;
    private Button btnTestRoot;
    private Switch swAutoBoot;
    private Button btnSettle;

    private volatile boolean countdownActive = false;
    private volatile boolean runningJob = false;
    private int countdownLeft = 0;

    private final Runnable tickRunnable = new Runnable() {
        @Override
        public void run() {
            if (!countdownActive || runningJob) return;
            if (countdownLeft <= 0) {
                countdownActive = false;
                btnCancel.setVisibility(View.GONE);
                startKexecBootNow();
                return;
            }
            tvStatus.setText("Kurogane OS を自動起動します (あと " + countdownLeft + " 秒)\n※ Wi-Fi 停止＆安全待機中");
            countdownLeft--;
            ui.postDelayed(this, 1000L);
        }
    };

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable cardBg(int color, int strokeColor, int radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(color);
        gd.setCornerRadius(dp(radiusDp));
        if (strokeColor != 0) gd.setStroke(dp(1), strokeColor);
        return gd;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED
                | WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON
                | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().setStatusBarColor(COL_BG);
        getWindow().setNavigationBarColor(COL_BG);

        buildUi();
        refreshSources();
        handleIntent(getIntent());
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        handleIntent(intent);
    }

    private void buildUi() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(COL_BG);
        root.setPadding(dp(18), dp(22), dp(18), dp(18));

        // Header
        TextView title = new TextView(this);
        title.setText("KUROGANE BOOT");
        title.setTextColor(COL_GOLD);
        title.setTextSize(26f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setLetterSpacing(0.08f);
        root.addView(title);

        TextView sub = new TextView(this);
        sub.setText("Locked-BL Persistent Launcher • Xperia XZs (602SO)");
        sub.setTextColor(COL_SUB);
        sub.setTextSize(12.5f);
        sub.setPadding(0, dp(2), 0, dp(14));
        root.addView(sub);

        // Status Card
        tvStatus = new TextView(this);
        tvStatus.setBackground(cardBg(COL_CARD, COL_GOLD_DIM, 12));
        tvStatus.setPadding(dp(16), dp(14), dp(16), dp(14));
        tvStatus.setTextColor(COL_TEXT);
        tvStatus.setTextSize(15f);
        tvStatus.setText("待機中 — ボタンまたは電源投入で Kurogane OS を起動できます");
        LinearLayout.LayoutParams lpCard = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lpCard.bottomMargin = dp(12);
        root.addView(tvStatus, lpCard);

        // Cancel button (shown prominently during auto-boot countdown)
        btnCancel = new Button(this);
        btnCancel.setText("キャンセルして Android 8.0 を使う");
        btnCancel.setTextColor(Color.WHITE);
        btnCancel.setTextSize(16f);
        btnCancel.setTypeface(Typeface.DEFAULT_BOLD);
        btnCancel.setBackground(cardBg(COL_RED, 0, 10));
        btnCancel.setVisibility(View.GONE);
        btnCancel.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                cancelCountdown("キャンセルしました（純正 Android のまま待機中）");
            }
        });
        LinearLayout.LayoutParams lpBtn = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(52));
        lpBtn.bottomMargin = dp(10);
        root.addView(btnCancel, lpBtn);

        // Primary Boot Now button
        btnBootNow = new Button(this);
        btnBootNow.setText("今すぐ Kurogane OS を起動");
        btnBootNow.setTextColor(0xFF0A0A0D);
        btnBootNow.setTextSize(16f);
        btnBootNow.setTypeface(Typeface.DEFAULT_BOLD);
        btnBootNow.setBackground(cardBg(COL_GOLD, 0, 10));
        btnBootNow.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                cancelCountdown(null);
                BootEngine.clearBootloopFlag(MainActivity.this);
                startKexecBootNow();
            }
        });
        root.addView(btnBootNow, lpBtn);

        // Settings Card
        LinearLayout setCard = new LinearLayout(this);
        setCard.setOrientation(LinearLayout.VERTICAL);
        setCard.setBackground(cardBg(COL_CARD, 0xFF282A36, 12));
        setCard.setPadding(dp(14), dp(10), dp(14), dp(10));

        LinearLayout rowAuto = new LinearLayout(this);
        rowAuto.setOrientation(LinearLayout.HORIZONTAL);
        rowAuto.setGravity(Gravity.CENTER_VERTICAL);
        TextView lblAuto = new TextView(this);
        lblAuto.setText("電源オン時に自動起動（永続化）");
        lblAuto.setTextColor(COL_TEXT);
        lblAuto.setTextSize(14.5f);
        lblAuto.setLayoutParams(new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        swAutoBoot = new Switch(this);
        swAutoBoot.setChecked(BootEngine.isAutoBootEnabled(this));
        swAutoBoot.setOnCheckedChangeListener(new android.widget.CompoundButton.OnCheckedChangeListener() {
            @Override public void onCheckedChanged(android.widget.CompoundButton buttonView, boolean isChecked) {
                BootEngine.setAutoBootEnabled(MainActivity.this, isChecked);
                appendLog("自動起動設定: " + (isChecked ? "ON" : "OFF"));
            }
        });
        rowAuto.addView(lblAuto);
        rowAuto.addView(swAutoBoot);
        setCard.addView(rowAuto);

        LinearLayout rowSettle = new LinearLayout(this);
        rowSettle.setOrientation(LinearLayout.HORIZONTAL);
        rowSettle.setGravity(Gravity.CENTER_VERTICAL);
        rowSettle.setPadding(0, dp(8), 0, 0);
        TextView lblSettle = new TextView(this);
        lblSettle.setText("自動起動カウントダウン / Wi-Fi待機");
        lblSettle.setTextColor(COL_SUB);
        lblSettle.setTextSize(13f);
        lblSettle.setLayoutParams(new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        btnSettle = new Button(this);
        updateSettleButtonLabel();
        btnSettle.setTextColor(COL_GOLD);
        btnSettle.setTextSize(13f);
        btnSettle.setBackground(cardBg(0xFF1F212B, COL_GOLD_DIM, 8));
        btnSettle.setPadding(dp(12), dp(4), dp(12), dp(4));
        btnSettle.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                int cur = BootEngine.getSettleSec(MainActivity.this);
                int next = (cur == 15) ? 20 : (cur == 20) ? 30 : (cur == 30) ? 60 : 15;
                BootEngine.setSettleSec(MainActivity.this, next);
                updateSettleButtonLabel();
            }
        });
        rowSettle.addView(lblSettle);
        rowSettle.addView(btnSettle);
        setCard.addView(rowSettle);

        LinearLayout.LayoutParams lpSet = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lpSet.bottomMargin = dp(10);
        root.addView(setCard, lpSet);

        // Customization Override Status Card
        tvSources = new TextView(this);
        tvSources.setBackground(cardBg(COL_CARD, 0xFF282A36, 12));
        tvSources.setPadding(dp(14), dp(10), dp(14), dp(10));
        tvSources.setTextColor(COL_SUB);
        tvSources.setTextSize(12f);
        tvSources.setTypeface(Typeface.MONOSPACE);
        root.addView(tvSources, lpSet);

        // Diagnostic buttons row
        LinearLayout rowDiag = new LinearLayout(this);
        rowDiag.setOrientation(LinearLayout.HORIZONTAL);
        btnTestRoot = new Button(this);
        btnTestRoot.setText("一時 root 診断テスト");
        btnTestRoot.setTextColor(COL_TEXT);
        btnTestRoot.setTextSize(13f);
        btnTestRoot.setBackground(cardBg(0xFF222531, 0xFF3A3F52, 8));
        btnTestRoot.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                runRootDiagTest();
            }
        });
        LinearLayout.LayoutParams lpHalf = new LinearLayout.LayoutParams(0, dp(42), 1f);
        lpHalf.rightMargin = dp(8);
        rowDiag.addView(btnTestRoot, lpHalf);

        Button btnRefresh = new Button(this);
        btnRefresh.setText("SD カスタム再検出");
        btnRefresh.setTextColor(COL_TEXT);
        btnRefresh.setTextSize(13f);
        btnRefresh.setBackground(cardBg(0xFF222531, 0xFF3A3F52, 8));
        btnRefresh.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                refreshSources();
                appendLog("SD/内部ストレージのカスタム構成を再スキャンしました。");
            }
        });
        rowDiag.addView(btnRefresh, new LinearLayout.LayoutParams(0, dp(42), 1f));
        root.addView(rowDiag, lpSet);

        // Log area
        logScroll = new ScrollView(this);
        logScroll.setBackground(cardBg(0xFF0E0F14, 0xFF22242E, 10));
        logScroll.setPadding(dp(10), dp(8), dp(10), dp(8));
        tvLog = new TextView(this);
        tvLog.setTextColor(0xFFB7C0D0);
        tvLog.setTextSize(11f);
        tvLog.setTypeface(Typeface.MONOSPACE);
        logScroll.addView(tvLog);
        root.addView(logScroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        setContentView(root);
    }

    private void updateSettleButtonLabel() {
        btnSettle.setText(BootEngine.getSettleSec(this) + " 秒");
    }

    private void refreshSources() {
        BootEngine.BootPlan p = BootEngine.inspectPlan();
        StringBuilder sb = new StringBuilder();
        sb.append("[カスタム読込優先順: SD/kurogane-boot > /sdcard/kurogane-boot > 内蔵]\n");
        sb.append("Ramdisk : ").append(p.ramdisk.sourceLabel).append("\n");
        sb.append("Kernel  : ").append(p.kernel.sourceLabel).append("\n");
        sb.append("DTB     : ").append(p.dtb.sourceLabel).append("\n");
        sb.append("UI Hot  : ").append(p.uiHotSwapFile != null ? p.uiHotSwapFile.getAbsolutePath() : "内蔵 (SD未配置)");
        if (p.cmdlineFile != null) {
            sb.append("\nCmdline : ").append(p.cmdlineFile.getAbsolutePath());
        }
        tvSources.setText(sb.toString());
    }

    private void handleIntent(Intent intent) {
        if (intent == null) return;
        if (intent.getBooleanExtra("test_root_now", false)) {
            runRootDiagTest();
            return;
        }
        if (intent.getBooleanExtra("boot_now", false)) {
            BootEngine.clearBootloopFlag(this);
            startKexecBootNow();
            return;
        }
        boolean fromBoot = intent.getBooleanExtra("from_boot", false);
        if (fromBoot && BootEngine.isAutoBootEnabled(this)) {
            if (BootEngine.isEscapeHatchPresent()) {
                tvStatus.setText("DISABLE_AUTOBOOT ファイルを検出したため自動起動をスキップしました");
                return;
            }
            if (BootEngine.didRecentAttemptBootloop(this)) {
                tvStatus.setText("⚠ 前回の起動が短時間で戻ったため、ブートループ防止で自動起動を一時停止しました。\n手動ボタンで再試行できます。");
                appendLog("BOOTLOOP_GUARD: paused auto-boot (<120s since last kexec attempt).");
                return;
            }
            boolean wasWifiOn = intent.getBooleanExtra("was_wifi_on", false);
            int sec = BootEngine.getSettleSec(this);
            if (wasWifiOn && sec < 45) {
                sec = 45;
                appendLog("Stock Wi-Fi が ON だったため、安全のため待機時間を 45 秒に自動延長しました。");
            }
            startCountdown(sec);
        }
    }

    private void startCountdown(int seconds) {
        countdownLeft = Math.max(5, seconds);
        countdownActive = true;
        btnCancel.setVisibility(View.VISIBLE);
        appendLog("電源投入を検知: " + countdownLeft + " 秒後に Kurogane OS を自動起動します...");
        ui.removeCallbacks(tickRunnable);
        ui.post(tickRunnable);
    }

    private void cancelCountdown(String msg) {
        countdownActive = false;
        ui.removeCallbacks(tickRunnable);
        btnCancel.setVisibility(View.GONE);
        if (msg != null) {
            tvStatus.setText(msg);
            appendLog(msg);
        }
    }

    @Override
    public void onLog(final String line) {
        android.util.Log.i(BootEngine.TAG, line);
        appendLog(line);
    }

    private final Runnable scrollBottomRunnable = new Runnable() {
        @Override public void run() {
            logScroll.fullScroll(View.FOCUS_DOWN);
        }
    };

    private void appendLog(final String line) {
        ui.post(new Runnable() {
            @Override public void run() {
                tvLog.append(line + "\n");
                logScroll.post(scrollBottomRunnable);
            }
        });
    }

    private void finishRootDiag(final boolean ok) {
        ui.post(new Runnable() {
            @Override public void run() {
                runningJob = false;
                btnBootNow.setEnabled(true);
                btnTestRoot.setEnabled(true);
                tvStatus.setText(ok ? "OK: 一時 root (su98) 正常動作！PC なしで起動可能です"
                                    : "NG: su98 テスト失敗（ログを確認してください）");
                tvStatus.setBackground(cardBg(COL_CARD, ok ? COL_GREEN : COL_RED, 12));
            }
        });
    }

    private void finishKexecInterrupted() {
        ui.post(new Runnable() {
            @Override public void run() {
                runningJob = false;
                btnBootNow.setEnabled(true);
                btnTestRoot.setEnabled(true);
                tvStatus.setText("起動が中断されました（ログを確認してください）");
            }
        });
    }

    private void runRootDiagTest() {
        if (runningJob) return;
        runningJob = true;
        btnBootNow.setEnabled(false);
        btnTestRoot.setEnabled(false);
        tvStatus.setText("su98 一時 root 診断テスト実行中...");
        new Thread(new Runnable() {
            @Override public void run() {
                boolean ok = BootEngine.testSu98Only(MainActivity.this, MainActivity.this);
                finishRootDiag(ok);
            }
        }).start();
    }

    private void startKexecBootNow() {
        if (runningJob) return;
        runningJob = true;
        btnBootNow.setEnabled(false);
        btnTestRoot.setEnabled(false);
        btnCancel.setVisibility(View.GONE);
        tvStatus.setText("Kurogane OS を起動中...（画面が暗転してから約10秒お待ちください）");
        new Thread(new Runnable() {
            @Override public void run() {
                BootEngine.executeKexecBoot(MainActivity.this, MainActivity.this);
                finishKexecInterrupted();
            }
        }).start();
    }
}
