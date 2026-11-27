package org.arkmodloader.bridge;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Fragment;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.text.InputType;
import android.util.Log;
import android.view.ViewGroup;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.UUID;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * ArkModLoader M5.7 Optional Android Platform Bridge (packaged into an extra classesN.dex
 * by tools/patcher/ark_patcher.py — requires zero AndroidManifest.xml changes).
 *
 * Provides capability-gated native AlertDialogs, SAF directory/file/ZIP pickers via headless
 * Fragment, and background streaming ZIP extraction rejecting path traversal, symlinks, and
 * native executable payloads with no artificial file-size cap.
 */
public final class ArkPlatformBridge {
    private static final String TAG = "ArkPlatformBridge";
    private static final String FRAG_TAG = "ark_platform_saf_picker";
    private static final int REQ_PICK_TREE = 7101;
    private static final int REQ_PICK_FILE = 7102;
    private static final int MAX_ENTRIES = 4096;
    private static final int MAX_DEPTH = 10;

    private static final ExecutorService IO = Executors.newSingleThreadExecutor();
    private static final AtomicBoolean PICKER_BUSY = new AtomicBoolean(false);
    private static volatile WeakReference<Activity> sActivity = new WeakReference<>(null);
    private static volatile File sStagingRoot;
    private static volatile boolean sInitialized;

    private static native void nativeOnDialogResult(long reqId, int accepted, String text);
    private static native void nativeOnPickerResult(long reqId, int ok, String stagedPath, String error);

    private ArkPlatformBridge() {}

    public static void initialize(Activity owner, String stagingDirPath) {
        sActivity = new WeakReference<>(owner);
        if (stagingDirPath != null && !stagingDirPath.isEmpty()) {
            sStagingRoot = new File(stagingDirPath);
        } else if (owner != null) {
            sStagingRoot = new File(owner.getFilesDir(), "ark_platform_staging");
        }
        if (sInitialized) return;
        synchronized (ArkPlatformBridge.class) {
            if (sInitialized) return;
            sInitialized = true;
            IO.execute(() -> {
                try {
                    File root = sStagingRoot;
                    if (root != null) {
                        if (!root.isDirectory()) root.mkdirs();
                        File[] stale = root.listFiles();
                        if (stale != null) {
                            for (File child : stale) {
                                try {
                                    if (child.isDirectory() && child.getName().startsWith("tmp_")) {
                                        deleteTreeSafe(child, root);
                                    }
                                } catch (Exception e) {
                                    Log.w(TAG, "Kept stale staging dir: " + child.getName(), e);
                                }
                            }
                        }
                    }
                } catch (Exception e) {
                    Log.w(TAG, "Staging init warning", e);
                }
            });
        }
    }

    private static Activity owner() {
        Activity a = sActivity.get();
        return (a != null && !a.isFinishing() && !a.isDestroyed()) ? a : null;
    }

