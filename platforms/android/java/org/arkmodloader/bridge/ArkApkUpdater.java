package org.arkmodloader.bridge;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.content.pm.SigningInfo;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.cert.Certificate;
import java.security.cert.X509Certificate;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.CRC32;

/**
 * Pure-Java Android On-Device APK Repacker (16KB-aligned streaming raw copy),
 * APK Signature Scheme v2 Signer (RSA/ECDSA SHA-256), and PackageInstaller Session Trigger.
 *
 * Zero third-party JAR dependencies. Compiles cleanly into classesN.dex via javac + d8.
 */
public final class ArkApkUpdater {
    private static final String TAG = "ArkApkUpdater";
    private static final int SIG_ALG_RSA_PKCS1_V1_5_SHA256 = 0x0103;
    private static final int SIG_ALG_ECDSA_SHA256 = 0x0201;
    private static final int APK_SIG_SCHEME_V2_BLOCK_ID = 0x7109871a;
    private static final int CHUNK_SIZE = 1024 * 1024;
    private static final byte[] APK_SIG_BLOCK_MAGIC =
        "APK Sig Block 42".getBytes(StandardCharsets.US_ASCII);

    public interface ProgressListener {
        void onProgress(int percent, String stage);
    }

    private ArkApkUpdater() {}

    public static String getInstalledSigningCertSha256(Context ctx) {
        if (ctx == null) return "";
        try {
            PackageManager pm = ctx.getPackageManager();
            String pkg = ctx.getPackageName();
            byte[] certBytes = null;
            if (Build.VERSION.SDK_INT >= 28) {
                PackageInfo pi = pm.getPackageInfo(pkg, PackageManager.GET_SIGNING_CERTIFICATES);
                SigningInfo si = pi.signingInfo;
                if (si != null) {
                    Signature[] sigs = si.hasMultipleSigners()
                        ? si.getApkContentsSigners()
                        : si.getSigningCertificateHistory();
                    if (sigs != null && sigs.length > 0) {
                        certBytes = sigs[0].toByteArray();
                    }
                }
            } else {
                @SuppressWarnings("deprecation")
                PackageInfo pi = pm.getPackageInfo(pkg, PackageManager.GET_SIGNATURES);
                @SuppressWarnings("deprecation")
                Signature[] sigs = pi.signatures;
                if (sigs != null && sigs.length > 0) {
                    certBytes = sigs[0].toByteArray();
                }
            }
            if (certBytes == null) return "";
            return sha256Hex(certBytes);
        } catch (Throwable t) {
            Log.w(TAG, "Failed reading installed signing cert SHA-256", t);
            return "";
        }
    }

    public static boolean canRequestPackageInstalls(Context ctx) {
        if (ctx == null) return false;
        if (Build.VERSION.SDK_INT < 26) return true;
        try {
            return ctx.getPackageManager().canRequestPackageInstalls();
        } catch (Throwable t) {
            return false;
        }
    }

