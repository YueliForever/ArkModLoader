package org.arkmodloader.bridge;

import android.content.Context;
import android.os.Build;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.util.AtomicFile;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.util.Arrays;

import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;

/** Called from NetService workers. No secrets in shared mod data, logs or backups. */
public final class ArkNetCredentials {
    private static final String PROVIDER = "AndroidKeyStore";
    private static final String ALIAS = "org.arkmodloader.net.v1";
    private static final int IV_LENGTH = 12;
    private static final int MAX_SIZE = 32768;

    private ArkNetCredentials() {}

    private static SecretKey key(boolean create) throws Exception {
        KeyStore store = KeyStore.getInstance(PROVIDER);
        store.load(null);
        SecretKey current = (SecretKey) store.getKey(ALIAS, null);
        if (current != null) return current;
        if (!create) throw new IOException("No credential key");
        KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, PROVIDER);
        generator.init(new KeyGenParameterSpec.Builder(ALIAS,
                KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256)
                .build());
        return generator.generateKey();
    }

    // null means absent. Exceptions are converted to a generic error at the JNI boundary.
    public static synchronized byte[] access(Context app, String scope, String op, byte[] value) throws Exception {
        if (Build.VERSION.SDK_INT < 23 || !scope.matches("[0-9a-f]{64}")) {
            throw new IOException("Credential store unavailable");
        }
        File root = app.getNoBackupFilesDir();
        if (root == null) throw new IOException("No private store");
        File dir = new File(root, "ark_net_v1");
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("No private store");
        File path = new File(dir, scope);
        AtomicFile record = new AtomicFile(path);
        if ("clear".equals(op)) {
            record.delete();
            if (path.exists() || new File(path + ".bak").exists()) throw new IOException("Delete failed");
            return new byte[0];
        }

        byte[] aad = scope.getBytes(StandardCharsets.US_ASCII);
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        if ("load".equals(op)) {
            byte[] blob;
            try {
                blob = record.readFully();
            } catch (FileNotFoundException missing) {
                if (path.exists() || new File(path + ".bak").exists()) throw missing;
                return null;
            }
            if (blob.length <= IV_LENGTH + 16 || blob.length > MAX_SIZE + IV_LENGTH + 16) {
                throw new IOException("Invalid record");
            }
            cipher.init(Cipher.DECRYPT_MODE, key(false), new GCMParameterSpec(128, blob, 0, IV_LENGTH));
            cipher.updateAAD(aad);
            return cipher.doFinal(blob, IV_LENGTH, blob.length - IV_LENGTH);
        }
        if (!"save".equals(op) || value.length == 0 || value.length > MAX_SIZE) {
            throw new IOException("Invalid credential operation");
        }
        cipher.init(Cipher.ENCRYPT_MODE, key(true));
        cipher.updateAAD(aad);
        byte[] iv = cipher.getIV();
        if (iv == null || iv.length != IV_LENGTH) throw new IOException("Invalid IV");
        byte[] encrypted = cipher.doFinal(value);
        byte[] blob = Arrays.copyOf(iv, IV_LENGTH + encrypted.length);
        System.arraycopy(encrypted, 0, blob, IV_LENGTH, encrypted.length);
        FileOutputStream out = record.startWrite();
        try {
            out.write(blob);
            record.finishWrite(out);
        } catch (Exception failed) {
            record.failWrite(out);
            throw failed;
        }
        if (!Arrays.equals(record.readFully(), blob)) throw new IOException("Write failed");
        return new byte[0];
    }
}
