// Module POSIX: the common C library and POSIX calls of Linux on x86-64 and
// AArch64, as #foreign declarations of the C library's functions with its
// types, struct layouts and constants (glibc's). Where the two differ
// (struct stat, nlink_t, blksize_t, O_DIRECTORY, O_NOFOLLOW) the `#if CPU`
// blocks give each its own. The names are C's, except `struct stat`, which is
// stat_t here (stat is the function). tools/check_c_abi.py checks every
// declaration here against each target's C headers: the functions'
// signatures, the structs' sizes and member offsets, and the constants'
// values.
//
// C macros are procedures: S_ISDIR(mode), WEXITSTATUS(status), ...; errno is
// errno() (and set_errno(value)).

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the POSIX module is for Linux on x86-64 and AArch64 (its struct layouts and constants are those targets')";

libc :: #system_library "libc";

// ------------------------------------------------------------------ types

off_t     :: s64;
ssize_t   :: s64;
size_t    :: u64;
pid_t     :: s32;
uid_t     :: u32;
gid_t     :: u32;
mode_t    :: u32;
time_t    :: s64;
clockid_t :: s32;
dev_t     :: u64;
ino_t     :: u64;
blkcnt_t  :: s64;
nfds_t    :: u64;
suseconds_t :: s64;

timespec :: struct {
    tv_sec: time_t;
    tv_nsec: s64;
}

timeval :: struct {
    tv_sec: time_t;
    tv_usec: suseconds_t;
}

#if CPU == .ARM64 {
    nlink_t   :: u32;
    blksize_t :: s32;

    // struct stat (the generic layout of AArch64)
    stat_t :: struct {
        st_dev: dev_t;
        st_ino: ino_t;
        st_mode: mode_t;
        st_nlink: nlink_t;
        st_uid: uid_t;
        st_gid: gid_t;
        st_rdev: dev_t;
        __pad1: u64;
        st_size: off_t;
        st_blksize: blksize_t;
        __pad2: s32;
        st_blocks: blkcnt_t;
        st_atim: timespec;
        st_mtim: timespec;
        st_ctim: timespec;
        __glibc_reserved: [2] s32;
    }
} else {
    nlink_t   :: u64;
    blksize_t :: s64;

    // struct stat
    stat_t :: struct {
        st_dev: dev_t;
        st_ino: ino_t;
        st_nlink: nlink_t;
        st_mode: mode_t;
        st_uid: uid_t;
        st_gid: gid_t;
        __pad0: s32;
        st_rdev: dev_t;
        st_size: off_t;
        st_blksize: blksize_t;
        st_blocks: blkcnt_t;
        st_atim: timespec;
        st_mtim: timespec;
        st_ctim: timespec;
        __glibc_reserved: [3] s64;
    }
}

// struct tm (localtime_r, gmtime_r, mktime, strftime)
tm :: struct {
    tm_sec: s32;
    tm_min: s32;
    tm_hour: s32;
    tm_mday: s32;
    tm_mon: s32;    // 0..11
    tm_year: s32;   // years since 1900
    tm_wday: s32;   // 0 = Sunday
    tm_yday: s32;
    tm_isdst: s32;
    tm_gmtoff: s64;
    tm_zone: *u8;
}

utsname :: struct {
    sysname: [65] u8;
    nodename: [65] u8;
    release: [65] u8;
    version: [65] u8;
    machine: [65] u8;
    domainname: [65] u8;
}

// struct dirent (readdir)
dirent :: struct {
    d_ino: ino_t;
    d_off: off_t;
    d_reclen: u16;
    d_type: u8;     // DT_REG, DT_DIR, ...
    d_name: [256] u8;  // zero-terminated
}

// A directory stream (opendir): only used through pointers.
DIR :: struct {}

pollfd :: struct {
    fd: s32;
    events: s16;
    revents: s16;
}

// A signal handler (signal).
sighandler_t :: #type (sig: s32) #c_call;

iovec :: struct {
    iov_base: *void;
    iov_len: size_t;
}

// ------------------------------------------------------------------ files