    public static boolean openUnknownSourcesSettings(Activity activity) {
        if (activity == null || Build.VERSION.SDK_INT < 26) return false;
        try {
            Intent intent = new Intent(
                Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:" + activity.getPackageName()));
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            activity.startActivity(intent);
            return true;
        } catch (Throwable t) {
            Log.w(TAG, "Failed opening unknown sources settings", t);
            return false;
        }
    }

    public static String repackAndMaybeInstallReflect(
            Activity activity,
            String specJson,
            java.util.function.BiConsumer<Integer, String> progress) throws Exception {
        return repackAndMaybeInstall(activity, specJson, (pct, stage) -> {
            if (progress != null) progress.accept(pct, stage);
        });
    }

    public static String repackAndMaybeInstall(Activity activity,
                                               String specJson,
                                               ProgressListener progress) throws Exception {
        JSONObject spec = new JSONObject(specJson == null ? "{}" : specJson);
        String sourceApkPath = spec.optString("source_path", "");
        if (sourceApkPath.isEmpty() && activity != null) {
            sourceApkPath = activity.getApplicationInfo().sourceDir;
        }
        String outputApkPath = spec.optString("output_path", "");
        if (sourceApkPath == null || sourceApkPath.isEmpty()) {
            throw new IOException("Installed source APK path is unavailable");
        }
        if (outputApkPath == null || outputApkPath.isEmpty()) {
            throw new IOException("output_path is required");
        }

        Map<String, ReplacementSpec> replacements = new HashMap<>();
        JSONArray repArr = spec.optJSONArray("replacements");
        if (repArr != null) {
            for (int i = 0; i < repArr.length(); i++) {
                JSONObject item = repArr.optJSONObject(i);
                if (item == null) continue;
                String arcPath = item.optString("arc_path", "").replace('\\', '/');
                while (arcPath.startsWith("/")) arcPath = arcPath.substring(1);
                String srcPath = item.optString("src_path", "");
                if (arcPath.isEmpty() || srcPath.isEmpty()) continue;
                int align = item.optInt("align", arcPath.endsWith(".so") ? 16384 : 4);
                replacements.put(arcPath, new ReplacementSpec(arcPath, new File(srcPath), align));
            }
        }
        if (replacements.isEmpty()) {
            throw new IOException("No replacement files specified for APK repackaging");
        }

        boolean doSign = !spec.optBoolean("skip_sign", false);
        boolean doInstall = spec.optBoolean("install", true);
        String keystorePath = spec.optString("keystore_path", "");
        String keystoreAlias = spec.optString("keystore_alias", "arkdebug");
        String keystorePass = spec.optString("keystore_pass", "arkmodloader");
        String keystoreType = spec.optString("keystore_type", "");

        if (doInstall && !doSign) {
            throw new IOException("Cannot install an unsigned APK");
        }

        File srcApk = new File(sourceApkPath);
        File outApk = new File(outputApkPath);
        File outParent = outApk.getParentFile();
        if (outParent != null && !outParent.isDirectory() && !outParent.mkdirs()) {
            throw new IOException("Failed creating output directory: " + outParent);
        }

        PrivateKey signKey = null;
        X509Certificate signCert = null;
        if (doSign) {
            if (keystorePath == null || keystorePath.isEmpty()) {
                throw new IOException("SIGNING_KEY_REQUIRED: provide keystore_path or set skip_sign=true");
            }
            KeyMaterial km = loadKeystore(new File(keystorePath), keystoreType, keystoreAlias, keystorePass);
            signKey = km.privateKey;
            signCert = km.certificate;

            if (activity != null && spec.optBoolean("verify_cert_match", true)) {
                String installedFp = getInstalledSigningCertSha256(activity);
                String newFp = sha256Hex(signCert.getEncoded());
                if (!installedFp.isEmpty() && !installedFp.equalsIgnoreCase(newFp)) {
                    throw new IOException("SIGNING_CERT_MISMATCH: installed=" + installedFp + " keystore=" + newFp);
                }
            }
        }

        File unsignedTmp = new File(outApk.getAbsolutePath() + ".unsigned.tmp");
        File signedTmp = new File(outApk.getAbsolutePath() + ".signed.tmp");
        try {
            repackApkAligned(srcApk, unsignedTmp, replacements, progress);
            if (doSign) {
                if (progress != null) progress.onProgress(82, "Signing APK (Scheme v2)");
                signApkV2(unsignedTmp, signedTmp, signKey, signCert);
                unsignedTmp.delete();
                if (outApk.exists()) outApk.delete();
                if (!signedTmp.renameTo(outApk)) {
                    throw new IOException("Failed finalizing signed APK: " + outApk);
                }
            } else {
                if (outApk.exists()) outApk.delete();
                if (!unsignedTmp.renameTo(outApk)) {
                    throw new IOException("Failed finalizing unsigned APK: " + outApk);
                }
            }
        } catch (Exception e) {
            unsignedTmp.delete();
            signedTmp.delete();
            throw e;
        }

        if (!doInstall) {
            if (progress != null) progress.onProgress(100, "APK exported");
            return doSign ? "Signed APK ready: " + outApk.getAbsolutePath()
                          : "Unsigned APK exported: " + outApk.getAbsolutePath();
        }
        if (activity == null) {
            throw new IOException("Android Activity unavailable for PackageInstaller");
        }
        if (!canRequestPackageInstalls(activity)) {
            openUnknownSourcesSettings(activity);
            throw new IOException("INSTALL_PERMISSION_REQUIRED: enable 'Allow from this source' and retry");
        }

        if (progress != null) progress.onProgress(90, "Opening system package installer");
        installApkViaSession(activity, outApk);
        if (progress != null) progress.onProgress(100, "Installer dialog launched");
        return "System installer launched for " + outApk.getName();
    }

    /* ==================== Streaming Raw-Copy 16KB-Aligned APK Repacker ==================== */

    public static final class ReplacementSpec {
        public final String arcPath;
        public final File srcFile;
        public final int alignment;

        public ReplacementSpec(String arcPath, File srcFile, int alignment) {
            this.arcPath = arcPath;
            this.srcFile = srcFile;
            this.alignment = Math.max(1, alignment);
        }
    }

    private static final class ZipCdEntry {
        String name;
        byte[] nameBytes;
        int method;
        int flags;
        int dosTime;
        int dosDate;
        long crc32;
        long compSize;
        long uncompSize;
        long localHeaderOffset;
        long centralDirectoryOffset;
        long externalAttr;
    }

    public static void repackApkAligned(File srcApk,
                                        File outUnsignedApk,
                                        Map<String, ReplacementSpec> replacements,
                                        ProgressListener progress) throws IOException {
        if (progress != null) progress.onProgress(2, "Reading installed APK index");
        try (RandomAccessFile raf = new RandomAccessFile(srcApk, "r")) {
            List<ZipCdEntry> srcEntries = readCentralDirectory(raf);
            Set<String> existingNames = new HashSet<>();
            for (ZipCdEntry e : srcEntries) existingNames.add(e.name);

            // Resolve special "__ARK_PLATFORM_BRIDGE_DEX__" placeholder to the actual classesN.dex slot
            Map<String, ReplacementSpec> resolvedReps = new HashMap<>(replacements);
            ReplacementSpec bridgeRep = resolvedReps.remove("__ARK_PLATFORM_BRIDGE_DEX__");
            if (bridgeRep != null) {
                String slot = findBridgeDexSlot(raf, srcEntries, existingNames);
                resolvedReps.put(slot, new ReplacementSpec(slot, bridgeRep.srcFile, 4));
            }

            List<ZipCdEntry> outCd = new ArrayList<>(srcEntries.size() + resolvedReps.size());
            long outOffset = 0L;
            byte[] ioBuf = new byte[131072];

            try (BufferedOutputStream out = new BufferedOutputStream(new FileOutputStream(outUnsignedApk), 262144)) {
                int total = Math.max(1, srcEntries.size() + resolvedReps.size());
                int done = 0;
                int lastPct = 2;

                for (ZipCdEntry e : srcEntries) {
                    done++;
                    if (isOldSignatureEntry(e.name) || resolvedReps.containsKey(e.name)) {
                        continue;
                    }
                    // Jump directly to raw compressed payload inside source APK (zero re-compression!)
                    raf.seek(e.localHeaderOffset);
                    byte[] lfh = new byte[30];
                    raf.readFully(lfh);
                    ByteBuffer lb = ByteBuffer.wrap(lfh).order(ByteOrder.LITTLE_ENDIAN);
                    if (lb.getInt(0) != 0x04034b50) {
                        throw new IOException("Corrupt local file header for " + e.name);
                    }
                    int srcNameLen = lb.getShort(26) & 0xFFFF;
                    int srcExtraLen = lb.getShort(28) & 0xFFFF;
                    long dataPos = e.localHeaderOffset + 30L + srcNameLen + srcExtraLen;
                    if (dataPos > e.centralDirectoryOffset || e.compSize > e.centralDirectoryOffset - dataPos) {
                        throw new IOException("ZIP payload extends past directory: " + e.name);
                    }

                    int align = 1;
                    if (e.method == 0) {
                        align = e.name.endsWith(".so") ? 16384 : 4;
                    }
                    int cleanFlags = e.flags & ~0x0008; // Clear data descriptor flag
                    long newLocalOff = outOffset;
                    int pad = computeAlignmentPadding(outOffset + 30L + e.nameBytes.length, align);
                    byte[] newLfh = buildLocalHeader(
                        cleanFlags, e.method, e.dosTime, e.dosDate,
                        e.crc32, e.compSize, e.uncompSize, e.nameBytes.length, pad);
                    out.write(newLfh);
                    out.write(e.nameBytes);
                    if (pad > 0) out.write(new byte[pad]);
                    outOffset += newLfh.length + e.nameBytes.length + pad;

                    raf.seek(dataPos);
                    long rem = e.compSize;
                    while (rem > 0) {
                        int want = (int) Math.min(ioBuf.length, rem);
                        int got = raf.read(ioBuf, 0, want);
                        if (got <= 0) throw new IOException("Unexpected EOF copying " + e.name);
                        out.write(ioBuf, 0, got);
                        outOffset += got;
                        rem -= got;
                    }

                    ZipCdEntry rec = new ZipCdEntry();
                    rec.name = e.name;
                    rec.nameBytes = e.nameBytes;
                    rec.method = e.method;
                    rec.flags = cleanFlags;
                    rec.dosTime = e.dosTime;
                    rec.dosDate = e.dosDate;
                    rec.crc32 = e.crc32;
                    rec.compSize = e.compSize;
                    rec.uncompSize = e.uncompSize;
                    rec.localHeaderOffset = newLocalOff;
                    rec.externalAttr = e.externalAttr;
                    outCd.add(rec);

                    if (progress != null) {
                        int pct = 5 + (done * 70) / total;
                        if (pct > lastPct) {
                            lastPct = pct;
                            progress.onProgress(pct, "Repacking APK assets");
                        }
                    }
                }

                // Write replacement entries as ZIP_STORED with exact alignment (16KB for .so, 4B for .dex/other)
                List<String> repKeys = new ArrayList<>(resolvedReps.keySet());
                java.util.Collections.sort(repKeys);
                for (String key : repKeys) {
                    ReplacementSpec rep = resolvedReps.get(key);
                    if (rep == null || !rep.srcFile.isFile()) {
                        throw new IOException("Replacement file missing: " + key);
                    }
                    long size = rep.srcFile.length();
                    long crc = computeFileCrc32(rep.srcFile, ioBuf);
                    byte[] nameBytes = rep.arcPath.getBytes(StandardCharsets.UTF_8);
                    long newLocalOff = outOffset;
                    int pad = computeAlignmentPadding(outOffset + 30L + nameBytes.length, rep.alignment);
                    byte[] lfh = buildLocalHeader(0, 0, 0, 0x5421, crc, size, size, nameBytes.length, pad);
                    out.write(lfh);
                    out.write(nameBytes);
                    if (pad > 0) out.write(new byte[pad]);
                    outOffset += lfh.length + nameBytes.length + pad;

                    try (InputStream in = new BufferedInputStream(new FileInputStream(rep.srcFile), 131072)) {
                        int n;
                        while ((n = in.read(ioBuf)) > 0) {
                            out.write(ioBuf, 0, n);
                            outOffset += n;
                        }
                    }

                    ZipCdEntry rec = new ZipCdEntry();
                    rec.name = rep.arcPath;
                    rec.nameBytes = nameBytes;
                    rec.method = 0;
                    rec.flags = 0;
                    rec.dosTime = 0;
                    rec.dosDate = 0x5421;
                    rec.crc32 = crc;
                    rec.compSize = size;
                    rec.uncompSize = size;
                    rec.localHeaderOffset = newLocalOff;
                    rec.externalAttr = 0;
                    outCd.add(rec);
                }

                // Write Central Directory + EOCD
                long cdOffset = outOffset;
                for (ZipCdEntry rec : outCd) {
                    byte[] cdh = buildCentralDirHeader(rec);
                    out.write(cdh);
                    out.write(rec.nameBytes);
                    outOffset += cdh.length + rec.nameBytes.length;
                }
                long cdSize = outOffset - cdOffset;
                if (cdOffset > 0xFFFFFFFFL || cdSize > 0xFFFFFFFFL || outCd.size() >= 0xFFFF) {
                    throw new IOException("APK exceeds 32-bit ZIP limits");
                }
                byte[] eocd = buildEocd(outCd.size(), cdSize, cdOffset);
                out.write(eocd);
                out.flush();
            }
        }
    }

    private static String findBridgeDexSlot(RandomAccessFile raf,
                                            List<ZipCdEntry> entries,
                                            Set<String> existingNames) throws IOException {
        byte[] needle = "Lorg/arkmodloader/bridge/ArkPlatformBridge;".getBytes(StandardCharsets.US_ASCII);
        for (ZipCdEntry e : entries) {
            if (!e.name.matches("classes\\d*\\.dex")) continue;
            byte[] payload = readEntryBytes(raf, e);
            if (containsBytes(payload, needle)) {
                return e.name;
            }
        }
        int idx = 2;
        while (existingNames.contains("classes" + idx + ".dex")) idx++;
        return "classes" + idx + ".dex";
    }

    private static byte[] readEntryBytes(RandomAccessFile raf, ZipCdEntry e) throws IOException {
        raf.seek(e.localHeaderOffset);
        byte[] lfh = new byte[30];
        raf.readFully(lfh);
        ByteBuffer lb = ByteBuffer.wrap(lfh).order(ByteOrder.LITTLE_ENDIAN);
        int nameLen = lb.getShort(26) & 0xFFFF;
        int extraLen = lb.getShort(28) & 0xFFFF;
        raf.seek(e.localHeaderOffset + 30L + nameLen + extraLen);
        byte[] raw = new byte[(int) e.compSize];
        raf.readFully(raw);
        if (e.method == 0) return raw;
        if (e.method == 8) {
            if (e.uncompSize > 64L * 1024L * 1024L) {
                throw new IOException("DEX entry exceeds 64 MiB safety limit: " + e.name);
            }
            java.util.zip.Inflater inf = new java.util.zip.Inflater(true);
            try {
                inf.setInput(raw);
                ByteArrayOutputStream baos = new ByteArrayOutputStream((int) Math.max(4096L, e.uncompSize));
                byte[] buf = new byte[16384];
                long total = 0L;
                while (!inf.finished()) {
                    int got = inf.inflate(buf);
                    if (got > 0) {
                        total += got;
                        if (total > 64L * 1024L * 1024L) {
                            throw new IOException("Inflated DEX exceeds safety limit: " + e.name);
                        }
                        baos.write(buf, 0, got);
                    } else if (inf.needsInput() || inf.needsDictionary()) {
                        break;
                    }
                }
                return baos.toByteArray();
            } catch (Exception ex) {
                throw new IOException("Failed inflating DEX entry " + e.name, ex);
            } finally {
                inf.end();
            }
        }
        return raw;
    }

    private static boolean containsBytes(byte[] hay, byte[] needle) {
        if (hay == null || needle == null || needle.length == 0 || hay.length < needle.length) return false;
        outer:
        for (int i = 0; i <= hay.length - needle.length; i++) {
            for (int j = 0; j < needle.length; j++) {
                if (hay[i + j] != needle[j]) continue outer;
            }
            return true;
        }
        return false;
    }

    private static boolean isOldSignatureEntry(String name) {
        if (!name.startsWith("META-INF/")) return false;
        String upper = name.toUpperCase(Locale.ROOT);
        return upper.equals("META-INF/MANIFEST.MF") ||
               upper.endsWith(".SF") || upper.endsWith(".RSA") ||
               upper.endsWith(".DSA") || upper.endsWith(".EC");
    }

    private static int computeAlignmentPadding(long unpaddedDataOffset, int align) {
        if (align <= 1) return 0;
        long rem = unpaddedDataOffset % align;
        return rem == 0 ? 0 : (int) (align - rem);
    }

    private static long computeFileCrc32(File file, byte[] buf) throws IOException {
        CRC32 crc = new CRC32();
        try (InputStream in = new BufferedInputStream(new FileInputStream(file), 131072)) {
            int n;
            while ((n = in.read(buf)) > 0) {
                crc.update(buf, 0, n);
            }
        }
        return crc.getValue();
    }

    private static byte[] buildLocalHeader(int flags, int method, int dosTime, int dosDate,
                                           long crc, long compSize, long uncompSize,
                                           int nameLen, int extraLen) {
        ByteBuffer bb = ByteBuffer.allocate(30).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(0x04034b50);
        bb.putShort((short) 20);
        bb.putShort((short) flags);
        bb.putShort((short) method);
        bb.putShort((short) dosTime);
        bb.putShort((short) dosDate);
        bb.putInt((int) crc);
        bb.putInt((int) compSize);
        bb.putInt((int) uncompSize);
        bb.putShort((short) nameLen);
        bb.putShort((short) extraLen);
        return bb.array();
    }

    private static byte[] buildCentralDirHeader(ZipCdEntry e) {
        ByteBuffer bb = ByteBuffer.allocate(46).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(0x02014b50);
        bb.putShort((short) 20);
        bb.putShort((short) 20);
        bb.putShort((short) e.flags);
        bb.putShort((short) e.method);
        bb.putShort((short) e.dosTime);
        bb.putShort((short) e.dosDate);
        bb.putInt((int) e.crc32);
        bb.putInt((int) e.compSize);
        bb.putInt((int) e.uncompSize);
        bb.putShort((short) e.nameBytes.length);
        bb.putShort((short) 0); // extraLen
        bb.putShort((short) 0); // commentLen
        bb.putShort((short) 0); // diskNumber
        bb.putShort((short) 0); // internalAttr
        bb.putInt((int) e.externalAttr);
        bb.putInt((int) e.localHeaderOffset);
        return bb.array();
    }

    private static byte[] buildEocd(int entryCount, long cdSize, long cdOffset) {
        ByteBuffer bb = ByteBuffer.allocate(22).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(0x06054b50);
        bb.putShort((short) 0);
        bb.putShort((short) 0);
        bb.putShort((short) entryCount);
        bb.putShort((short) entryCount);
        bb.putInt((int) cdSize);
        bb.putInt((int) cdOffset);
        bb.putShort((short) 0);
        return bb.array();
    }

    private static long findEocdOffset(RandomAccessFile raf) throws IOException {
        long fileLen = raf.length();
        if (fileLen < 22) throw new IOException("APK too small to contain ZIP EOCD");
        int maxSearch = (int) Math.min(fileLen, 65557L);
        byte[] tail = new byte[maxSearch];
        raf.seek(fileLen - maxSearch);
        raf.readFully(tail);
        for (int i = maxSearch - 22; i >= 0; i--) {
            if (tail[i] == 0x50 && tail[i + 1] == 0x4b && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
                int commentLen = (tail[i + 20] & 0xFF) | ((tail[i + 21] & 0xFF) << 8);
                if (i + 22 + commentLen == maxSearch) {
                    return (fileLen - maxSearch) + i;
                }
            }
        }
        throw new IOException("ZIP End of Central Directory not found");
    }

    private static List<ZipCdEntry> readCentralDirectory(RandomAccessFile raf) throws IOException {
        long eocdOff = findEocdOffset(raf);
        raf.seek(eocdOff);
        byte[] eocd = new byte[22];
        raf.readFully(eocd);
        ByteBuffer eb = ByteBuffer.wrap(eocd).order(ByteOrder.LITTLE_ENDIAN);
        int count = eb.getShort(10) & 0xFFFF;
        long cdSize = eb.getInt(12) & 0xFFFFFFFFL;
        long cdOffset = eb.getInt(16) & 0xFFFFFFFFL;
        if (count == 0 || cdSize > 64L * 1024L * 1024L || cdOffset > eocdOff ||
                cdSize > eocdOff - cdOffset || (long) count * 46L > cdSize) {
            throw new IOException("ZIP central directory exceeds file bounds or size limit");
        }

        byte[] cdBuf = new byte[(int) cdSize];
        raf.seek(cdOffset);
        raf.readFully(cdBuf);
        ByteBuffer cb = ByteBuffer.wrap(cdBuf).order(ByteOrder.LITTLE_ENDIAN);

        List<ZipCdEntry> list = new ArrayList<>(count);
        int pos = 0;
        for (int i = 0; i < count; i++) {
            if ((long) pos + 46 > cdBuf.length || cb.getInt(pos) != 0x02014b50) {
                throw new IOException("Corrupt ZIP Central Directory entry #" + i);
            }
            ZipCdEntry e = new ZipCdEntry();
            e.flags = cb.getShort(pos + 8) & 0xFFFF;
            e.method = cb.getShort(pos + 10) & 0xFFFF;
            e.dosTime = cb.getShort(pos + 12) & 0xFFFF;
            e.dosDate = cb.getShort(pos + 14) & 0xFFFF;
            e.crc32 = cb.getInt(pos + 16) & 0xFFFFFFFFL;
            e.compSize = cb.getInt(pos + 20) & 0xFFFFFFFFL;
            e.uncompSize = cb.getInt(pos + 24) & 0xFFFFFFFFL;
            int nameLen = cb.getShort(pos + 28) & 0xFFFF;
            int extraLen = cb.getShort(pos + 30) & 0xFFFF;
            int commentLen = cb.getShort(pos + 32) & 0xFFFF;
            e.externalAttr = cb.getInt(pos + 38) & 0xFFFFFFFFL;
            e.localHeaderOffset = cb.getInt(pos + 42) & 0xFFFFFFFFL;
            e.centralDirectoryOffset = cdOffset;
            final long entryEnd = (long) pos + 46 + nameLen + extraLen + commentLen;
            if (nameLen == 0 || entryEnd > cdBuf.length || e.localHeaderOffset + 30L > cdOffset ||
                    e.compSize > cdOffset - e.localHeaderOffset - 30L) {
                throw new IOException("ZIP directory entry exceeds file bounds #" + i);
            }
            e.nameBytes = new byte[nameLen];
            System.arraycopy(cdBuf, pos + 46, e.nameBytes, 0, nameLen);
            e.name = new String(e.nameBytes, StandardCharsets.UTF_8);
            list.add(e);
            pos = (int) entryEnd;
        }
        return list;
    }

    /* ==================== Pure-Java APK Signature Scheme v2 Signer ==================== */

    public static final class KeyMaterial {
        public final PrivateKey privateKey;
        public final X509Certificate certificate;

        public KeyMaterial(PrivateKey privateKey, X509Certificate certificate) {
            this.privateKey = privateKey;
            this.certificate = certificate;
        }
    }

    public static KeyMaterial loadKeystore(File ksFile, String typeHint, String alias, String password) throws Exception {
        if (!ksFile.isFile()) {
            throw new IOException("Keystore file not found: " + ksFile);
        }
        char[] passChars = password == null ? new char[0] : password.toCharArray();
        List<String> types = new ArrayList<>();
        if (typeHint != null && !typeHint.isEmpty()) types.add(typeHint);
        String lower = ksFile.getName().toLowerCase(Locale.ROOT);
        if (lower.endsWith(".p12") || lower.endsWith(".pfx")) {
            types.add("PKCS12");
            types.add("BKS");
            types.add("JKS");
        } else {
            types.add("PKCS12");
            types.add("JKS");
            types.add("BKS");
        }
        Exception lastErr = null;
        for (String t : types) {
            try {
                KeyStore ks = KeyStore.getInstance(t);
                try (InputStream in = new FileInputStream(ksFile)) {
                    ks.load(in, passChars);
                }
                String targetAlias = alias;
                if (targetAlias == null || targetAlias.isEmpty() || !ks.containsAlias(targetAlias)) {
                    java.util.Enumeration<String> en = ks.aliases();
                    while (en.hasMoreElements()) {
                        String a = en.nextElement();
                        if (ks.isKeyEntry(a)) {
                            targetAlias = a;
                            break;
                        }
                    }
                }
                if (targetAlias == null) throw new IOException("No private key entry found in keystore");
                PrivateKey pk = (PrivateKey) ks.getKey(targetAlias, passChars);
                Certificate cert = ks.getCertificate(targetAlias);
                if (pk != null && cert instanceof X509Certificate) {
                    return new KeyMaterial(pk, (X509Certificate) cert);
                }
            } catch (Exception e) {
                lastErr = e;
            }
        }
        throw new IOException("Failed loading keystore (" + ksFile.getName() + "): " +
                              (lastErr != null ? lastErr.getMessage() : "unsupported format"), lastErr);
    }

    public static void signApkV2(File unsignedApk, File signedApk,
                                 PrivateKey privateKey, X509Certificate cert) throws Exception {
        String keyAlg = privateKey.getAlgorithm().toUpperCase(Locale.ROOT);
        final int sigAlgId;
        final String jcaSigAlg;
        if ("RSA".equals(keyAlg)) {
            sigAlgId = SIG_ALG_RSA_PKCS1_V1_5_SHA256;
            jcaSigAlg = "SHA256withRSA";
        } else if ("EC".equals(keyAlg) || "ECDSA".equals(keyAlg)) {
            sigAlgId = SIG_ALG_ECDSA_SHA256;
            jcaSigAlg = "SHA256withECDSA";
        } else {
            throw new IOException("Unsupported signing key algorithm: " + keyAlg + " (expected RSA or EC)");
        }

        try (RandomAccessFile raf = new RandomAccessFile(unsignedApk, "r")) {
            long fileLen = raf.length();
            long eocdOff = findEocdOffset(raf);
            byte[] eocd = new byte[(int) (fileLen - eocdOff)];
            raf.seek(eocdOff);
            raf.readFully(eocd);
            ByteBuffer eb = ByteBuffer.wrap(eocd).order(ByteOrder.LITTLE_ENDIAN);
            long cdOffset = eb.getInt(16) & 0xFFFFFFFFL;
            long cdLen = eocdOff - cdOffset;

            // Compute 1 MiB chunked SHA-256 digests over Section 1, Section 3, Section 4
            ByteArrayOutputStream chunkDigests = new ByteArrayOutputStream();
            int chunkCount = 0;
            chunkCount += hashRangeChunks(raf, 0L, cdOffset, chunkDigests);
            chunkCount += hashRangeChunks(raf, cdOffset, cdLen, chunkDigests);
            chunkCount += hashByteArrayChunks(eocd, chunkDigests);

            MessageDigest topMd = MessageDigest.getInstance("SHA-256");
            topMd.update((byte) 0x5a);
            topMd.update(le32(chunkCount));
            topMd.update(chunkDigests.toByteArray());
            byte[] topDigest = topMd.digest();

            // Build signed data
            byte[] digestEntry = concat(le32(sigAlgId), lp32(topDigest));
            byte[] digestsSeq = lp32(digestEntry);
            byte[] certDer = cert.getEncoded();
            byte[] certsSeq = lp32(certDer);
            byte[] addlAttrs = new byte[0];
            byte[] signedData = concat(lp32(digestsSeq), lp32(certsSeq), lp32(addlAttrs));

            // Sign signedData
            java.security.Signature signer = java.security.Signature.getInstance(jcaSigAlg);
            signer.initSign(privateKey);
            signer.update(signedData);
            byte[] sigBytes = signer.sign();

            byte[] sigEntry = concat(le32(sigAlgId), lp32(sigBytes));
            byte[] sigsSeq = lp32(sigEntry);
            byte[] pubKeySpki = cert.getPublicKey().getEncoded();
            byte[] signerObj = concat(lp32(signedData), lp32(sigsSeq), lp32(pubKeySpki));
            byte[] v2BlockValue = lp32(lp32(signerObj));

            // Build APK Signing Block: [size64][pair][size64]["APK Sig Block 42"]
            long pairLen = 4L + v2BlockValue.length;
            long blockSizeField = 8L + pairLen + 8L + 16L;
            ByteArrayOutputStream sb = new ByteArrayOutputStream((int) (8L + blockSizeField));
            sb.write(le64(blockSizeField));
            sb.write(le64(pairLen));
            sb.write(le32(APK_SIG_SCHEME_V2_BLOCK_ID));
            sb.write(v2BlockValue);
            sb.write(le64(blockSizeField));
            sb.write(APK_SIG_BLOCK_MAGIC);
            byte[] signingBlock = sb.toByteArray();

            // Patch EOCD cdOffset += signingBlock.length (validate ZIP32 unsigned 32-bit range)
            long patchedCdOffset = cdOffset + signingBlock.length;
            if (patchedCdOffset > 0xFFFFFFFFL || patchedCdOffset + cdLen + eocd.length > 0xFFFFFFFFL) {
                throw new IOException("Signed APK exceeds 32-bit ZIP offset limit");
            }
            byte[] patchedEocd = eocd.clone();
            ByteBuffer.wrap(patchedEocd).order(ByteOrder.LITTLE_ENDIAN)
                .putInt(16, (int) patchedCdOffset);

            // Stream out final signed APK
            try (BufferedOutputStream out = new BufferedOutputStream(new FileOutputStream(signedApk), 262144)) {
                copyRange(raf, 0L, cdOffset, out);
                out.write(signingBlock);
                copyRange(raf, cdOffset, cdLen, out);
                out.write(patchedEocd);
                out.flush();
            }
        }
    }

    private static int hashRangeChunks(RandomAccessFile raf, long start, long length,
                                       ByteArrayOutputStream outDigests) throws Exception {
        byte[] buf = new byte[CHUNK_SIZE];
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        raf.seek(start);
        long rem = length;
        int chunks = 0;
        while (rem > 0) {
            int want = (int) Math.min(CHUNK_SIZE, rem);
            raf.readFully(buf, 0, want);
            md.reset();
            md.update((byte) 0xa5);
            md.update(le32(want));
            md.update(buf, 0, want);
            outDigests.write(md.digest());
            rem -= want;
            chunks++;
        }
        return chunks;
    }

    private static int hashByteArrayChunks(byte[] data, ByteArrayOutputStream outDigests) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        int off = 0;
        int chunks = 0;
        while (off < data.length) {
            int len = Math.min(CHUNK_SIZE, data.length - off);
            md.reset();
            md.update((byte) 0xa5);
            md.update(le32(len));
            md.update(data, off, len);
            outDigests.write(md.digest());
            off += len;
            chunks++;
        }
        return chunks;
    }

