package org.arkmodloader.bridge;

import android.app.Activity;
import android.content.Context;
import android.content.res.AssetManager;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Rect;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.PixelCopy;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.inputmethod.InputMethodManager;
import android.webkit.ConsoleMessage;
import android.webkit.JavascriptInterface;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Sandboxed offline Android WebView host packaged alongside ArkPlatformBridge
 * into classesN.dex with zero AndroidManifest.xml modifications.
 */
public final class ArkWebViewBridge {
    private static final String TAG = "ArkWebViewBridge";
    private static final String VIRTUAL_HOST = "ark-mod.invalid";
    private static final int MODE_MODAL = 0;
    private static final int MODE_FULLSCREEN = 1;
    private static final int MODE_PANEL = 2;
    private static final int MODE_SCENE = 3;
    private static final int MODE_HYBRID_SCENE = 4;
    private static final int MAX_APK_MEDIA_BYTES = 16 * 1024 * 1024;

    private static final Handler MAIN_HANDLER = new Handler(Looper.getMainLooper());
    private static final ExecutorService SNAPSHOT_IO = Executors.newSingleThreadExecutor();
    private static final ConcurrentHashMap<Long, ViewSlot> sViews = new ConcurrentHashMap<>();
    private static final CopyOnWriteArrayList<Long> sOrder = new CopyOnWriteArrayList<>();

    private static final class ArkScrimLayout extends FrameLayout {
        volatile boolean touchEnabled = true;

        ArkScrimLayout(Context ctx) {
            super(ctx);
        }

        @Override
        public boolean onInterceptTouchEvent(MotionEvent ev) {
            if (!touchEnabled) return false;
            return super.onInterceptTouchEvent(ev);
        }

        @Override
        public boolean dispatchTouchEvent(MotionEvent ev) {
            if (!touchEnabled) return false;
            return super.dispatchTouchEvent(ev);
        }
    }

    private static final class ViewSlot {
        final long handle;
        final String ownerModId;
        final String entryUrl;
        final String bootstrapJs;
        final boolean closeOnBack;
        final boolean transparent;
        boolean consumeTouches;
        ArkScrimLayout scrim;
        WebView webView;
        boolean revealed;
        boolean revealedEventSent;
        volatile boolean desiredVisible;
        volatile boolean closed;

        ViewSlot(long handle, String ownerModId, String entryUrl, String bootstrapJs,
                 boolean closeOnBack, boolean transparent, boolean initiallyHidden) {
            this.handle = handle;
            this.ownerModId = ownerModId;
            this.entryUrl = entryUrl;
            this.bootstrapJs = bootstrapJs;
            this.closeOnBack = closeOnBack;
            this.transparent = transparent;
            this.desiredVisible = !initiallyHidden;
        }
    }

    private static native Object[] nativeResolveAsset(long handle, String url);
    private static native void nativeOnWebMessage(long handle, String rawJson);
    private static native void nativeOnClosed(long handle, String reason);
    private static native void nativeOnBackPressed(long handle);
    private static native void nativeOnRenderProcessGone(long handle, boolean didCrash);
    private static native void nativeOnSnapshotCaptured(long handle, long reqId, boolean ok, String pathOrError,
                                                        int width, int height);

    private ArkWebViewBridge() {}

    public static boolean hasOpenViews() {
        return !sOrder.isEmpty();
    }

    public static boolean hasVisibleViews() {
        for (int i = sOrder.size() - 1; i >= 0; i--) {
            Long h = sOrder.get(i);
            if (h == null) continue;
            ViewSlot slot = sViews.get(h);
            if (slot != null && !slot.closed && slot.desiredVisible) {
                return true;
            }
        }
        return false;
    }

    public static boolean handleBackKey() {
        for (int i = sOrder.size() - 1; i >= 0; i--) {
            Long topHandle = sOrder.get(i);
            if (topHandle == null) continue;
            ViewSlot slot = sViews.get(topHandle);
            if (slot == null || slot.closed || !slot.desiredVisible) continue;
            try {
                nativeOnBackPressed(topHandle);
            } catch (UnsatisfiedLinkError ignored) {}
            return true;
        }
        return false;
    }

    public static boolean open(final long handle,
                               final String ownerModId,
                               final String rawEntryUrl,
                               final String title,
                               final String bootstrapJs,
                               final int mode,
                               final float widthRatio,
                               final float heightRatio,
                               final boolean transparent,
                               final boolean backdropDismiss,
                               final boolean closeOnBack) {
        return open(handle, ownerModId, rawEntryUrl, title, bootstrapJs, mode,
                widthRatio, heightRatio, transparent, backdropDismiss, closeOnBack, false);
    }

