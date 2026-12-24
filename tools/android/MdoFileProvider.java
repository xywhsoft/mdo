package org.xserver.android;

import android.app.Activity;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Intent;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructStat;
import android.webkit.MimeTypeMap;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileNotFoundException;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.UUID;

/** An explicit foreground gesture grants access to one file, never a directory tree. */
public final class MdoFileProvider extends ContentProvider {
    private static final LinkedHashMap<Uri,Grant> grants = new LinkedHashMap<>();
    private static final class Grant {
        final File file;
        final boolean edit;
        final String mime;
        final long device, inode, expires;
        Grant(File file, boolean edit) throws Exception {
            this.file = file;
            this.edit = edit;
            StructStat stat = Os.lstat(file.getPath());
            if (!OsConstants.S_ISREG(stat.st_mode)) throw new FileNotFoundException();
            device = stat.st_dev;
            inode = stat.st_ino;
            String name = file.getName();
            String ext = name.substring(name.lastIndexOf('.') + 1).toLowerCase(Locale.ROOT);
            String type = MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext);
            mime = type != null ? type : edit ? "text/plain" : "application/octet-stream";
            expires = SystemClock.elapsedRealtime() + 12 * 60 * 60 * 1000L;
        }
    }

    static void launch(Activity activity, String action, String path, boolean parent) throws Exception {
        File original = new File(path);
        if (!original.isAbsolute() || activity.isFinishing() || activity.isDestroyed()) throw new IllegalArgumentException();
        File file = original.getCanonicalFile();
        if ("reveal".equals(action)) {
            File dir = file.getParentFile();
            String base = Environment.getExternalStorageDirectory().getCanonicalPath();
            if (dir == null || !dir.isDirectory() || !(dir.getPath().equals(base) || dir.getPath().startsWith(base + "/")))
                throw new FileNotFoundException();
            String relative = dir.getPath().equals(base) ? "" : dir.getPath().substring(base.length() + 1);
            Uri folder = DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:" + relative);
            activity.startActivity(new Intent(Intent.ACTION_VIEW).setDataAndType(folder, DocumentsContract.Document.MIME_TYPE_DIR));
            return;
        }
        boolean edit = "edit".equals(action);
        if (parent || (!edit && !"open".equals(action))) throw new IllegalArgumentException();
        Grant grant = new Grant(file, edit);
        Uri uri = new Uri.Builder().scheme("content").authority(activity.getPackageName() + ".mdo.files")
            .appendPath(UUID.randomUUID().toString()).appendPath(file.getName()).build();
        synchronized (grants) {
            if (grants.size() >= 128) grants.remove(grants.keySet().iterator().next());
            grants.put(uri, grant);
        }
        Intent intent = new Intent(edit ? Intent.ACTION_EDIT : Intent.ACTION_VIEW).setDataAndType(uri, grant.mime)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | (edit ? Intent.FLAG_GRANT_WRITE_URI_PERMISSION : 0));
        try { activity.startActivity(intent); }
        catch (RuntimeException e) { synchronized (grants) { grants.remove(uri); } throw e; }
    }

    private static Grant lookup(Uri uri) {
        synchronized (grants) {
            Grant grant = grants.get(uri);
            if (grant != null && SystemClock.elapsedRealtime() >= grant.expires) { grants.remove(uri); return null; }
            return grant;
        }
    }
    @Override public boolean onCreate() { return true; }
    @Override public String getType(Uri uri) { Grant grant = lookup(uri); return grant == null ? null : grant.mime; }
    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] args, String order) {
        Grant grant = lookup(uri);
        if (grant == null) return null;
        if (projection == null) projection = new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        MatrixCursor cursor = new MatrixCursor(projection, 1);
        MatrixCursor.RowBuilder row = cursor.newRow();
        for (String key : projection) {
            if (OpenableColumns.DISPLAY_NAME.equals(key)) row.add(grant.file.getName());
            else if (OpenableColumns.SIZE.equals(key)) row.add(grant.file.length());
            else row.add(null);
        }
        return cursor;
    }
    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        Grant grant = lookup(uri);
        if (grant == null || (!grant.edit && !"r".equals(mode))) throw new FileNotFoundException();
        int flags;
        switch (mode) {
            case "r": flags = OsConstants.O_RDONLY; break;
            case "rw": case "rwt": flags = OsConstants.O_RDWR; break;
            case "w": case "wt": flags = OsConstants.O_WRONLY; break;
            case "wa": flags = OsConstants.O_APPEND | OsConstants.O_WRONLY; break;
            default: throw new FileNotFoundException();
        }
        FileDescriptor fd = null;
        try {
            fd = Os.open(grant.file.getPath(), flags | OsConstants.O_NOFOLLOW | OsConstants.O_NONBLOCK, 0);
            StructStat st = Os.fstat(fd);
            if (st.st_dev != grant.device || st.st_ino != grant.inode || !OsConstants.S_ISREG(st.st_mode))
                throw new FileNotFoundException();
            // Check identity before allowing an editor to truncate a file.
            if ("w".equals(mode) || mode.endsWith("t")) Os.ftruncate(fd, 0);
            return ParcelFileDescriptor.dup(fd);
        } catch (Exception e) { throw new FileNotFoundException(); }
        finally { if (fd != null) try { Os.close(fd); } catch (Exception ignored) {} }
    }
    @Override public Uri insert(Uri u, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri u, String where, String[] args) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri u, ContentValues v, String where, String[] args) { throw new UnsupportedOperationException(); }
}