open      :: (path: *u8, flags: s32, mode: ..) -> s32 #foreign libc;  // mode (a mode_t) with O_CREAT
openat    :: (dirfd: s32, path: *u8, flags: s32, mode: ..) -> s32 #foreign libc;
creat     :: (path: *u8, mode: mode_t) -> s32 #foreign libc;
close     :: (fd: s32) -> s32 #foreign libc;
read      :: (fd: s32, buffer: *void, count: size_t) -> ssize_t #foreign libc;
write     :: (fd: s32, buffer: *void, count: size_t) -> ssize_t #foreign libc;
pread     :: (fd: s32, buffer: *void, count: size_t, offset: off_t) -> ssize_t #foreign libc;
pwrite    :: (fd: s32, buffer: *void, count: size_t, offset: off_t) -> ssize_t #foreign libc;
readv     :: (fd: s32, iov: *iovec, count: s32) -> ssize_t #foreign libc;
writev    :: (fd: s32, iov: *iovec, count: s32) -> ssize_t #foreign libc;
lseek     :: (fd: s32, offset: off_t, whence: s32) -> off_t #foreign libc;
fsync     :: (fd: s32) -> s32 #foreign libc;
ftruncate :: (fd: s32, length: off_t) -> s32 #foreign libc;
truncate  :: (path: *u8, length: off_t) -> s32 #foreign libc;
dup       :: (fd: s32) -> s32 #foreign libc;
dup2      :: (fd: s32, new_fd: s32) -> s32 #foreign libc;
pipe      :: (fds: *[2] s32) -> s32 #foreign libc;
fcntl     :: (fd: s32, command: s32, arg: ..) -> s32 #foreign libc;
isatty    :: (fd: s32) -> s32 #foreign libc;

stat      :: (path: *u8, buf: *stat_t) -> s32 #foreign libc;
fstat     :: (fd: s32, buf: *stat_t) -> s32 #foreign libc;
lstat     :: (path: *u8, buf: *stat_t) -> s32 #foreign libc;
access    :: (path: *u8, mode: s32) -> s32 #foreign libc;
chmod     :: (path: *u8, mode: mode_t) -> s32 #foreign libc;
fchmod    :: (fd: s32, mode: mode_t) -> s32 #foreign libc;
umask     :: (mask: mode_t) -> mode_t #foreign libc;
unlink    :: (path: *u8) -> s32 #foreign libc;
rename    :: (old_path: *u8, new_path: *u8) -> s32 #foreign libc;
link      :: (old_path: *u8, new_path: *u8) -> s32 #foreign libc;
symlink   :: (target: *u8, link_path: *u8) -> s32 #foreign libc;
readlink  :: (path: *u8, buffer: *u8, size: size_t) -> ssize_t #foreign libc;
mkdir     :: (path: *u8, mode: mode_t) -> s32 #foreign libc;
rmdir     :: (path: *u8) -> s32 #foreign libc;
chdir     :: (path: *u8) -> s32 #foreign libc;
getcwd    :: (buffer: *u8, size: size_t) -> *u8 #foreign libc;

opendir   :: (path: *u8) -> *DIR #foreign libc;
readdir   :: (dir: *DIR) -> *dirent #foreign libc;  // null at the end
closedir  :: (dir: *DIR) -> s32 #foreign libc;

poll      :: (fds: *pollfd, count: nfds_t, timeout_ms: s32) -> s32 #foreign libc;

// ------------------------------------------------------------------ processes

getpid    :: () -> pid_t #foreign libc;
getppid   :: () -> pid_t #foreign libc;
getuid    :: () -> uid_t #foreign libc;
geteuid   :: () -> uid_t #foreign libc;
getgid    :: () -> gid_t #foreign libc;
getegid   :: () -> gid_t #foreign libc;
fork      :: () -> pid_t #foreign libc;
execv     :: (path: *u8, argv: **u8) -> s32 #foreign libc;
execvp    :: (file: *u8, argv: **u8) -> s32 #foreign libc;
waitpid   :: (pid: pid_t, status: *s32, options: s32) -> pid_t #foreign libc;
_exit     :: (status: s32) #foreign libc;
kill      :: (pid: pid_t, sig: s32) -> s32 #foreign libc;
raise     :: (sig: s32) -> s32 #foreign libc;
// Returns the previous handler.
signal    :: (sig: s32, handler: sighandler_t) -> sighandler_t #foreign libc;
getenv    :: (name: *u8) -> *u8 #foreign libc;  // null when not set
setenv    :: (name: *u8, value: *u8, overwrite: s32) -> s32 #foreign libc;
unsetenv  :: (name: *u8) -> s32 #foreign libc;
sysconf   :: (name: s32) -> s64 #foreign libc;
uname     :: (buf: *utsname) -> s32 #foreign libc;
gethostname :: (name: *u8, size: size_t) -> s32 #foreign libc;
sched_yield :: () -> s32 #foreign libc;

