package com.pixelzero.bridge;

import android.app.Activity;
import android.app.DownloadManager;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import java.io.File;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

public class Pixel0NativeBridge {
    private static final String CHANNEL_ID = "pixel0_notifications";

    public static void showNotification(Context ctx, String id, String title, String body) {
        if (ctx == null) return;
        try {
            NotificationManager nm = (NotificationManager) ctx.getSystemService(Context.NOTIFICATION_SERVICE);
            if (nm == null) return;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                NotificationChannel ch = new NotificationChannel(
                    CHANNEL_ID, "Notifications", NotificationManager.IMPORTANCE_HIGH
                );
                nm.createNotificationChannel(ch);
            }
            Notification.Builder b = (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
                ? new Notification.Builder(ctx, CHANNEL_ID)
                : new Notification.Builder(ctx);
            b.setContentTitle(title != null ? title : "Pixel0")
             .setContentText(body != null ? body : "")
             .setSmallIcon(android.R.drawable.stat_sys_download_done)
             .setAutoCancel(true);
            int nid = (id != null) ? (id.hashCode() & 0x7FFFFFFF) : 1001;
            nm.notify(nid, b.build());
        } catch (Throwable ignored) {}
    }

    public static boolean setClipboardText(final Context ctx, final String text) {
        if (ctx == null) return false;
        final String safe = text != null ? text : "";
        Runnable task = new Runnable() {
            @Override
            public void run() {
                try {
                    ClipboardManager cm = (ClipboardManager) ctx.getSystemService(Context.CLIPBOARD_SERVICE);
                    if (cm != null) {
                        cm.setPrimaryClip(ClipData.newPlainText("pixel0", safe));
                    }
                } catch (Throwable ignored) {}
            }
        };
        if (ctx instanceof Activity) {
            ((Activity) ctx).runOnUiThread(task);
        } else {
            task.run();
        }
        return true;
    }

    public static String getClipboardText(final Context ctx) {
        if (ctx == null) return "";
        final AtomicReference<String> out = new AtomicReference<>("");
        final CountDownLatch latch = new CountDownLatch(1);
        Runnable task = new Runnable() {
            @Override
            public void run() {
                try {
                    ClipboardManager cm = (ClipboardManager) ctx.getSystemService(Context.CLIPBOARD_SERVICE);
                    if (cm != null && cm.hasPrimaryClip() && cm.getPrimaryClip() != null && cm.getPrimaryClip().getItemCount() > 0) {
                        CharSequence cs = cm.getPrimaryClip().getItemAt(0).coerceToText(ctx);
                        if (cs != null) out.set(cs.toString());
                    }
                } catch (Throwable ignored) {}
                latch.countDown();
            }
        };
        if (ctx instanceof Activity) {
            ((Activity) ctx).runOnUiThread(task);
            try { latch.await(1500, TimeUnit.MILLISECONDS); } catch (InterruptedException ignored) {}
        } else {
            task.run();
        }
        return out.get();
    }

    public static boolean openUrl(Context ctx, String url) {
        if (ctx == null || url == null || url.isEmpty()) return false;
        try {
            Intent i = new Intent(Intent.ACTION_VIEW, Uri.parse(url));
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(i);
            return true;
        } catch (Throwable ignored) {
            return false;
        }
    }

    public static boolean shareText(Context ctx, String text, String subject) {
        if (ctx == null) return false;
        try {
            Intent i = new Intent(Intent.ACTION_SEND);
            i.setType("text/plain");
            i.putExtra(Intent.EXTRA_TEXT, text != null ? text : "");
            if (subject != null && !subject.isEmpty()) i.putExtra(Intent.EXTRA_SUBJECT, subject);
            Intent chooser = Intent.createChooser(i, "Share");
            chooser.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(chooser);
            return true;
        } catch (Throwable ignored) {
            return false;
        }
    }

