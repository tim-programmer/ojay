// Module POSIX (Linux on x86-64 and AArch64): files, directories, pipes, processes,
// time and errno through the C library.
// SKIP: static
// SKIP: arm32
// SKIP: riscv
#import "Basic";
#import "POSIX";

c_text :: (s: *u8) -> string {
    t: string;
    t.data = s;
    t.count = c_style_strlen(s);
    return t;
}

main :: () {
    // Files: write, seek, read back, stat.
    dir := tprint("/tmp/ojay_posix_test_%", getpid());
    print("mkdir %\n", mkdir(to_c_string(dir), 0x1ED));
    name := tprint("%/data.txt", dir);
    fd := open(to_c_string(name), O_CREAT | O_RDWR | O_TRUNC, cast(u32) 0x1A4);
    print("open %\n", fd >= 0);
    text := "hello, posix\n";
    print("write %\n", write(fd, text.data, xx text.count));
    print("lseek %\n", lseek(fd, 7, SEEK_SET));
    buffer: [32] u8;
    n := read(fd, buffer.data, xx buffer.count);
    print("read % \"%\"\n", n, c_text_n(buffer.data, n));
    print("pread % \"%\"\n", pread(fd, buffer.data, 5, 0), c_text_n(buffer.data, 5));
    st: stat_t;
    print("fstat % size % regular % dir %\n", fstat(fd, *st), st.st_size, S_ISREG(st.st_mode), S_ISDIR(st.st_mode));
    print("close %\n", close(fd));
    print("stat dir % %\n", stat(to_c_string(dir), *st), S_ISDIR(st.st_mode));
    print("access %\n", access(to_c_string(name), R_OK | W_OK));

    // writev: two buffers in one call.
    fd = open(to_c_string(name), O_WRONLY | O_APPEND);
    parts: [2] iovec;
    a := "more ";
    b := "text\n";
    parts[0] = .{a.data, xx a.count};
    parts[1] = .{b.data, xx b.count};
    print("writev %\n", writev(fd, parts.data, 2));
    close(fd);
    stat(to_c_string(name), *st);
    print("size now %\n", st.st_size);

    // errno.
    print("open missing % errno ENOENT %\n", open("/nonexistent/ojay/x", O_RDONLY), errno() == ENOENT);
    print("strerror \"%\"\n", c_text(strerror(ENOENT)));
    set_errno(0);
    print("errno now %\n", errno());

    // A directory listing.
    other := tprint("%/second.txt", dir);
    close(creat(to_c_string(other), 0x1A4));
    d := opendir(to_c_string(dir));
    names: [..] string;
    while true {
        entry := readdir(d);
        if !entry  break;
        entry_name := copy_string(c_text(entry.d_name.data));
        if entry_name == "." || entry_name == ".."  continue;
        array_add(*names, entry_name);
        if entry.d_type != DT_REG  print("% is not a regular file\n", entry_name);
    }
    closedir(d);
    if names.count == 2 && compare(names[0], names[1]) > 0  swap(*names[0], *names[1]);
    print("entries %\n", names);
    print("unlink % %\n", unlink(to_c_string(name)), unlink(to_c_string(other)));
    print("rmdir %\n", rmdir(to_c_string(dir)));
    print("gone %\n", access(to_c_string(dir), F_OK) == -1 && errno() == ENOENT);

    // A pipe, with poll.
    fds: [2] s32;
    print("pipe %\n", pipe(*fds));
    p: pollfd;
    p.fd = fds[0];
    p.events = POLLIN;
    print("poll empty %\n", poll(*p, 1, 0));
    write(fds[1], "ping".data, 4);
    print("poll ready % %\n", poll(*p, 1, 0), (p.revents & POLLIN) != 0);
    n = read(fds[0], buffer.data, xx buffer.count);
    print("pipe read \"%\"\n", c_text_n(buffer.data, n));
    close(fds[0]);
    close(fds[1]);

    // Processes.
    print("pid % ppid %\n", getpid() > 0, getppid() > 0);
    child := fork();
    if child == 0  _exit(7);
    status: s32;
    print("waitpid % exited % status %\n", waitpid(child, *status, 0) == child, WIFEXITED(status), WEXITSTATUS(status));
    print("setenv %\n", setenv("OJAY_POSIX_TEST", "value", 1));
    print("getenv %\n", c_text(getenv("OJAY_POSIX_TEST")));
    unsetenv("OJAY_POSIX_TEST");
    print("unset %\n", getenv("OJAY_POSIX_TEST") == null);
    u: utsname;
    print("uname % %\n", uname(*u), c_text(u.sysname.data));
    print("page size %\n", sysconf(_SC_PAGESIZE) >= 4096);
    cwd: [4096] u8;
    print("getcwd %\n", getcwd(cwd.data, xx cwd.count) != null);

    // Time.
    print("time %\n", time(null) > 1700000000);
    t0, t1: timespec;
    clock_gettime(CLOCK_MONOTONIC, *t0);
    pause := timespec.{0, 2_000_000};
    print("nanosleep %\n", nanosleep(*pause, null));
    clock_gettime(CLOCK_MONOTONIC, *t1);
    elapsed := (t1.tv_sec - t0.tv_sec) * 1_000_000_000 + t1.tv_nsec - t0.tv_nsec;
    print("slept % ms or more %\n", 2, elapsed >= 2_000_000);
    tv: timeval;
    print("gettimeofday % %\n", gettimeofday(*tv, null), tv.tv_sec > 1700000000);
    when: time_t = 86400 * 365 + 3661;  // 1971-01-01 01:01:01 UTC
    date: tm;
    gmtime_r(*when, *date);
    print("gmtime % % % % % % wday %\n", date.tm_year + 1900, date.tm_mon + 1, date.tm_mday, date.tm_hour, date.tm_min,
          date.tm_sec, date.tm_wday);
    print("timegm %\n", timegm(*date));
    formatted: [64] u8;
    count := strftime(formatted.data, xx formatted.count, "%Y-%m-%d %H:%M:%S", *date);
    print("strftime \"%\"\n", c_text_n(formatted.data, xx count));
}

c_text_n :: (s: *u8, n: s64) -> string {
    t: string;
    t.data = s;
    t.count = n;
    return t;
}