    public static boolean open(final long handle,
                               final String ownerModId,
                               final String rawEntryUrl,
                               final String title,
                               final String bootstrapJs,
                               final int mode,
                               final float widthRatio,
                               final float heightRatio,
                               final boolean transparent,
                               final boolean backdropDismiss,
                               final boolean closeOnBack,
                               final boolean initiallyHidden) {
        final Activity a = ArkPlatformBridge.currentActivity();
        if (a == null || a.isFinishing() || a.isDestroyed()) {
            return false;
        }
        final String entryUrl = toAndroidVirtualUrl(rawEntryUrl, ownerModId);
        final ViewSlot slot = new ViewSlot(handle, ownerModId == null ? "" : ownerModId,
                entryUrl, bootstrapJs == null ? "" : bootstrapJs, closeOnBack, transparent, initiallyHidden);
        sViews.put(handle, slot);
        sOrder.remove(handle);
        sOrder.add(handle);

        a.runOnUiThread(() -> {
            if (slot.closed || sViews.get(handle) != slot || a.isFinishing() || a.isDestroyed()) {
                cleanupSlot(handle, "activity_destroyed", false);
                return;
            }
            try {
                ViewGroup root = (ViewGroup) a.findViewById(android.R.id.content);
                if (root == null) {
                    cleanupSlot(handle, "missing_content_view", false);
                    return;
                }

                ArkScrimLayout scrim = new ArkScrimLayout(a);
                // Keep the previous page painted while this page loads. When initiallyHidden is
                // false, the scrim still consumes touches; when initiallyHidden is true, touches
                // pass straight through to Cocos while Chromium lays out and renders offscreen.
                scrim.setAlpha(0f);
                scrim.setVisibility(View.VISIBLE);
                scrim.setLayoutParams(new FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.MATCH_PARENT));

                final boolean isCard = (mode == MODE_MODAL || mode == MODE_PANEL);
                if (transparent && !isCard) {
                    scrim.setBackgroundColor(Color.TRANSPARENT);
                } else if (isCard) {
                    scrim.setBackgroundColor(Color.argb(156, 10, 8, 20));
                } else {
                    scrim.setBackgroundColor(Color.rgb(14, 12, 24));
                }

                // Consume background touches on modal/fullscreen/scene surfaces so underlying Cocos UI does not fire.
                // Only MODE_HYBRID_SCENE with transparent=true lets touches pass through to Cocos underneath.
                slot.consumeTouches = (isCard || mode == MODE_FULLSCREEN || mode == MODE_SCENE || !transparent);
                final boolean activeTouch = slot.desiredVisible;
                scrim.touchEnabled = activeTouch;
                scrim.setClickable(activeTouch && slot.consumeTouches);
                scrim.setFocusable(activeTouch);
                scrim.setFocusableInTouchMode(activeTouch);
                if (backdropDismiss && isCard) {
                    scrim.setOnClickListener(v -> closeInternal(handle, "backdrop_dismiss", true));
                }

                WebView webView = new WebView(a);
                configureWebViewSettings(webView.getSettings());
                webView.setOverScrollMode(View.OVER_SCROLL_NEVER);
                webView.setHorizontalScrollBarEnabled(false);
                webView.setVerticalScrollBarEnabled(true);
                final int solidBg = isCard ? Color.rgb(58, 41, 74) : Color.rgb(18, 16, 30);
                webView.setBackgroundColor(transparent ? Color.TRANSPARENT : solidBg);
                // Scrim owns overall surface opacity so offscreen webView.draw(canvas) renders cleanly.
                webView.setAlpha(1f);

                webView.addJavascriptInterface(new Object() {
                    @JavascriptInterface
                    public void postMessage(final String json) {
                        if (json == null || json.isEmpty() || slot.closed) return;
                        try {
                            org.json.JSONObject obj = new org.json.JSONObject(json);
                            if ("ready".equals(obj.optString("type", ""))) {
                                MAIN_HANDLER.post(() -> revealSlot(slot));
                            }
                        } catch (Throwable ignored) {}
                        try {
                            nativeOnWebMessage(handle, json);
                        } catch (UnsatisfiedLinkError ignored) {}
                    }
                }, "_arkNativeBridge");

                webView.setWebChromeClient(new WebChromeClient() {
                    @Override
                    public boolean onConsoleMessage(ConsoleMessage cm) {
                        if (cm != null && cm.messageLevel() == ConsoleMessage.MessageLevel.ERROR) {
                            Log.w(TAG, "[" + slot.ownerModId + "] JS: " + cm.message());
                        }
                        return true;
                    }
                });

                webView.setWebViewClient(new WebViewClient() {
                    @Override
                    public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                        // Strict offline lock: reject all external navigations and custom schemes.
                        return true;
                    }

                    @Override
                    @SuppressWarnings("deprecation")
                    public boolean shouldOverrideUrlLoading(WebView view, String url) {
                        return true;
                    }

                    @Override
                    public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request) {
                        Uri uri = request != null ? request.getUrl() : null;
                        String url = uri != null ? uri.toString() : "";
                        return interceptOfflineRequest(slot, url);
                    }

                    @Override
                    public void onPageStarted(WebView view, String url, android.graphics.Bitmap favicon) {
                        injectBootstrap(view, slot.bootstrapJs);
                    }

                    @Override
                    public void onPageFinished(WebView view, String url) {
                        injectBootstrap(view, slot.bootstrapJs);
                        MAIN_HANDLER.postDelayed(() -> revealSlot(slot), 350L);
                    }

                    @Override
                    public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
                        final boolean crashed = Build.VERSION.SDK_INT >= 26 && detail != null && detail.didCrash();
                        Log.w(TAG, "WebView render process gone for mod=" + slot.ownerModId + " crashed=" + crashed);
                        slot.closed = true;
                        detachSlotUi(slot);
                        sViews.remove(handle);
                        sOrder.remove(handle);
                        restoreImmersiveIfEmpty(a);
                        try {
                            nativeOnRenderProcessGone(handle, crashed);
                        } catch (UnsatisfiedLinkError ignored) {}
                        return true; // Returning true keeps the host game process alive!
                    }
                });