    public static boolean shareFile(Context ctx, String path, String mime) {
        if (ctx == null || path == null || path.isEmpty()) return false;
        File f = new File(path);
        if (!f.exists()) return false;
        try {
            Uri uri = Pixel0FileProvider.uriForPath(ctx, f.getAbsolutePath());
            String resolvedMime = (mime != null && !mime.isEmpty()) ? mime : Pixel0FileProvider.mimeForPath(f.getAbsolutePath());
            Intent i = new Intent(Intent.ACTION_SEND);
            i.setType(resolvedMime);
            i.putExtra(Intent.EXTRA_STREAM, uri);
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            Intent chooser = Intent.createChooser(i, "Share");
            chooser.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION);
            ctx.startActivity(chooser);
            return true;
        } catch (Throwable ignored) {
            return false;
        }
    }

    public static boolean openFile(Context ctx, String path) {
        if (ctx == null || path == null || path.isEmpty()) return false;
        File f = new File(path);
        if (!f.exists()) return false;
        if (f.isDirectory()) return revealInExplorer(ctx, path);
        try {
            Uri uri = Pixel0FileProvider.uriForPath(ctx, f.getAbsolutePath());
            String mime = Pixel0FileProvider.mimeForPath(f.getAbsolutePath());
            Intent view = new Intent(Intent.ACTION_VIEW);
            view.setDataAndType(uri, mime);
            view.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION);
            try {
                ctx.startActivity(view);
                return true;
            } catch (Throwable noDefault) {
                Intent chooser = Intent.createChooser(view, "Open with");
                chooser.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION);
                ctx.startActivity(chooser);
                return true;
            }
        } catch (Throwable ignored) {
            return false;
        }
    }

    public static boolean revealInExplorer(Context ctx, String path) {
        if (ctx == null || path == null || path.isEmpty()) return false;
        File f = new File(path);
        File dir = f.isDirectory() ? f : f.getParentFile();
        String dirPath = (dir != null) ? dir.getAbsolutePath() : path;

        String dlPath = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS).getAbsolutePath();
        if (dirPath.equals(dlPath) || dirPath.startsWith(dlPath + "/")) {
            try {
                Intent dl = new Intent(DownloadManager.ACTION_VIEW_DOWNLOADS);
                dl.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                ctx.startActivity(dl);
                return true;
            } catch (Throwable ignored) {}
        }

        String extRoot = Environment.getExternalStorageDirectory().getAbsolutePath();
        if (dirPath.startsWith(extRoot)) {
            String rel = dirPath.substring(extRoot.length());
            while (rel.startsWith("/")) rel = rel.substring(1);
            try {
                Uri docUri = Uri.parse("content://com.android.externalstorage.documents/document/primary%3A" + Uri.encode(rel));
                Intent viewDir = new Intent(Intent.ACTION_VIEW);
                viewDir.setDataAndType(docUri, "vnd.android.document/directory");
                viewDir.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                ctx.startActivity(viewDir);
                return true;
            } catch (Throwable ignored) {}
        }

        try {
            Intent dl = new Intent(DownloadManager.ACTION_VIEW_DOWNLOADS);
            dl.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(dl);
            return true;
        } catch (Throwable ignored) {
            return false;
        }
    }

    // uiMode: 0=EdgeToEdge, 1=Manual, 2=LeanBack, 3=Immersive, 4=ImmersiveSticky
    public static void applySystemChrome(final Context ctx, final int uiMode,
                                         final boolean showTop, final boolean showBottom,
                                         final boolean keepScreenOn) {
        if (!(ctx instanceof Activity)) return;
        final Activity act = (Activity) ctx;
        act.runOnUiThread(() -> {
            try {
                Window win = act.getWindow();
                if (win == null) return;
                if (keepScreenOn) {
                    win.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                } else {
                    win.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                }
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                    WindowManager.LayoutParams lp = win.getAttributes();
                    lp.layoutInDisplayCutoutMode =
                        (uiMode >= 2)
                            ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
                            : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_DEFAULT;
                    win.setAttributes(lp);
                }
                View decor = win.getDecorView();
                if (decor == null) return;

                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    WindowInsetsController ctrl = win.getInsetsController();
                    if (ctrl != null) {
                        if (uiMode == 2 || uiMode == 3 || uiMode == 4) {
                            ctrl.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                            ctrl.setSystemBarsBehavior(
                                uiMode == 4
                                    ? WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                                    : WindowInsetsController.BEHAVIOR_DEFAULT
                            );
                        } else if (uiMode == 1) {
                            if (showTop) ctrl.show(WindowInsets.Type.statusBars());
                            else ctrl.hide(WindowInsets.Type.statusBars());
                            if (showBottom) ctrl.show(WindowInsets.Type.navigationBars());
                            else ctrl.hide(WindowInsets.Type.navigationBars());
                        } else {
                            ctrl.show(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                        }
                    }
                } else {
                    int flags = View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                              | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                              | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION;
                    if (uiMode == 2) {
                        flags |= View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION;
                    } else if (uiMode == 3) {
                        flags |= View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                               | View.SYSTEM_UI_FLAG_IMMERSIVE;
                    } else if (uiMode == 4) {
                        flags |= View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                               | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY;
                    } else if (uiMode == 1) {
                        if (!showTop) flags |= View.SYSTEM_UI_FLAG_FULLSCREEN;
                        if (!showBottom) flags |= View.SYSTEM_UI_FLAG_HIDE_NAVIGATION;
                    }
                    decor.setSystemUiVisibility(flags);
                }
            } catch (Throwable ignored) {}
        });
    }
}
