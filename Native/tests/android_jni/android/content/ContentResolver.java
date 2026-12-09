package android.content;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
public final class ContentResolver {
    public final int descriptor;
    public final boolean deny, failDetach, failClose, failPeer, detectable;
    public String mode;
    public ParcelFileDescriptor parcel;
    public ContentResolver(int descriptor, boolean deny, boolean failDetach) {
        this(descriptor, deny, failDetach, false);
    }
    public ContentResolver(int descriptor, boolean deny, boolean failDetach, boolean failClose) {
        this(descriptor, deny, failDetach, failClose, false);
    }
    public ContentResolver(int descriptor, boolean deny, boolean failDetach, boolean failClose, boolean failPeer) {
        this(descriptor, deny, failDetach, failClose, failPeer, true);
    }
    public ContentResolver(int descriptor, boolean deny, boolean failDetach, boolean failClose, boolean failPeer, boolean detectable) {
        this.descriptor = descriptor;
        this.deny = deny;
        this.failDetach = failDetach;
        this.failClose = failClose;
        this.failPeer = failPeer;
        this.detectable = detectable;
    }
    public ParcelFileDescriptor openFileDescriptor(Uri uri, String mode) {
        if (deny) throw new SecurityException("권한 거부 🧪");
        this.mode = mode;
        this.parcel = new ParcelFileDescriptor(descriptor, failDetach, failClose, failPeer, detectable);
        return parcel;
    }
}
