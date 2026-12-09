package android.os;
import com.iisacc.iifileprovider.test.ScopeHarness;
public final class ParcelFileDescriptor {
    private final int descriptor;
    private final boolean failGet;
    private final boolean failClose;
    private final boolean failPeer;
    private final boolean detectable;
    public boolean closed, checked;
    public String closeError;
    public ParcelFileDescriptor(int descriptor, boolean failGet, boolean failClose, boolean failPeer, boolean detectable) {
        this.descriptor = descriptor;
        this.failGet = failGet;
        this.failClose = failClose;
        this.failPeer = failPeer;
        this.detectable = detectable;
    }
    public int getFd() {
        if (failGet) throw new IllegalStateException("getFd failure");
        return descriptor;
    }
    public void checkError() {
        checked = true;
        if (failPeer) throw new IllegalStateException("remote provider error");
    }
    public boolean canDetectErrors() { return detectable; }
    public void close() {
        if (!closed) ScopeHarness.nativeClose(descriptor);
        closed = true;
        if (failClose) throw new IllegalStateException("close failure");
    }
    public void closeWithError(String message) {
        closeError = message;
        close();
    }
}