    public static void showAlert(final long reqId, final String title, final String message, final String okLabel) {
        Activity a = owner();
        if (a == null) {
            safeDialogCallback(reqId, 0, "");
            return;
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                safeDialogCallback(reqId, 0, "");
                return;
            }
            new AlertDialog.Builder(a)
                .setTitle(title == null ? "" : title)
                .setMessage(message == null ? "" : message)
                .setCancelable(false)
                .setPositiveButton(okLabel == null || okLabel.isEmpty() ? "OK" : okLabel,
                    (d, w) -> safeDialogCallback(reqId, 1, ""))
                .show();
        });
    }

    public static void showConfirm(final long reqId, final String title, final String message,
                                   final String okLabel, final String cancelLabel) {
        Activity a = owner();
        if (a == null) {
            safeDialogCallback(reqId, 0, "");
            return;
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                safeDialogCallback(reqId, 0, "");
                return;
            }
            new AlertDialog.Builder(a)
                .setTitle(title == null ? "" : title)
                .setMessage(message == null ? "" : message)
                .setCancelable(true)
                .setOnCancelListener(d -> safeDialogCallback(reqId, 0, ""))
                .setNegativeButton(cancelLabel == null || cancelLabel.isEmpty() ? "Cancel" : cancelLabel,
                    (d, w) -> safeDialogCallback(reqId, 0, ""))
                .setPositiveButton(okLabel == null || okLabel.isEmpty() ? "OK" : okLabel,
                    (d, w) -> safeDialogCallback(reqId, 1, ""))
                .show();
        });
    }

    public static void showTextInput(final long reqId, final String title, final String hint,
                                     final String initialText, final String okLabel, final String cancelLabel) {
        Activity a = owner();
        if (a == null) {
            safeDialogCallback(reqId, 0, "");
            return;
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                safeDialogCallback(reqId, 0, "");
                return;
            }
            final EditText input = new EditText(a);
            input.setSingleLine(true);
            input.setSelectAllOnFocus(true);
            if (hint != null) input.setHint(hint);
            if (initialText != null) input.setText(initialText);

            final float density = a.getResources().getDisplayMetrics().density;
            final int padH = Math.round(20f * density);
            final int padV = Math.round(8f * density);
            final FrameLayout container = new FrameLayout(a);
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.setMargins(padH, padV, padH, padV);
            container.addView(input, lp);

            AlertDialog.Builder builder = new AlertDialog.Builder(a)
                .setTitle(title == null ? "" : title)
                .setView(container)
                .setCancelable(true)
                .setOnCancelListener(d -> safeDialogCallback(reqId, 0, ""))
                .setNegativeButton(cancelLabel == null || cancelLabel.isEmpty() ? "Cancel" : cancelLabel,
                    (d, w) -> safeDialogCallback(reqId, 0, ""))
                .setPositiveButton(okLabel == null || okLabel.isEmpty() ? "OK" : okLabel,
                    (d, w) -> safeDialogCallback(reqId, 1, input.getText().toString()));
            if (hint != null && !hint.isEmpty()) {
                builder.setMessage(hint);
            }
            builder.show();
        });
    }

    public static void showForm(final long reqId, final String title, final String message,
                                final String fieldsJson, final String okLabel, final String cancelLabel) {
        Activity a = owner();
        if (a == null) {
            safeDialogCallback(reqId, 0, "");
            return;
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                safeDialogCallback(reqId, 0, "");
                return;
            }
            try {
                final JSONArray arr = new JSONArray(fieldsJson == null || fieldsJson.isEmpty() ? "[]" : fieldsJson);
                final float density = a.getResources().getDisplayMetrics().density;
                final int padH = Math.round(20f * density);
                final int padV = Math.round(8f * density);
                final int labelTop = Math.round(10f * density);

                final ScrollView scroll = new ScrollView(a);
                final LinearLayout layout = new LinearLayout(a);
                layout.setOrientation(LinearLayout.VERTICAL);
                layout.setPadding(padH, padV, padH, padV);
                scroll.addView(layout, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT));

                final List<String> keys = new ArrayList<>();
                final List<EditText> edits = new ArrayList<>();
                final int count = Math.min(arr.length(), 16);
                for (int i = 0; i < count; i++) {
                    JSONObject item = arr.optJSONObject(i);
                    if (item == null) continue;
                    String key = item.optString("key", "");
                    if (key.isEmpty()) continue;
                    String label = item.optString("label", key);
                    String hint = item.optString("hint", "");
                    String initial = item.optString("initial", "");
                    boolean isPassword = item.optBoolean("password", false);

                    TextView tv = new TextView(a);
                    tv.setText(label);
                    LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);
                    if (i > 0) tlp.topMargin = labelTop;
                    layout.addView(tv, tlp);

                    EditText et = new EditText(a);
                    et.setSingleLine(true);
                    if (!hint.isEmpty()) et.setHint(hint);
                    if (!initial.isEmpty()) et.setText(initial);
                    if (isPassword) {
                        et.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
                    }
                    layout.addView(et, new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));

                    keys.add(key);
                    edits.add(et);
                }

                AlertDialog.Builder builder = new AlertDialog.Builder(a)
                    .setTitle(title == null ? "" : title)
                    .setView(scroll)
                    .setCancelable(true)
                    .setOnCancelListener(d -> safeDialogCallback(reqId, 0, ""))
                    .setNegativeButton(cancelLabel == null || cancelLabel.isEmpty() ? "Cancel" : cancelLabel,
                        (d, w) -> safeDialogCallback(reqId, 0, ""))
                    .setPositiveButton(okLabel == null || okLabel.isEmpty() ? "OK" : okLabel,
                        (d, w) -> {
                            try {
                                JSONObject out = new JSONObject();
                                for (int i = 0; i < keys.size(); i++) {
                                    out.put(keys.get(i), edits.get(i).getText().toString());
                                }
                                safeDialogCallback(reqId, 1, out.toString());
                            } catch (Exception e) {
                                safeDialogCallback(reqId, 0, "");
                            }
                        });
                if (message != null && !message.isEmpty()) {
                    builder.setMessage(message);
                }
                builder.show();
            } catch (Exception e) {
                Log.e(TAG, "showForm failed", e);
                safeDialogCallback(reqId, 0, "");
            }
        });
    }

    public static void openSafDirectoryPicker(final long reqId) {
        launchPicker(reqId, true, "*/*");
    }

    public static void openSafFilePicker(final long reqId, final String mimeType) {
        launchPicker(reqId, false, (mimeType == null || mimeType.isEmpty()) ? "*/*" : mimeType);
    }

    private static void launchPicker(final long reqId, final boolean isDirectory, final String mimeType) {
        Activity a = owner();
        if (a == null) {
            safePickerCallback(reqId, 0, "", "Activity unavailable");
            return;
        }
        a.runOnUiThread(() -> {
            if (!PICKER_BUSY.compareAndSet(false, true)) {
                safePickerCallback(reqId, 0, "", "Another file import picker is already active");
                return;
            }
            if (a.getFragmentManager().findFragmentByTag(FRAG_TAG) != null) {
                PICKER_BUSY.set(false);
                safePickerCallback(reqId, 0, "", "Picker fragment already attached");
                return;
            }
            PickerFragment frag = new PickerFragment();
            Bundle args = new Bundle();
            args.putLong("reqId", reqId);
            args.putBoolean("isDir", isDirectory);
            args.putString("mime", mimeType);
            frag.setArguments(args);
            a.getFragmentManager().beginTransaction().add(frag, FRAG_TAG).commitAllowingStateLoss();
        });
    }

    public static void extractZipAsync(final long reqId, final String zipPath, final String destDir) {
        IO.execute(() -> {
            try {
                File src = new File(zipPath);
                File dst = new File(destDir);
                if (!dst.isDirectory() && !dst.mkdirs()) {
                    throw new Exception("Failed to create extraction directory");
                }
                extractZipSafe(src, dst);
                safePickerCallback(reqId, 1, dst.getAbsolutePath(), "");
            } catch (Exception e) {
                safePickerCallback(reqId, 0, "", e.getMessage() == null ? "ZIP extraction failed" : e.getMessage());
            }
        });
    }

    private static void safeDialogCallback(long reqId, int accepted, String text) {
        try {
            nativeOnDialogResult(reqId, accepted, text == null ? "" : text);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "nativeOnDialogResult not bound", e);
        }
    }

    private static void safePickerCallback(long reqId, int ok, String stagedPath, String error) {
        try {
            nativeOnPickerResult(reqId, ok, stagedPath == null ? "" : stagedPath, error == null ? "" : error);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "nativeOnPickerResult not bound", e);
        }
    }

    private static void validateSegment(String name) throws Exception {
        if (name == null || name.isEmpty() || name.length() > 180 || name.equals(".") || name.equals("..")) {
            throw new Exception("Unsafe path segment");
        }
        for (int i = 0; i < name.length(); i++) {
            char c = name.charAt(i);
            if (c == '/' || c == '\\' || c == ':' || c == '\r' || c == '\n' || c == '\t' || c == '\0') {
                throw new Exception("Unsafe character in filename");
            }
        }
    }

    private static boolean isBlockedExecutableName(String name) {
        String lower = name.toLowerCase(Locale.ROOT);
        return lower.endsWith(".so") || lower.endsWith(".dex") || lower.endsWith(".apk") ||
               lower.endsWith(".jar") || lower.endsWith(".elf") || lower.endsWith(".sh") ||
               lower.endsWith(".exe") || lower.endsWith(".dll") || lower.endsWith(".oat");
    }

    private static boolean hasBlockedBinaryMagic(byte[] buf, int len) {
        if (len >= 4 && buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F') return true;
        if (len >= 4 && buf[0] == 'd' && buf[1] == 'e' && buf[2] == 'x' && buf[3] == '\n') return true;
        return false;
    }

    private static void extractZipSafe(File archive, File destination) throws Exception {
        String root = destination.getCanonicalPath() + File.separator;
        try (ZipInputStream in = new ZipInputStream(new BufferedInputStream(new FileInputStream(archive)))) {
            ZipEntry entry;
            byte[] buffer = new byte[65536];
            int entries = 0;
            while ((entry = in.getNextEntry()) != null) {
                if (++entries > MAX_ENTRIES) throw new Exception("Too many ZIP entries");
                String entryName = entry.getName();
                if (entryName == null || entryName.isEmpty()) continue;
                if (entryName.indexOf('\\') >= 0 || entryName.indexOf(':') >= 0 ||
                    entryName.indexOf('\0') >= 0 || entryName.startsWith("/")) {
                    throw new Exception("Unsafe ZIP entry path");
                }
                String trimmed = entryName.endsWith("/") ? entryName.substring(0, entryName.length() - 1) : entryName;
                String[] parts = trimmed.split("/", -1);
                if (parts.length > MAX_DEPTH) throw new Exception("ZIP directory depth exceeds limit");
                for (String p : parts) validateSegment(p);
                if (!entry.isDirectory() && isBlockedExecutableName(parts[parts.length - 1])) {
                    throw new Exception("Blocked executable payload in ZIP: " + entryName);
                }
                File target = new File(destination, entryName);
                if (!target.getCanonicalPath().startsWith(root)) {
                    throw new Exception("ZIP path escapes destination root");
                }
                if (entry.isDirectory()) {
                    if (!target.isDirectory() && !target.mkdirs()) throw new Exception("Failed to mkdir");
                    continue;
                }
                File parent = target.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
                    throw new Exception("Failed to mkdir parent");
                }
                if (target.exists()) throw new Exception("Duplicate ZIP entry: " + entryName);
                try (FileOutputStream out = new FileOutputStream(target)) {
                    int read;
                    boolean firstChunk = true;
                    while ((read = in.read(buffer)) != -1) {
                        if (firstChunk && read > 0) {
                            firstChunk = false;
                            if (hasBlockedBinaryMagic(buffer, read)) {
                                throw new Exception("Blocked ELF/DEX binary payload: " + entryName);
                            }
                        }
                        out.write(buffer, 0, read);
                    }
                    out.getFD().sync();
                } catch (Exception e) {
                    target.delete();
                    throw e;
                }
            }
        }
    }

    private static void copyDocumentTree(Activity a, Uri tree, String docId, File dst, int[] count, int depth)
            throws Exception {
        if (depth > MAX_DEPTH) throw new Exception("Directory depth exceeds limit");
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, docId);
        String[] cols = {
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE
        };
        try (Cursor c = a.getContentResolver().query(children, cols, null, null, null)) {
            if (c == null) throw new Exception("Failed to query document tree");
            while (c.moveToNext()) {
                if (++count[0] > MAX_ENTRIES) throw new Exception("Document tree entry limit exceeded");
                String name = c.getString(1);
                validateSegment(name);
                File target = new File(dst, name);
                if (target.exists() || !target.getCanonicalFile().getParentFile().equals(dst.getCanonicalFile())) {
                    throw new Exception("Duplicate or escaping document entry");
                }
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) {
                    if (!target.mkdir()) throw new Exception("Failed to create staged subdir");
                    copyDocumentTree(a, tree, c.getString(0), target, count, depth + 1);
                    continue;
                }
                if (isBlockedExecutableName(name)) {
                    throw new Exception("Blocked executable file: " + name);
                }
                Uri fileUri = DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0));
                streamUriToFile(a, fileUri, target);
            }
        }
    }

    private static void streamUriToFile(Activity a, Uri uri, File target) throws Exception {
        try (InputStream in = a.getContentResolver().openInputStream(uri);
             FileOutputStream out = new FileOutputStream(target)) {
            if (in == null) throw new Exception("Cannot open input stream");
            byte[] buf = new byte[65536];
            int read;
            boolean firstChunk = true;
            while ((read = in.read(buf)) != -1) {
                if (firstChunk && read > 0) {
                    firstChunk = false;
                    if (hasBlockedBinaryMagic(buf, read)) {
                        throw new Exception("Blocked ELF/DEX binary payload");
                    }
                }
                out.write(buf, 0, read);
            }
            out.getFD().sync();
        } catch (Exception e) {
            target.delete();
            throw e;
        }
    }

    private static String queryDisplayName(Activity a, Uri uri) {
        try (Cursor c = a.getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                String name = c.getString(0);
                if (name != null && !name.isEmpty()) return name;
            }
        } catch (Exception ignored) {}
        return "picked_file.bin";
    }

    private static boolean isSymlink(File f) {
        try {
            File abs = f.getAbsoluteFile();
            File parent = abs.getParentFile();
            File norm = parent == null ? abs : new File(parent.getCanonicalFile(), abs.getName());
            return !norm.getCanonicalFile().equals(norm);
        } catch (Exception e) {
            return true;
        }
    }

    private static void deleteTreeSafe(File file, File root) throws Exception {
        String rootPrefix = root.getCanonicalPath() + File.separator;
        if (file.isDirectory() && !isSymlink(file)) {
            File[] kids = file.listFiles();
            if (kids != null) {
                for (File child : kids) {
                    File canon = child.getCanonicalFile();
                    if (!canon.getPath().startsWith(rootPrefix)) {
                        throw new Exception("Unsafe staging path");
                    }
                    deleteTreeSafe(canon, root);
                }
            }
        }
        file.delete();
    }

    public static final class PickerFragment extends Fragment {
        public PickerFragment() {}

        @Override
        public void onCreate(Bundle savedInstanceState) {
            super.onCreate(savedInstanceState);
            if (savedInstanceState == null) {
                Bundle args = getArguments();
                boolean isDir = args != null && args.getBoolean("isDir", true);
                String mime = args != null ? args.getString("mime", "*/*") : "*/*";
                Intent intent = new Intent(isDir ? Intent.ACTION_OPEN_DOCUMENT_TREE : Intent.ACTION_OPEN_DOCUMENT);
                intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                if (!isDir) {
                    intent.addCategory(Intent.CATEGORY_OPENABLE);
                    intent.setType(mime == null ? "*/*" : mime);
                }
                try {
                    startActivityForResult(intent, isDir ? REQ_PICK_TREE : REQ_PICK_FILE);
                } catch (Exception e) {
                    long reqId = args != null ? args.getLong("reqId", 0) : 0;
                    PICKER_BUSY.set(false);
                    safePickerCallback(reqId, 0, "", "Failed to launch SAF picker: " + e.getMessage());
                    getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
                }
            }
        }

        @Override
        public void onActivityResult(int requestCode, int resultCode, Intent data) {
            super.onActivityResult(requestCode, resultCode, data);
            if (requestCode != REQ_PICK_TREE && requestCode != REQ_PICK_FILE) return;
            Bundle args = getArguments();
            final long reqId = args != null ? args.getLong("reqId", 0) : 0;
            final boolean isDir = (requestCode == REQ_PICK_TREE);

            if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) {
                PICKER_BUSY.set(false);
                safePickerCallback(reqId, 0, "", "Cancelled");
                getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
                return;
            }

            final Uri uri = data.getData();
            final Activity act = getActivity();
            IO.execute(() -> {
                File stage = null;
                try {
                    if (act == null || sStagingRoot == null) throw new Exception("Platform bridge not initialized");
                    if (!sStagingRoot.isDirectory() && !sStagingRoot.mkdirs()) {
                        throw new Exception("Failed to create staging root");
                    }
                    stage = new File(sStagingRoot, "tmp_" + UUID.randomUUID());
                    if (!stage.mkdir()) throw new Exception("Failed to create staging folder");
                    if (isDir) {
                        copyDocumentTree(act, uri, DocumentsContract.getTreeDocumentId(uri), stage, new int[1], 0);
                        safePickerCallback(reqId, 1, stage.getAbsolutePath(), "");
                    } else {
                        String name = queryDisplayName(act, uri);
                        validateSegment(name);
                        if (isBlockedExecutableName(name)) throw new Exception("Blocked executable file: " + name);
                        File outFile = new File(stage, name);
                        streamUriToFile(act, uri, outFile);
                        safePickerCallback(reqId, 1, outFile.getAbsolutePath(), "");
                    }
                } catch (Exception e) {
                    if (stage != null && sStagingRoot != null) {
                        try { deleteTreeSafe(stage, sStagingRoot); } catch (Exception ignored) {}
                    }
                    safePickerCallback(reqId, 0, "", e.getMessage() == null ? "Import failed" : e.getMessage());
                } finally {
                    PICKER_BUSY.set(false);
                }
            });
            getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
        }
    }
}