                FrameLayout.LayoutParams lp;
                if (isCard) {
                    int rootW = root.getWidth();
                    int rootH = root.getHeight();
                    if (rootW <= 1 || rootH <= 1) {
                        rootW = a.getResources().getDisplayMetrics().widthPixels;
                        rootH = a.getResources().getDisplayMetrics().heightPixels;
                    }
                    int cardW = Math.max(240, Math.round(rootW * Math.max(0.25f, Math.min(1.0f, widthRatio))));
                    int cardH = Math.max(180, Math.round(rootH * Math.max(0.25f, Math.min(1.0f, heightRatio))));
                    lp = new FrameLayout.LayoutParams(cardW, cardH, Gravity.CENTER);

                    FrameLayout cardShell = new FrameLayout(a);
                    float density = a.getResources().getDisplayMetrics().density;
                    GradientDrawable bg = new GradientDrawable();
                    bg.setColor(transparent ? Color.TRANSPARENT : Color.rgb(58, 41, 74));
                    bg.setCornerRadius(12f * density);
                    if (!transparent) {
                        bg.setStroke(Math.max(1, Math.round(1f * density)), Color.argb(170, 112, 86, 138));
                    }
                    cardShell.setBackground(bg);
                    cardShell.setClipToOutline(!transparent);
                    cardShell.setElevation(transparent ? 0f : (16f * density));
                    cardShell.addView(webView, new FrameLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT,
                            ViewGroup.LayoutParams.MATCH_PARENT));
                    scrim.addView(cardShell, lp);
                } else {
                    lp = new FrameLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT,
                            ViewGroup.LayoutParams.MATCH_PARENT);
                    scrim.addView(webView, lp);
                }

                slot.scrim = scrim;
                slot.webView = webView;
                root.addView(scrim);
                webView.loadUrl(slot.entryUrl);
                // onPageFinished/ready reveal the whole surface together. Allow
                // slow devices enough time to avoid flashing an empty card.
                MAIN_HANDLER.postDelayed(() -> revealSlot(slot), 5000L);
            } catch (Throwable t) {
                Log.e(TAG, "Failed creating Android WebView", t);
                cleanupSlot(handle, "webview_init_failed", true);
            }
        });
        return true;
    }

    public static void close(final long handle) {
        closeInternal(handle, "closed", false);
    }

    public static void setVisible(final long handle, final boolean visible) {
        final ViewSlot slot = sViews.get(handle);
        if (slot == null) return;
        slot.desiredVisible = visible;
        MAIN_HANDLER.post(() -> {
            if (slot.closed || sViews.get(handle) != slot) return;
            if (slot.scrim != null) {
                // Keep View.VISIBLE so Chromium retains full layout & paint state while hidden.
                slot.scrim.setVisibility(View.VISIBLE);
                slot.scrim.touchEnabled = visible;
                slot.scrim.setClickable(visible && slot.consumeTouches);
                slot.scrim.setFocusable(visible);
                slot.scrim.setFocusableInTouchMode(visible);
                slot.scrim.setAlpha((visible && slot.revealed) ? 1f : 0f);
                if (visible && slot.revealed) {
                    slot.scrim.invalidate();
                    if (slot.webView != null) slot.webView.invalidate();
                    emitRevealedOnce(slot);
                }
            }
            if (!visible) {
                Activity a = ArkPlatformBridge.currentActivity();
                if (a != null) {
                    hideSoftKeyboard(a, slot.webView);
                    restoreImmersive(a);
                }
            }
        });
    }

    public static boolean captureSnapshot(final long handle,
                                          final long reqId,
                                          final String format,
                                          final int quality,
                                          final float scale) {
        final ViewSlot slot = sViews.get(handle);
        if (slot == null || slot.closed) return false;
        MAIN_HANDLER.post(() -> {
            if (slot.closed || sViews.get(handle) != slot || slot.webView == null) {
                notifySnapshotCaptured(handle, reqId, false, "webview_closed", 0, 0);
                return;
            }
            final Activity a = ArkPlatformBridge.currentActivity();
            if (a == null || a.isFinishing() || a.isDestroyed()) {
                notifySnapshotCaptured(handle, reqId, false, "activity_unavailable", 0, 0);
                return;
            }
            final WebView wv = slot.webView;
            final int vw = wv.getWidth();
            final int vh = wv.getHeight();
            if (vw <= 1 || vh <= 1) {
                notifySnapshotCaptured(handle, reqId, false, "webview_not_laid_out", 0, 0);
                return;
            }
            final float clampedScale = Math.max(0.25f, Math.min(1.0f, scale));
            final int bw = Math.max(1, Math.round(vw * clampedScale));
            final int bh = Math.max(1, Math.round(vh * clampedScale));
            final File cacheDir = a.getCacheDir();
            if (cacheDir == null) {
                notifySnapshotCaptured(handle, reqId, false, "cache_dir_unavailable", 0, 0);
                return;
            }
            final String cleanFmt = (format != null && "png".equalsIgnoreCase(format)) ? "png" : "jpg";
            final int cleanQuality = Math.max(1, Math.min(100, quality));

            final boolean onScreen = slot.desiredVisible
                    && slot.scrim != null
                    && slot.scrim.getAlpha() >= 0.99f
                    && wv.isAttachedToWindow();

            if (onScreen && Build.VERSION.SDK_INT >= 26 && a.getWindow() != null) {
                try {
                    Window w = a.getWindow();
                    View decor = w.getDecorView();
                    int[] loc = new int[2];
                    wv.getLocationInWindow(loc);
                    int left = Math.max(0, loc[0]);
                    int top = Math.max(0, loc[1]);
                    int right = Math.min(decor != null ? decor.getWidth() : (loc[0] + vw), loc[0] + vw);
                    int bottom = Math.min(decor != null ? decor.getHeight() : (loc[1] + vh), loc[1] + vh);
                    if (right > left && bottom > top) {
                        Rect srcRect = new Rect(left, top, right, bottom);
                        final Bitmap bmp = Bitmap.createBitmap(bw, bh, Bitmap.Config.ARGB_8888);
                        PixelCopy.request(w, srcRect, bmp, copyResult -> {
                            if (copyResult == PixelCopy.SUCCESS) {
                                encodeSnapshotAsync(handle, reqId, cacheDir, bmp, cleanFmt, cleanQuality);
                            } else {
                                bmp.recycle();
                                captureSoftwareAfterCommit(slot, handle, reqId, cacheDir, bw, bh, cleanFmt, cleanQuality);
                            }
                        }, MAIN_HANDLER);
                        return;
                    }
                } catch (Throwable ignored) {}
            }
            captureSoftwareAfterCommit(slot, handle, reqId, cacheDir, bw, bh, cleanFmt, cleanQuality);
        });
        return true;
    }

    private static void captureSoftwareAfterCommit(final ViewSlot slot,
                                                   final long handle,
                                                   final long reqId,
                                                   final File cacheDir,
                                                   final int bw,
                                                   final int bh,
                                                   final String format,
                                                   final int quality) {
        final Runnable doDraw = () -> {
            if (slot.closed || sViews.get(handle) != slot || slot.webView == null) {
                notifySnapshotCaptured(handle, reqId, false, "webview_closed", 0, 0);
                return;
            }
            final WebView wv = slot.webView;
            final int vw = wv.getWidth();
            final int vh = wv.getHeight();
            if (vw <= 1 || vh <= 1) {
                notifySnapshotCaptured(handle, reqId, false, "webview_not_laid_out", 0, 0);
                return;
            }
            try {
                final Bitmap bmp = Bitmap.createBitmap(bw, bh, Bitmap.Config.ARGB_8888);
                Canvas canvas = new Canvas(bmp);
                if (bw != vw || bh != vh) {
                    canvas.scale((float) bw / (float) vw, (float) bh / (float) vh);
                }
                canvas.translate(-wv.getScrollX(), -wv.getScrollY());
                wv.draw(canvas);
                encodeSnapshotAsync(handle, reqId, cacheDir, bmp, format, quality);
            } catch (Throwable t) {
                Log.w(TAG, "Software WebView snapshot draw failed", t);
                notifySnapshotCaptured(handle, reqId, false, "snapshot_draw_failed", 0, 0);
            }
        };

        if (Build.VERSION.SDK_INT >= 23 && slot.webView != null) {
            final AtomicBoolean fired = new AtomicBoolean(false);
            try {
                slot.webView.postVisualStateCallback(reqId, new WebView.VisualStateCallback() {
                    @Override
                    public void onComplete(long requestId) {
                        if (fired.compareAndSet(false, true)) {
                            MAIN_HANDLER.post(doDraw);
                        }
                    }
                });
                MAIN_HANDLER.postDelayed(() -> {
                    if (fired.compareAndSet(false, true)) {
                        doDraw.run();
                    }
                }, 120L);
                return;
            } catch (Throwable ignored) {}
        }
        doDraw.run();
    }

    private static void encodeSnapshotAsync(final long handle,
                                            final long reqId,
                                            final File cacheDir,
                                            final Bitmap bmp,
                                            final String format,
                                            final int quality) {
        SNAPSHOT_IO.execute(() -> {
            try {
                final boolean isPng = "png".equalsIgnoreCase(format);
                final String ext = isPng ? "png" : "jpg";
                final File out = new File(cacheDir, "ark_wv_snap_" + handle + "_" + reqId + "." + ext);
                final int w = bmp.getWidth();
                final int h = bmp.getHeight();
                try (FileOutputStream fos = new FileOutputStream(out)) {
                    boolean ok = bmp.compress(
                            isPng ? Bitmap.CompressFormat.PNG : Bitmap.CompressFormat.JPEG,
                            isPng ? 100 : quality,
                            fos);
                    fos.flush();
                    if (!ok) {
                        //noinspection ResultOfMethodCallIgnored
                        out.delete();
                        notifySnapshotCaptured(handle, reqId, false, "snapshot_encode_failed", 0, 0);
                        return;
                    }
                }
                notifySnapshotCaptured(handle, reqId, true, out.getAbsolutePath(), w, h);
            } catch (Throwable t) {
                Log.w(TAG, "WebView snapshot write failed", t);
                notifySnapshotCaptured(handle, reqId, false, "snapshot_write_failed", 0, 0);
            } finally {
                try {
                    bmp.recycle();
                } catch (Throwable ignored) {}
            }
        });
    }

    private static void notifySnapshotCaptured(long handle, long reqId, boolean ok,
                                               String pathOrError, int width, int height) {
        try {
            nativeOnSnapshotCaptured(handle, reqId, ok, pathOrError == null ? "" : pathOrError, width, height);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    public static void deleteSnapshotFile(final String path) {
        if (path == null || path.isEmpty()) return;
        final Activity a = ArkPlatformBridge.currentActivity();
        if (a == null) return;
        final File cacheDir = a.getCacheDir();
        if (cacheDir == null) return;
        SNAPSHOT_IO.execute(() -> {
            try {
                File target = new File(path);
                String name = target.getName();
                if (!name.startsWith("ark_wv_snap_")) return;
                String cacheCanon = cacheDir.getCanonicalPath();
                String targetCanon = target.getCanonicalPath();
                String prefix = cacheCanon.endsWith(File.separator) ? cacheCanon : (cacheCanon + File.separator);
                if (!targetCanon.startsWith(prefix)) return;
                //noinspection ResultOfMethodCallIgnored
                target.delete();
            } catch (Throwable ignored) {}
        });
    }

    public static void setPaused(final long handle, final boolean paused) {
        final ViewSlot slot = sViews.get(handle);
        if (slot == null) return;
        MAIN_HANDLER.post(() -> {
            if (slot.webView == null) return;
            try {
                if (paused) {
                    slot.webView.onPause();
                } else {
                    slot.webView.onResume();
                }
            } catch (Throwable ignored) {}
        });
    }

    public static void evalJs(final long handle, final String jsCode) {
        if (jsCode == null || jsCode.isEmpty()) return;
        final ViewSlot slot = sViews.get(handle);
        if (slot == null) return;
        MAIN_HANDLER.post(() -> {
            if (slot.webView != null) {
                try {
                    slot.webView.evaluateJavascript(jsCode, null);
                } catch (Throwable ignored) {}
            }
        });
    }

    public static void reload(final long handle) {
        final ViewSlot slot = sViews.get(handle);
        if (slot == null) return;
        MAIN_HANDLER.post(() -> {
            if (slot.webView != null) {
                try {
                    slot.webView.loadUrl(slot.entryUrl);
                } catch (Throwable ignored) {}
            }
        });
    }

    private static byte[] readConfinedFileBytes(final File root, final String cleanRel) {
        if (root == null) return null;
        try {
            File cand = new File(root, cleanRel);
            if (!cand.isFile() || !cand.canRead()) return null;
            String rootCanon = root.getCanonicalPath();
            String candCanon = cand.getCanonicalPath();
            String prefix = rootCanon.endsWith(File.separator) ? rootCanon : (rootCanon + File.separator);
            if (!candCanon.startsWith(prefix)) return null;
            long len = cand.length();
            if (len <= 0 || len > MAX_APK_MEDIA_BYTES) return null;
            try (InputStream in = new FileInputStream(cand);
                 ByteArrayOutputStream out = new ByteArrayOutputStream((int) Math.min(len, 65536L))) {
                byte[] buf = new byte[32768];
                int n;
                int total = 0;
                while ((n = in.read(buf)) != -1) {
                    total += n;
                    if (total > MAX_APK_MEDIA_BYTES) return null;
                    out.write(buf, 0, n);
                }
                return out.toByteArray();
            }
        } catch (Throwable ignored) {
            return null;
        }
    }

    public static byte[] readApkAssetBytes(final String relPath) {
        Activity a = ArkPlatformBridge.currentActivity();
        if (a == null || relPath == null || relPath.isEmpty()) return null;
        String clean = relPath.replace('\\', '/');
        while (clean.startsWith("/")) clean = clean.substring(1);
        if (clean.contains("..") || clean.indexOf('\0') >= 0) return null;

        // Probe Arcaea 7.x extracted content bundle roots (cb/active, cb) before APK assets.
        // Never fall back to bare filesDir / externalFilesDir so /_ark/vfs/ cannot read arbitrary app data.
        try {
            File filesDir = a.getFilesDir();
            if (filesDir != null) {
                byte[] b = readConfinedFileBytes(new File(filesDir, "cb/active"), clean);
                if (b != null) return b;
                b = readConfinedFileBytes(new File(filesDir, "cb"), clean);
                if (b != null) return b;
            }
            File extFilesDir = a.getExternalFilesDir(null);
            if (extFilesDir != null) {
                byte[] b = readConfinedFileBytes(new File(extFilesDir, "cb/active"), clean);
                if (b != null) return b;
            }
        } catch (Throwable ignored) {}

        try {
            AssetManager am = a.getAssets();
            try (InputStream in = am.open(clean);
                 ByteArrayOutputStream out = new ByteArrayOutputStream()) {
                byte[] buf = new byte[32768];
                int n;
                int total = 0;
                while ((n = in.read(buf)) != -1) {
                    total += n;
                    if (total > MAX_APK_MEDIA_BYTES) return null;
                    out.write(buf, 0, n);
                }
                return out.toByteArray();
            }
        } catch (Throwable ignored) {
            return null;
        }
    }

    private static void closeInternal(final long handle, final String reason, final boolean notifyNative) {
        ViewSlot immediate = sViews.get(handle);
        if (immediate != null) immediate.closed = true;
        MAIN_HANDLER.post(() -> cleanupSlot(handle, reason, notifyNative));
    }

    private static void cleanupSlot(final long handle, final String reason, final boolean notifyNative) {
        ViewSlot slot = sViews.remove(handle);
        sOrder.remove(handle);
        Activity a = ArkPlatformBridge.currentActivity();
        if (slot != null) {
            slot.closed = true;
            if (a != null) hideSoftKeyboard(a, slot.webView);
            detachSlotUi(slot);
        }
        if (a != null) restoreImmersiveIfEmpty(a);
        if (notifyNative) {
            try {
                nativeOnClosed(handle, reason == null ? "closed" : reason);
            } catch (UnsatisfiedLinkError ignored) {}
        }
    }

    private static void detachSlotUi(ViewSlot slot) {
        try {
            if (slot.webView != null) {
                slot.webView.stopLoading();
                slot.webView.removeJavascriptInterface("_arkNativeBridge");
                slot.webView.loadUrl("about:blank");
                slot.webView.clearHistory();
                slot.webView.removeAllViews();
                if (slot.webView.getParent() instanceof ViewGroup) {
                    ((ViewGroup) slot.webView.getParent()).removeView(slot.webView);
                }
                slot.webView.destroy();
                slot.webView = null;
            }
            if (slot.scrim != null) {
                if (slot.scrim.getParent() instanceof ViewGroup) {
                    ((ViewGroup) slot.scrim.getParent()).removeView(slot.scrim);
                }
                slot.scrim = null;
            }
        } catch (Throwable ignored) {}
    }

    private static void emitRevealedOnce(final ViewSlot slot) {
        if (slot == null || slot.closed || slot.revealedEventSent || !slot.desiredVisible || !slot.revealed ||
            sViews.get(slot.handle) != slot || slot.webView == null) {
            return;
        }
        slot.revealedEventSent = true;
        final WebView wv = slot.webView;
        final Runnable emitRevealed = () -> {
            if (sViews.get(slot.handle) != slot || slot.webView == null) return;
            try {
                slot.webView.evaluateJavascript(
                        "window.__arkWebReceive && window.__arkWebReceive({type:'event',event:'ark:revealed',payload:{}});",
                        null);
            } catch (Throwable ignored) {}
        };
        final Runnable scheduleRevealedAfterDisplay = () -> {
            if (sViews.get(slot.handle) != slot || slot.webView == null) return;
            wv.postOnAnimation(() -> MAIN_HANDLER.postDelayed(emitRevealed, 55L));
        };
        if (Build.VERSION.SDK_INT >= 23) {
            final AtomicBoolean fired = new AtomicBoolean(false);
            try {
                wv.postVisualStateCallback(slot.handle, new WebView.VisualStateCallback() {
                    @Override
                    public void onComplete(long requestId) {
                        if (fired.compareAndSet(false, true)) {
                            MAIN_HANDLER.post(scheduleRevealedAfterDisplay);
                        }
                    }
                });
                MAIN_HANDLER.postDelayed(() -> {
                    if (fired.compareAndSet(false, true)) {
                        scheduleRevealedAfterDisplay.run();
                    }
                }, 180L);
            } catch (Throwable ignored) {
                MAIN_HANDLER.postDelayed(scheduleRevealedAfterDisplay, 40L);
            }
        } else {
            MAIN_HANDLER.postDelayed(scheduleRevealedAfterDisplay, 40L);
        }
    }

    private static void revealSlot(ViewSlot slot) {
        if (slot == null || sViews.get(slot.handle) != slot || slot.revealed || slot.webView == null) return;
        slot.revealed = true;
        final WebView wv = slot.webView;
        wv.setAlpha(1f);
        if (slot.desiredVisible) {
            if (slot.scrim != null) {
                slot.scrim.setAlpha(1f);
                slot.scrim.touchEnabled = true;
                slot.scrim.setClickable(slot.consumeTouches);
                slot.scrim.setFocusable(true);
                slot.scrim.setFocusableInTouchMode(true);
            }
            wv.invalidate();
            emitRevealedOnce(slot);
        }
    }

    private static void injectBootstrap(WebView view, String bootstrapJs) {
        if (view != null && bootstrapJs != null && !bootstrapJs.isEmpty()) {
            try {
                view.evaluateJavascript(bootstrapJs, null);
            } catch (Throwable ignored) {}
        }
    }

    @SuppressWarnings("deprecation")
    private static void configureWebViewSettings(WebSettings s) {
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(false);
        s.setDatabaseEnabled(false);
        s.setAllowFileAccess(false);
        s.setAllowContentAccess(false);
        s.setAllowFileAccessFromFileURLs(false);
        s.setAllowUniversalAccessFromFileURLs(false);
        s.setGeolocationEnabled(false);
        s.setSupportMultipleWindows(false);
        s.setJavaScriptCanOpenWindowsAutomatically(false);
        s.setCacheMode(WebSettings.LOAD_NO_CACHE);
        s.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        s.setUseWideViewPort(true);
        s.setLoadWithOverviewMode(true);
        s.setSupportZoom(false);
        s.setBuiltInZoomControls(false);
        s.setDisplayZoomControls(false);
        s.setMediaPlaybackRequiresUserGesture(false);
        if (Build.VERSION.SDK_INT >= 26) {
            s.setSafeBrowsingEnabled(false);
        }
    }

    private static String toAndroidVirtualUrl(String rawEntryUrl, String ownerModId) {
        if (rawEntryUrl != null && rawEntryUrl.startsWith("ark-mod://")) {
            return "https://" + VIRTUAL_HOST + "/" + rawEntryUrl.substring("ark-mod://".length());
        }
        String mod = (ownerModId == null || ownerModId.isEmpty()) ? "unknown" : ownerModId;
        return "https://" + VIRTUAL_HOST + "/" + mod + "/index.html";
    }

    private static WebResourceResponse interceptOfflineRequest(ViewSlot slot, String url) {
        if (url == null || url.isEmpty()) {
            return forbiddenResponse("Blocked empty URL");
        }
        Uri parsed = Uri.parse(url);
        String scheme = parsed.getScheme() == null ? "" : parsed.getScheme().toLowerCase();
        String host = parsed.getHost() == null ? "" : parsed.getHost().toLowerCase();
        final boolean allowedVirtual =
                ("https".equals(scheme) && VIRTUAL_HOST.equals(host)) || "ark-mod".equals(scheme);
        if (!allowedVirtual) {
            return forbiddenResponse("Offline sandbox blocked external URL");
        }

        try {
            Object[] res = nativeResolveAsset(slot.handle, url);
            if (res == null || res.length < 4) {
                return forbiddenResponse("Asset resolver unavailable");
            }
            int code = (res[0] instanceof Integer) ? (Integer) res[0] : 403;
            String mimeFull = (res[1] instanceof String) ? (String) res[1] : "text/plain; charset=utf-8";
            String csp = (res[2] instanceof String) ? (String) res[2] : "";
            byte[] body = (res[3] instanceof byte[]) ? (byte[]) res[3] : new byte[0];

            String mime = mimeFull;
            String encoding = "utf-8";
            int semi = mimeFull.indexOf(';');
            if (semi >= 0) {
                mime = mimeFull.substring(0, semi).trim();
            }
            if (mime.startsWith("image/") || mime.startsWith("font/") || mime.equals("application/octet-stream")) {
                encoding = null;
            }
            Map<String, String> headers = new HashMap<>();
            if (!csp.isEmpty()) headers.put("Content-Security-Policy", csp);
            headers.put("Cache-Control", "no-store");
            headers.put("X-Content-Type-Options", "nosniff");
            headers.put("X-Frame-Options", "DENY");
            String reason = code == 200 ? "OK" : (code == 404 ? "Not Found" : "Forbidden");
            return new WebResourceResponse(mime, encoding, code, reason, headers, new ByteArrayInputStream(body));
        } catch (Throwable t) {
            Log.w(TAG, "Asset intercept failure", t);
            return forbiddenResponse("Asset intercept failed");
        }
    }

    private static WebResourceResponse forbiddenResponse(String msg) {
        Map<String, String> headers = new HashMap<>();
        headers.put("Content-Security-Policy", "default-src 'none';");
        headers.put("Cache-Control", "no-store");
        byte[] bytes = msg.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        return new WebResourceResponse("text/plain", "utf-8", 403, "Forbidden", headers, new ByteArrayInputStream(bytes));
    }

    private static void hideSoftKeyboard(Activity a, View target) {
        try {
            InputMethodManager imm = (InputMethodManager) a.getSystemService(Context.INPUT_METHOD_SERVICE);
            View tokenView = target != null ? target : a.getCurrentFocus();
            if (tokenView == null && a.getWindow() != null) {
                tokenView = a.getWindow().getDecorView();
            }
            if (imm != null && tokenView != null) {
                imm.hideSoftInputFromWindow(tokenView.getWindowToken(), 0);
            }
        } catch (Throwable ignored) {}
    }

    private static void restoreImmersiveIfEmpty(Activity a) {
        if (sOrder.isEmpty()) {
            restoreImmersive(a);
        }
    }

    @SuppressWarnings("deprecation")
    private static void restoreImmersive(Activity a) {
        try {
            Window w = a.getWindow();
            if (w == null) return;
            View decor = w.getDecorView();
            if (decor == null) return;
            if (Build.VERSION.SDK_INT >= 30) {
                WindowInsetsController c = w.getInsetsController();
                if (c != null) {
                    c.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                    c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                }
            } else {
                decor.setSystemUiVisibility(
                        View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_FULLSCREEN);
            }
        } catch (Throwable ignored) {}
    }
}