// ------------------------------------------------------------------ time

time          :: (t: *time_t) -> time_t #foreign libc;
clock_gettime :: (clock: clockid_t, t: *timespec) -> s32 #foreign libc;
clock_getres  :: (clock: clockid_t, t: *timespec) -> s32 #foreign libc;
gettimeofday  :: (tv: *timeval, tz: *void) -> s32 #foreign libc;
nanosleep     :: (request: *timespec, remaining: *timespec) -> s32 #foreign libc;
sleep         :: (seconds: u32) -> u32 #foreign libc;
usleep        :: (microseconds: u32) -> s32 #foreign libc;
localtime_r   :: (t: *time_t, result: *tm) -> *tm #foreign libc;
gmtime_r      :: (t: *time_t, result: *tm) -> *tm #foreign libc;
mktime        :: (t: *tm) -> time_t #foreign libc;
timegm        :: (t: *tm) -> time_t #foreign libc;
strftime      :: (buffer: *u8, size: size_t, format: *u8, t: *tm) -> size_t #foreign libc;

// ------------------------------------------------------------------ errors

__errno_location :: () -> *s32 #foreign libc;
strerror         :: (error: s32) -> *u8 #foreign libc;

// ------------------------------------------------------------------ dynamic linker

dlopen  :: (filename: *u8, flags: s32) -> *void #foreign libc;
dlsym   :: (handle: *void, symbol: *u8) -> *void #foreign libc;
dlclose :: (handle: *void) -> s32 #foreign libc;
dlerror :: () -> *u8 #foreign libc;

// The calling thread's errno.
errno :: () -> s32 { return __errno_location().*; }
set_errno :: (value: s32) { __errno_location().* = value; }

// ------------------------------------------------------------------ macros

S_ISREG  :: (mode: mode_t) -> bool { return (mode & S_IFMT) == S_IFREG; }
S_ISDIR  :: (mode: mode_t) -> bool { return (mode & S_IFMT) == S_IFDIR; }
S_ISLNK  :: (mode: mode_t) -> bool { return (mode & S_IFMT) == S_IFLNK; }
S_ISFIFO :: (mode: mode_t) -> bool { return (mode & S_IFMT) == S_IFIFO; }
S_ISCHR  :: (mode: mode_t) -> bool { return (mode & S_IFMT) == S_IFCHR; }
S_ISBLK  :: (mode: mode_t) -> bool { return (mode & S_IFMT) == S_IFBLK; }
S_ISSOCK :: (mode: mode_t) -> bool { return (mode & S_IFMT) == S_IFSOCK; }

WIFEXITED   :: (status: s32) -> bool { return (status & 0x7f) == 0; }
WEXITSTATUS :: (status: s32) -> s32 { return (status >> 8) & 0xff; }
WIFSIGNALED :: (status: s32) -> bool { return (status & 0x7f) != 0 && (status & 0x7f) != 0x7f; }
WTERMSIG    :: (status: s32) -> s32 { return status & 0x7f; }

// ------------------------------------------------------------------ constants

STDIN_FILENO  :: 0;
STDOUT_FILENO :: 1;
STDERR_FILENO :: 2;

O_RDONLY    :: 0x0;
O_WRONLY    :: 0x1;
O_RDWR      :: 0x2;
O_ACCMODE   :: 0x3;
O_CREAT     :: 0x40;
O_EXCL      :: 0x80;
O_NOCTTY    :: 0x100;
O_TRUNC     :: 0x200;
O_APPEND    :: 0x400;
O_NONBLOCK  :: 0x800;
O_CLOEXEC   :: 0x80000;
#if CPU == .ARM64 {
    O_DIRECTORY :: 0x4000;
    O_NOFOLLOW  :: 0x8000;
} else {
    O_DIRECTORY :: 0x10000;
    O_NOFOLLOW  :: 0x20000;
}

AT_FDCWD :: -100;

F_DUPFD :: 0;
F_GETFD :: 1;
F_SETFD :: 2;
F_GETFL :: 3;
F_SETFL :: 4;
FD_CLOEXEC :: 1;

SEEK_SET :: 0;
SEEK_CUR :: 1;
SEEK_END :: 2;

