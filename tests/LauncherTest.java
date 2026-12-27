import cove.CoveLauncher;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Collections;
import java.util.concurrent.TimeUnit;

public final class LauncherTest {
    public static void main(String[] args) throws Exception {
        File dir = new File(args[0]);
        File binary = new File(dir, "libcove.so");
        CoveLauncher launcher = new CoveLauncher(dir);
        Files.write(binary.toPath(), ("#!/bin/sh\nif [ \"$1\" = --check ]; then echo 'cove-linux: seccomp/SIGSYS round-trip OK' >&2; exit 0; fi\n" +
            "[ -z \"${COVE_PARENT_ONLY+x}\" ] && [ \"$HOME\" = /root ] || exit 42\n" +
            "printf '%s\\n' \"$@\"; echo diagnostic >&2; exit 23\n").getBytes(StandardCharsets.UTF_8));
        if (!binary.setExecutable(true)) throw new IOException("chmod failed");
        launcher.check();
        Process p = launcher.start(dir, "/work", Collections.singletonList("/a b:/work"),
                                   Arrays.asList("/bin/sh", "-c", "echo two words", ""));
        if (!p.waitFor(5, TimeUnit.SECONDS) || p.exitValue() != 23) throw new AssertionError("exit");
        String actual = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        String expected = "--supervise\n-0\n-r\n" + dir + "\n-b\n/dev/null:/dev/null\n-b\n/a b:/work\n-w\n/work\n--\n/bin/sh\n-c\necho two words\n\n";
        if (!actual.equals(expected)) throw new AssertionError(actual);
        if (!new String(p.getErrorStream().readAllBytes(), StandardCharsets.UTF_8).equals("diagnostic\n"))
            throw new AssertionError("stderr");
        Files.write(binary.toPath(), "#!/bin/sh\necho ready\nexec sleep 10\n".getBytes(StandardCharsets.UTF_8));
        Process pending = launcher.start(dir, "/", Collections.emptyList(), Arrays.asList("/bin/sh"));
        try {
            if (pending.getInputStream().read() != 'r') throw new AssertionError("not started");
            if (!launcher.cancel(pending) || pending.isAlive()) throw new AssertionError("cancel");
            if (!launcher.cancel(pending)) throw new AssertionError("already exited");
        } finally { if (pending.isAlive()) pending.destroyForcibly(); }
        Files.write(binary.toPath(), "#!/bin/sh\nexit 0\n".getBytes(StandardCharsets.UTF_8));
        try { launcher.check(); throw new AssertionError("silent check"); } catch (IOException expectedError) { }
        System.out.println("Launcher argv, environment, streams, status and gate OK");
    }
}