    private static void copyRange(RandomAccessFile raf, long start, long length, OutputStream out) throws IOException {
        byte[] buf = new byte[131072];
        raf.seek(start);
        long rem = length;
        while (rem > 0) {
            int want = (int) Math.min(buf.length, rem);
            int got = raf.read(buf, 0, want);
            if (got <= 0) throw new IOException("Unexpected EOF during APK signing copy");
            out.write(buf, 0, got);
            rem -= got;
        }
    }

    private static byte[] le32(int v) {
        return ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v).array();
    }

    private static byte[] le64(long v) {
        return ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putLong(v).array();
    }

    private static byte[] lp32(byte[] data) {
        byte[] out = new byte[4 + data.length];
        ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN).putInt(0, data.length);
        System.arraycopy(data, 0, out, 4, data.length);
        return out;
    }

    private static byte[] concat(byte[]... parts) {
        int total = 0;
        for (byte[] p : parts) total += p.length;
        byte[] out = new byte[total];
        int pos = 0;
        for (byte[] p : parts) {
            System.arraycopy(p, 0, out, pos, p.length);
            pos += p.length;
        }
        return out;
    }

    private static String sha256Hex(byte[] data) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        byte[] dig = md.digest(data);
        char[] hex = "0123456789abcdef".toCharArray();
        char[] out = new char[dig.length * 2];
        for (int i = 0; i < dig.length; i++) {
            int b = dig[i] & 0xFF;
            out[i * 2] = hex[b >>> 4];
            out[i * 2 + 1] = hex[b & 0x0F];
        }
        return new String(out);
    }

    /* ==================== Android PackageInstaller.Session Handoff ==================== */

    private static void installApkViaSession(final Activity activity, final File signedApk) throws IOException {
        final Context appCtx = activity.getApplicationContext();
        final PackageInstaller installer = appCtx.getPackageManager().getPackageInstaller();
        PackageInstaller.SessionParams params =
            new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setSize(signedApk.length());
        params.setAppPackageName(appCtx.getPackageName());

        final int sessionId = installer.createSession(params);
        final String action = appCtx.getPackageName() + ".ARK_INSTALL_STATUS_" + java.util.UUID.randomUUID();

        BroadcastReceiver receiver = new BroadcastReceiver() {
            @Override
            public void onReceive(Context context, Intent intent) {
                if (intent == null || !action.equals(intent.getAction()) ||
                        intent.getIntExtra(PackageInstaller.EXTRA_SESSION_ID, -1) != sessionId) return;
                int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
                if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                    Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
                    if (confirm != null) {
                        android.content.pm.ResolveInfo resolved = appCtx.getPackageManager().resolveActivity(
                            confirm, android.content.pm.PackageManager.MATCH_SYSTEM_ONLY);
                        if (resolved == null || resolved.activityInfo == null ||
                                (resolved.activityInfo.applicationInfo.flags & android.content.pm.ApplicationInfo.FLAG_SYSTEM) == 0) {
                            Log.w(TAG, "PackageInstaller confirmation target is not a system activity");
                            return;
                        }
                        confirm.setComponent(new android.content.ComponentName(
                            resolved.activityInfo.packageName, resolved.activityInfo.name));
                        confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                        try {
                            context.startActivity(confirm);
                        } catch (Throwable t) {
                            Log.e(TAG, "Failed launching system installer confirmation", t);
                        }
                    }
                    return;
                }
                try {
                    appCtx.unregisterReceiver(this);
                } catch (Throwable ignored) {}
                String msg = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
                Log.i(TAG, "PackageInstaller status=" + status + " msg=" + msg);
            }
        };

        IntentFilter filter = new IntentFilter(action);
        if (Build.VERSION.SDK_INT >= 33) {
            appCtx.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED);
        } else {
            final String permission = appCtx.getPackageName() + ".permission.ARK_INSTALL_CALLBACK";
            if (appCtx.checkSelfPermission(permission) != android.content.pm.PackageManager.PERMISSION_GRANTED) {
                installer.abandonSession(sessionId);
                throw new IOException("Update callback permission is missing; repatch with current ArkPatcher");
            }
            appCtx.registerReceiver(receiver, filter, permission, null);
        }

        PackageInstaller.Session session = null;
        try {
            session = installer.openSession(sessionId);
            try (InputStream in = new BufferedInputStream(new FileInputStream(signedApk), 131072);
                 OutputStream out = session.openWrite("ark_update.apk", 0, signedApk.length())) {
                byte[] buf = new byte[131072];
                int n;
                while ((n = in.read(buf)) > 0) {
                    out.write(buf, 0, n);
                }
                session.fsync(out);
            }

            Intent cbIntent = new Intent(action);
            cbIntent.setPackage(appCtx.getPackageName());
            int piFlags = PendingIntent.FLAG_UPDATE_CURRENT;
            if (Build.VERSION.SDK_INT >= 31) {
                piFlags |= PendingIntent.FLAG_MUTABLE;
            }
            PendingIntent pi = PendingIntent.getBroadcast(appCtx, sessionId, cbIntent, piFlags);
            session.commit(pi.getIntentSender());
        } catch (IOException | RuntimeException e) {
            try { appCtx.unregisterReceiver(receiver); } catch (Throwable ignored) {}
            try { if (session != null) session.abandon(); } catch (Throwable ignored) {}
            throw e;
        } finally {
            if (session != null) {
                try { session.close(); } catch (Throwable ignored) {}
            }
        }
    }
}
