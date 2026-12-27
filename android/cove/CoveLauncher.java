package cove;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.concurrent.TimeUnit;

/** Process launcher for Android API 26+. Call check() on a worker thread before selecting Cove. */
public final class CoveLauncher {
    private final File binary;

    public CoveLauncher(File nativeLibraryDir) {
        binary = new File(nativeLibraryDir, "libcove.so").getAbsoluteFile();
    }

    private ProcessBuilder builder(List<String> argv) throws IOException {
        if (!binary.isFile() || !binary.canExecute()) throw new IOException("Not executable: " + binary);
        ProcessBuilder pb = new ProcessBuilder(argv);
        Map<String, String> env = pb.environment();
        env.clear();
        env.put("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
        env.put("HOME", "/root");
        env.put("TMPDIR", "/tmp");
        env.put("LC_ALL", "C");
        return pb;
    }

    public void check() throws IOException, InterruptedException {
        Process p = builder(Arrays.asList(binary.getPath(), "--check")).start();
        try (InputStream err = p.getErrorStream(); InputStream out = p.getInputStream()) {
            p.getOutputStream().close();
            if (!p.waitFor(10, TimeUnit.SECONDS)) throw new IOException("Cove --check timed out");
            byte[] buffer = new byte[1024];
            int n = 0, read;
            while (n < buffer.length && (read = err.read(buffer, n, buffer.length - n)) > 0) n += read;
            String text = new String(buffer, 0, n, StandardCharsets.UTF_8).trim();
            if (p.exitValue() != 0 || out.read() != -1 || !text.equals("cove-linux: seccomp/SIGSYS round-trip OK"))
                throw new IOException("Cove --check exit " + p.exitValue() + ": " + text);
        } finally {
            if (p.isAlive()) p.destroyForcibly().waitFor();
        }
    }

    /** Send TERM to the supervisor. A timeout does not imply that cleanup succeeded. */
    public boolean cancel(Process process) throws InterruptedException {
        if (process.isAlive()) process.destroy();
        return process.waitFor(3, TimeUnit.SECONDS);
    }

    /** The caller owns stdin and must drain both output streams concurrently. */
    public Process start(File rootfs, String cwd, List<String> binds, List<String> command) throws IOException {
        if (!rootfs.isAbsolute() || !rootfs.isDirectory() || !cwd.startsWith("/") ||
            command.isEmpty() || command.get(0).isEmpty() || binds.size() > 7)
            throw new IllegalArgumentException("Invalid root, cwd, command or bind count");
        List<String> argv = new ArrayList<>(Arrays.asList(binary.getPath(), "--supervise", "-0", "-r", rootfs.getPath(),
                                                        "-b", "/dev/null:/dev/null"));
        for (String bind : binds) {
            if (!bind.startsWith("/") || bind.indexOf(':') != bind.lastIndexOf(':'))
                throw new IllegalArgumentException("Invalid bind");
            argv.add("-b");
            argv.add(bind);
        }
        argv.addAll(Arrays.asList("-w", cwd, "--"));
        argv.addAll(command);
        return builder(argv).start();
    }
}