F_OK :: 0;
X_OK :: 1;
W_OK :: 2;
R_OK :: 4;

S_IFMT   :: 0xF000;
S_IFSOCK :: 0xC000;
S_IFLNK  :: 0xA000;
S_IFREG  :: 0x8000;
S_IFBLK  :: 0x6000;
S_IFDIR  :: 0x4000;
S_IFCHR  :: 0x2000;
S_IFIFO  :: 0x1000;
S_IRWXU  :: 0x1C0;
S_IRUSR  :: 0x100;
S_IWUSR  :: 0x80;
S_IXUSR  :: 0x40;
S_IRWXG  :: 0x38;
S_IRGRP  :: 0x20;
S_IWGRP  :: 0x10;
S_IXGRP  :: 0x8;
S_IRWXO  :: 0x7;
S_IROTH  :: 0x4;
S_IWOTH  :: 0x2;
S_IXOTH  :: 0x1;

DT_UNKNOWN :: 0;
DT_FIFO    :: 1;
DT_CHR     :: 2;
DT_DIR     :: 4;
DT_BLK     :: 6;
DT_REG     :: 8;
DT_LNK     :: 10;
DT_SOCK    :: 12;

POLLIN   :: 0x1;
POLLPRI  :: 0x2;
POLLOUT  :: 0x4;
POLLERR  :: 0x8;
POLLHUP  :: 0x10;
POLLNVAL :: 0x20;

WNOHANG   :: 1;
WUNTRACED :: 2;

CLOCK_REALTIME           :: 0;
CLOCK_MONOTONIC          :: 1;
CLOCK_PROCESS_CPUTIME_ID :: 2;
CLOCK_THREAD_CPUTIME_ID  :: 3;
CLOCK_MONOTONIC_RAW      :: 4;
CLOCK_BOOTTIME           :: 7;

SIGHUP  :: 1;
SIGINT  :: 2;
SIGQUIT :: 3;
SIGILL  :: 4;
SIGTRAP :: 5;
SIGABRT :: 6;
SIGBUS  :: 7;
SIGFPE  :: 8;
SIGKILL :: 9;
SIGUSR1 :: 10;
SIGSEGV :: 11;
SIGUSR2 :: 12;
SIGPIPE :: 13;
SIGALRM :: 14;
SIGTERM :: 15;
SIGCHLD :: 17;
SIGCONT :: 18;
SIGSTOP :: 19;

_SC_CLK_TCK          :: 2;
_SC_OPEN_MAX         :: 4;
_SC_PAGESIZE         :: 30;
_SC_NPROCESSORS_CONF :: 83;
_SC_NPROCESSORS_ONLN :: 84;

EPERM     :: 1;
ENOENT    :: 2;
ESRCH     :: 3;
EINTR     :: 4;
EIO       :: 5;
ENXIO     :: 6;
E2BIG     :: 7;
ENOEXEC   :: 8;
EBADF     :: 9;
ECHILD    :: 10;
EAGAIN    :: 11;
ENOMEM    :: 12;
EACCES    :: 13;
EFAULT    :: 14;
EBUSY     :: 16;
EEXIST    :: 17;
EXDEV     :: 18;
ENODEV    :: 19;
ENOTDIR   :: 20;
EISDIR    :: 21;
EINVAL    :: 22;
ENFILE    :: 23;
EMFILE    :: 24;
ENOTTY    :: 25;
EFBIG     :: 27;
ENOSPC    :: 28;
ESPIPE    :: 29;
EROFS     :: 30;
EMLINK    :: 31;
EPIPE     :: 32;
EDOM      :: 33;
ERANGE    :: 34;
EDEADLK   :: 35;
ENAMETOOLONG :: 36;
ENOSYS    :: 38;
ENOTEMPTY :: 39;
ELOOP     :: 40;
EWOULDBLOCK :: 11;
ETIMEDOUT :: 110;

RTLD_LOCAL    :: 0x0;
RTLD_LAZY     :: 0x1;
RTLD_NOW      :: 0x2;
RTLD_NOLOAD   :: 0x4;
RTLD_DEEPBIND :: 0x8;
RTLD_GLOBAL   :: 0x100;
RTLD_NODELETE :: 0x1000;
RTLD_DEFAULT  :: cast(*void) 0;
RTLD_NEXT     :: cast(*void) 0xFFFF_FFFF_FFFF_FFFF;
