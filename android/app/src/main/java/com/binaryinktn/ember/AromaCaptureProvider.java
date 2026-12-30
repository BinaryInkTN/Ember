package com.binaryinktn.ember;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

/**
 * Minimal file provider for camera capture output. Files are restricted to the
 * app's private cache/captures directory and are only reachable through the
 * temporary grant attached to the camera intent.
 */
public class AromaCaptureProvider extends ContentProvider {
    private static final String[] COLUMNS = {
        OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE
    };

    private File captureDir() {
        File dir = new File(getContext().getCacheDir(), "captures");
        if (!dir.exists()) {
            //noinspection ResultOfMethodCallIgnored
            dir.mkdirs();
        }
        return dir;
    }

    private File resolveFile(Uri uri) throws FileNotFoundException {
        if (uri == null || uri.getLastPathSegment() == null) {
            throw new FileNotFoundException("Missing capture path");
        }
        String name = uri.getLastPathSegment();
        if (name.isEmpty() || name.equals(".") || name.equals("..") ||
            name.indexOf('/') >= 0 || name.indexOf('\\') >= 0) {
            throw new FileNotFoundException("Invalid capture path");
        }
        try {
            File base = captureDir().getCanonicalFile();
            File file = new File(base, name).getCanonicalFile();
            if (!file.getPath().startsWith(base.getPath() + File.separator)) {
                throw new FileNotFoundException("Capture path escapes cache");
            }
            return file;
        } catch (FileNotFoundException e) {
            throw e;
        } catch (Exception e) {
            throw new FileNotFoundException("Invalid capture path");
        }
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        File file = resolveFile(uri);
        int flags = ParcelFileDescriptor.MODE_READ_WRITE |
                    ParcelFileDescriptor.MODE_CREATE |
                    ParcelFileDescriptor.MODE_TRUNCATE;
        if ("r".equals(mode)) {
            flags = ParcelFileDescriptor.MODE_READ_ONLY;
        } else if ("w".equals(mode) || "wt".equals(mode)) {
            flags = ParcelFileDescriptor.MODE_WRITE_ONLY |
                    ParcelFileDescriptor.MODE_CREATE |
                    ParcelFileDescriptor.MODE_TRUNCATE;
        } else if ("wa".equals(mode)) {
            flags = ParcelFileDescriptor.MODE_WRITE_ONLY |
                    ParcelFileDescriptor.MODE_CREATE |
                    ParcelFileDescriptor.MODE_APPEND;
        } else if ("rw".equals(mode)) {
            flags = ParcelFileDescriptor.MODE_READ_WRITE |
                    ParcelFileDescriptor.MODE_CREATE;
        } else if ("rwt".equals(mode)) {
            flags = ParcelFileDescriptor.MODE_READ_WRITE |
                    ParcelFileDescriptor.MODE_CREATE |
                    ParcelFileDescriptor.MODE_TRUNCATE;
        }
        return ParcelFileDescriptor.open(file, flags);
    }

    @Override
    public String getType(Uri uri) {
        return "image/jpeg";
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection,
                        String[] selectionArgs, String sortOrder) {
        File file;
        try {
            file = resolveFile(uri);
        } catch (FileNotFoundException e) {
            return null;
        }
        String[] requested = projection != null ? projection : COLUMNS;
        String[] out = new String[requested.length];
        Object[] values = new Object[requested.length];
        for (int i = 0; i < requested.length; i++) {
            out[i] = requested[i];
            if (OpenableColumns.DISPLAY_NAME.equals(requested[i])) {
                values[i] = file.getName();
            } else if (OpenableColumns.SIZE.equals(requested[i])) {
                values[i] = file.exists() ? file.length() : 0L;
            } else {
                values[i] = null;
            }
        }
        MatrixCursor cursor = new MatrixCursor(out, 1);
        cursor.addRow(values);
        return cursor;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        return null;
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        try {
            File file = resolveFile(uri);
            return file.delete() ? 1 : 0;
        } catch (FileNotFoundException e) {
            return 0;
        }
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection,
                      String[] selectionArgs) {
        return 0;
    }
}
