package com.iisacc.iifileprovider.test;
import android.content.ContentResolver;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

/** Host JVM test with an Android-shaped provider; does not claim device validation. */
public final class ScopeHarness {
    public static native int nativeOpen(String path);
    public static native int nativeClose(int descriptor);
    public static native boolean nativeValid(int descriptor);
    public static native long nativeAcquire(ContentResolver resolver, String uri, String mode,
                                            int[] descriptor, String[] diagnostic);
    public static native boolean nativeRelease(long scope, byte[] failure, boolean checkPeer, String[] diagnostic);
    public static native boolean nativeReleaseWorker(long scope, byte[] failure, boolean checkPeer, String[] diagnostic);
    private static void check(boolean ok, String message) { if (!ok) throw new AssertionError(message); }
    public static void main(String[] args) throws Exception {
        System.load(args[0]);
        Path file = Path.of(args[1], "android-jni-document");
        Files.write(file, new byte[]{1, 2, 3});
        String[] diagnostic = new String[2];
        int[] output = new int[1];
        int fd = nativeOpen(file.toString());
        check(fd >= 0, "open fixture");
        ContentResolver granted = new ContentResolver(fd, false, false);
        long scope = nativeAcquire(granted, "content://example/document/1", "r", output, diagnostic);
        check(scope != 0 && output[0] == fd && !granted.parcel.closed, "borrowed descriptor held by parcel");
        check("r".equals(granted.mode), "read mode");
        check(nativeRelease(scope, new byte[0], false, diagnostic) && granted.parcel.closed && !nativeValid(fd), "lease closes parcel");

        fd = nativeOpen(file.toString());
        ContentResolver writer = new ContentResolver(fd, false, false);
        scope = nativeAcquire(writer, "content://example/document/2", "rw", output, diagnostic);
        check(scope != 0 && "rw".equals(writer.mode), "write mode");
        String failure = "기록 실패 🧪";
        check(nativeReleaseWorker(scope, failure.getBytes(StandardCharsets.UTF_8), false, diagnostic), "worker error release");
        check(failure.equals(writer.parcel.closeError) && !nativeValid(fd), "Unicode error reaches provider");

        fd = nativeOpen(file.toString());
        ContentResolver denied = new ContentResolver(fd, true, false);
        scope = nativeAcquire(denied, "content://example/document/3", "r", output, diagnostic);
        check(scope == 0 && "scope_denied".equals(diagnostic[0]) && diagnostic[1].contains("권한 거부 🧪"), "Unicode exception diagnostic");
        nativeClose(fd);

        fd = nativeOpen(file.toString());
        ContentResolver failed = new ContentResolver(fd, false, true);
        scope = nativeAcquire(failed, "content://example/document/4", "r", output, diagnostic);
        check(scope == 0 && failed.parcel.closed && !nativeValid(fd), "failed getFd closes parcel");

        fd = nativeOpen(file.toString());
        ContentResolver invalid = new ContentResolver(fd, false, false);
        scope = nativeAcquire(invalid, "file:///unsafe", "r", output, diagnostic);
        check(scope == 0 && "invalid_uri".equals(diagnostic[0]) && invalid.parcel == null, "invalid URI");
        nativeClose(fd);

        fd = nativeOpen(file.toString());
        ContentResolver streamed = new ContentResolver(fd, false, false);
        scope = nativeAcquire(streamed, "content://example/document/5", "w", output, diagnostic);
        check(scope != 0 && "w".equals(streamed.mode), "explicit provider write mode");
        check(nativeRelease(scope, new byte[0], false, diagnostic), "stream release");

        fd = nativeOpen(file.toString());
        ContentResolver closeFailure = new ContentResolver(fd, false, false, true);
        scope = nativeAcquire(closeFailure, "content://example/document/6", "r", output, diagnostic);
        check(scope != 0, "close failure fixture");
        check(!nativeRelease(scope, new byte[0], false, diagnostic), "provider close failure is reported");
        check("close_failed".equals(diagnostic[0]) && !nativeValid(fd), "failed provider close retires descriptor");

        fd = nativeOpen(file.toString());
        ContentResolver peerFailure = new ContentResolver(fd, false, false, false, true);
        scope = nativeAcquire(peerFailure, "content://example/document/7", "r", output, diagnostic);
        check(scope != 0, "peer failure fixture");
        check(!nativeRelease(scope, new byte[0], true, diagnostic), "provider peer error is reported");
        check("peer_error".equals(diagnostic[0]) && peerFailure.parcel.checked && peerFailure.parcel.closed && !nativeValid(fd), "peer check closes parcel");

        fd = nativeOpen(file.toString());
        ContentResolver noPeer = new ContentResolver(fd, false, false, false, false, false);
        scope = nativeAcquire(noPeer, "content://example/document/8", "r", output, diagnostic);
        check(scope != 0, "peer capability fixture");
        check(!nativeRelease(scope, new byte[0], true, diagnostic), "missing peer detection is reported");
        check("peer_check_unavailable".equals(diagnostic[0]) && noPeer.parcel.closed && !nativeValid(fd), "unavailable peer check closes parcel");

        fd = nativeOpen(file.toString());
        ContentResolver noSignal = new ContentResolver(fd, false, false, false, false, false);
        scope = nativeAcquire(noSignal, "content://example/document/9", "rw", output, diagnostic);
        check(scope != 0, "error signal capability fixture");
        check(!nativeRelease(scope, "write failure".getBytes(StandardCharsets.UTF_8), false, diagnostic), "unavailable error signal is reported");
        check("error_signal_unavailable".equals(diagnostic[0]) && noSignal.parcel.closed && !nativeValid(fd), "unavailable signal closes parcel");
    }
}
