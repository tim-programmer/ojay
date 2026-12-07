#!/usr/bin/env python3
"""Test runner for the ojay compilers.

tests/run/*.jai     compiled, linked and executed; stdout must equal the .out
                    file. An optional `// EXIT: n` line gives the exit status.
                    `// SKIP: text` lines skip the configurations whose label
                    contains text (e.g. `// SKIP: static` for a test that
                    needs libc, which the static x86-64 runtime does not have).
                    `// STDIN: text` lines give the program's input, one
                    line each (embedded programs get it through semihosting,
                    or, with --arm=board-uart, on the UART once they have
                    printed something); without them the input is empty.
                    The ARM labels end in "uart" in --arm=board-uart runs,
                    which have no semihosting (`// SKIP: uart`).
                    `// ARGS: words` gives command-line arguments (shell
                    quoting); embedded programs get them through semihosting
                    (SYS_GET_CMDLINE), and none when run without it.
                    A C file next to the test (foo.jai + foo.c) is compiled
                    with the target's C compiler (cc, arm-none-eabi-gcc,
                    riscv32-esp-elf-gcc; -O0 for -O0 configurations, else
                    -O2) and linked in, for testing C interop (#foreign and
                    #c_call). It must not use libc beyond what the static
                    runtime provides (memcpy, memset), unless the test skips
                    that configuration.
                    `// COMPILE_OUTPUT: text` lines give what the compiler
                    itself must print on stdout (compile-time `print` in
                    `#run`), one line each, for every target; without them
                    the compiler must print nothing.
                    `// LINK_OBJECT: name` lines name more object files the
                    compiler writes next to the test's (a workspace made by
                    compiler_create_workspace): name.o is linked in too.
                    `// LINK_JAI: path` lines name more Jai files (relative
                    to the test) compiled with the same options, each into an
                    object of its own, and linked in (#elsewhere procedures
                    and #program_export ones across objects).
                    `// WARNING: text` lines give substrings the compiler's
                    stderr must contain (its warnings); without them it must
                    print no warnings.
tests/errors/*.jai  must fail to compile; the first line `// ERROR: text`
                    gives a substring expected in the compiler's stderr (more
                    `// ERROR:` lines right after it give more substrings).
                    A `// ERRORS: n` line among them says how many errors the
                    compiler reports (error recovery: no follow-on errors).
                    They are compiled with ojay-x86_64; `// FLAGS: options`
                    lines among those give it more options (e.g. --target).
tests/lsp/          tests/lsp/test_lsp.py: a client of ojay-lsp (the language server)
                    checking its diagnostics, hover, definitions and symbols on
                    tests/lsp/project (--filter lsp runs only it).
editors/vscode/test the VS Code extension's tests, in an Extension Host of the
                    VS Code installed (it opens a window): only with
                    --filter vscode (node test/run.js there does the same).
tests/regs2jai/     tools/regs2jai.py: each X_svd_test.jai / X_h_test.jai is
                    run like a run test, with the conversion of X.svd / X.h
                    next to it.
tests/c2jai/        tools/c2jai.py: each X_test.jai is run like a run test
                    against X.c, with the generated binding of X.h next to it.

The compilers only produce object files. This script links them against the
runtime (the same commands as in README.md) and runs the result. ARM32
(Cortex-M33) images are executed, in order of preference, on:
  board        an FRDM-MCXN947 attached through its MCU-Link (RAM images,
               loaded with OpenOCD by tools/run_mcxn947.py)
  qemu         qemu-system-arm -M mps2-an505 (PATH, ~/.local/xpack or
               $OJAY_QEMU_ARM), with semihosting
otherwise they are only linked and checked. Override with
--arm=board|board-flash|board-uart|qemu|qemu-uart|none|skip (board-flash programs
each test into flash; board-uart runs RAM images without semihosting and reads
their output from the board's UART, which also carries what they write to
stderr; qemu-uart does the same under QEMU with mps2-an505-uart.ld, through
tools/run_mps2.py).

AArch64 Linux programs (ojay-x86_64 --target aarch64-unknown-linux-gnu, the
hosted runtime) are linked with aarch64-linux-gnu-gcc and run under
qemu-aarch64 in user mode when it is installed (--aarch64=auto|none|skip).

RISC-V (ESP32-C6) images are run on an attached ESP32-C6 through its built-in
USB-JTAG (RAM images, loaded with openocd-esp32 by tools/run_esp32c6.py) when
one is present and the ESP toolchain is installed; --riscv=board|none overrides.

The RTOS examples (examples/rtos: FreeRTOS and Zephyr applications with Jai
code) are built in <build-dir>/rtos-tests and, when the ARM32 tests run on
the board, run on it (flash, UART console): each must exit with status 0 and
print "all checks passed" (--rtos=auto|build|none). The FreeRTOS kernel comes
from $FREERTOS_KERNEL_PATH, else it is fetched once. Zephyr is $ZEPHYR_BASE,
else ~/zephyrproject/zephyr (Python: $OJAY_ZEPHYR_PYTHON, else the
workspace's .venv); without $ZEPHYR_TOOLCHAIN_VARIANT / $ZEPHYR_SDK_INSTALL_DIR
it builds with arm-none-eabi-gcc (cross-compile). A missing RTOS is skipped.

The install: `cmake --install` of the build into a temporary prefix, then
tests/install (a C program with Jai code, using find_package(ojay)) is built
against it and run; its output must equal tests/install/expected.out
(--install=auto|none).
"""
import argparse
import glob
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(ROOT)

ARM_GCC_FLAGS = ["-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=hard", "-mfpu=fpv5-sp-d16"]
RISCV_GCC_FLAGS = ["-march=rv32imac_zicsr_zifencei", "-mabi=ilp32"]


def find_riscv_gcc():
    gcc = shutil.which("riscv32-esp-elf-gcc")
    if gcc:
        return gcc
    found = sorted(glob.glob(os.path.expanduser(
        "~/.espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-gcc")))
    return found[-1] if found else None


def find_riscv_fpu_tools():
    """A RISC-V GCC with ilp32f / ilp32d multilibs (riscv-none-elf-gcc, e.g.
    xPack's, in PATH, ~/.local/xpack or $OJAY_RISCV_FPU_GCC) and
    qemu-system-riscv32 (PATH, ~/.local/xpack or $OJAY_QEMU_RISCV32)."""
    def find(env, name):
        if os.environ.get(env):
            return os.environ[env]
        found = shutil.which(name)
        if found:
            return found
        found = sorted(glob.glob(os.path.expanduser(f"~/.local/xpack/*/bin/{name}")))
        return found[-1] if found else None
    return find("OJAY_RISCV_FPU_GCC", "riscv-none-elf-gcc"), find("OJAY_QEMU_RISCV32", "qemu-system-riscv32")


def find_qemu_arm():
    """qemu-system-arm: $OJAY_QEMU_ARM, PATH or ~/.local/xpack."""
    if os.environ.get("OJAY_QEMU_ARM"):
        return os.environ["OJAY_QEMU_ARM"]
    found = shutil.which("qemu-system-arm")
    if found:
        return found
    found = sorted(glob.glob(os.path.expanduser("~/.local/xpack/*/bin/qemu-system-arm")))
    return found[-1] if found else None


def find_aarch64_tools():
    """aarch64-linux-gnu-gcc (with glibc) and qemu-aarch64 (user mode): PATH,
    or $OJAY_AARCH64_GCC / $OJAY_QEMU_AARCH64."""
    gcc = os.environ.get("OJAY_AARCH64_GCC") or shutil.which("aarch64-linux-gnu-gcc")
    qemu = os.environ.get("OJAY_QEMU_AARCH64") or shutil.which("qemu-aarch64") or shutil.which("qemu-aarch64-static")
    return gcc, qemu


def esp_openocd_present():
    return bool(os.environ.get("OJAY_ESP_OPENOCD") or glob.glob(os.path.expanduser(
        "~/.espressif/tools/openocd-esp32/*/openocd-esp32/bin/openocd")))


def usb_present(vid_pid):
    for dev in glob.glob("/sys/bus/usb/devices/*/idVendor"):
        try:
            vid = open(dev).read().strip()
            pid = open(os.path.join(os.path.dirname(dev), "idProduct")).read().strip()
        except OSError:
            continue
        if (vid, pid) == vid_pid:
            return True
    return False


def mcu_link_present():
    return usb_present(("1fc9", "0143"))


def board_responds(runner):
    """Asks a board runner script whether its board answers (a USB device can
    be listed but unusable, e.g. a stale entry after re-plugging)."""
    try:
        return subprocess.run([sys.executable, os.path.join(REPO, "tools", runner), "--probe"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60).returncode == 0
    except subprocess.TimeoutExpired:
        return False


def find_zephyr():
    """(ZEPHYR_BASE, the Python to build with, the environment) for building
    the Zephyr example, or (None, why) when there is no usable Zephyr."""
    base = os.environ.get("ZEPHYR_BASE") or os.path.expanduser("~/zephyrproject/zephyr")
    if not os.path.isfile(os.path.join(base, "VERSION")):
        return None, "no Zephyr (set ZEPHYR_BASE)"
    venv = os.path.join(os.path.dirname(base), ".venv", "bin", "python")
    py = os.environ.get("OJAY_ZEPHYR_PYTHON") or (venv if os.path.exists(venv) else sys.executable)
    if subprocess.run([py, "-c", "import elftools, yaml, pykwalify"], capture_output=True).returncode != 0:
        return None, f"{py} lacks Zephyr's Python packages (scripts/requirements-base.txt)"
    env = dict(os.environ, ZEPHYR_BASE=base)
    if not env.get("ZEPHYR_TOOLCHAIN_VARIANT") and not env.get("ZEPHYR_SDK_INSTALL_DIR"):
        gcc = shutil.which("arm-none-eabi-gcc")
        if not gcc:
            return None, "no Zephyr SDK and no arm-none-eabi-gcc"
        env["ZEPHYR_TOOLCHAIN_VARIANT"] = "cross-compile"
        env["CROSS_COMPILE"] = gcc[:-len("gcc")]
    return (base, py, env), None


def rtos_examples(build_dir, mode, on_board, verbose):
    """Builds (and with on_board runs) the examples/rtos projects. Returns
    (passed, failures, notes)."""
    passed, failures, notes = 0, [], []
    if mode == "none":
        return passed, failures, notes
    top = os.path.join(build_dir, "rtos-tests")
    projects = []
    if shutil.which("arm-none-eabi-gcc") and shutil.which("ninja"):
        args = ["-DOJAY=" + build_dir]
        if os.environ.get("FREERTOS_KERNEL_PATH"):
            args.append("-DFREERTOS_KERNEL_PATH=" + os.environ["FREERTOS_KERNEL_PATH"])
        projects.append(("freertos", "freertos_app.elf", args, os.environ.copy()))
    else:
        notes.append("FreeRTOS example skipped: no arm-none-eabi-gcc or ninja")
    zephyr, why = find_zephyr()
    if zephyr:
        base, py, env = zephyr
        projects.append(("zephyr", os.path.join("zephyr", "zephyr.elf"),
                         ["-DOJAY=" + build_dir, "-DBOARD=frdm_mcxn947/mcxn947/cpu0", "-DWEST_PYTHON=" + py], env))
    else:
        notes.append("Zephyr example skipped: " + why)
    for name, elf, cmake_args, env in projects:
        label = f"rtos {name}"
        bdir = os.path.join(top, name)
        if not os.path.exists(os.path.join(bdir, "build.ninja")):
            r = subprocess.run(["cmake", "-S", os.path.join(REPO, "examples", "rtos", name), "-B", bdir,
                                "-G", "Ninja"] + cmake_args, capture_output=True, env=env, timeout=900)
            if r.returncode != 0:
                failures.append((f"examples/rtos/{name}", label, "configure failed:\n" +
                                 (r.stdout + r.stderr).decode(errors="replace")[-4000:]))
                shutil.rmtree(bdir, ignore_errors=True)
                continue
        r = subprocess.run(["ninja", "-C", bdir], capture_output=True, env=env, timeout=900)
        if r.returncode != 0:
            failures.append((f"examples/rtos/{name}", label, "build failed:\n" +
                             (r.stdout + r.stderr).decode(errors="replace")[-4000:]))
            continue
        if not on_board or mode == "build":
            passed += 1
            notes.append(f"{label}: built, not run")
            continue
        r = subprocess.run([sys.executable, os.path.join(REPO, "tools", "run_mcxn947.py"), "--flash", "--uart",
                            "--timeout", "30", os.path.join(bdir, elf)],
                           stdin=subprocess.DEVNULL, capture_output=True, timeout=400)
        out = r.stdout.decode(errors="replace")
        if r.returncode != 0 or "all checks passed" not in out:
            failures.append((f"examples/rtos/{name}", label, f"exit {r.returncode}\n--- output\n{out}"
                             f"--- stderr\n{r.stderr.decode(errors='replace')}"))
            continue
        passed += 1
        if verbose:
            print(f"ok   examples/rtos/{name} [{label}]")
    return passed, failures, notes


def install_check(build_dir, tmp):
    """Installs the build into a prefix under tmp and builds and runs
    tests/install against it. Returns None, or what went wrong."""
    prefix = os.path.join(tmp, "prefix")
    bdir = os.path.join(tmp, "install-test")
    for cmd in (["cmake", "--install", build_dir, "--prefix", prefix],
                ["cmake", "-S", os.path.join(ROOT, "install"), "-B", bdir, "-DCMAKE_PREFIX_PATH=" + prefix]
                + (["-G", "Ninja"] if shutil.which("ninja") else []),
                ["cmake", "--build", bdir]):
        r = subprocess.run(cmd, capture_output=True, timeout=600)
        if r.returncode != 0:
            return f"{' '.join(cmd[:2])} failed:\n" + (r.stdout + r.stderr).decode(errors="replace")[-4000:]
    r = subprocess.run([os.path.join(bdir, "install_test")], capture_output=True, timeout=60)
    with open(os.path.join(ROOT, "install", "expected.out")) as f:
        want = f.read()
    out = r.stdout.decode(errors="replace")
    if r.returncode != 0 or out != want:
        return f"exit {r.returncode}\n--- got\n{out}--- want\n{want}"
    return None


class Config:
    def __init__(self, label, compile_cmd, link, runner, cc):
        self.label = label
        self.compile_cmd = compile_cmd  # compiler + flags
        self.link = link                # function(obj, exe) -> argv
        self.runner = runner            # argv prefix, or None for a native run; False = do not run
        self.cc = cc                    # C compiler + flags for a test's .c file (compile only)


def make_configs(build_dir, arm_mode, riscv_mode, riscv_fpu_mode, aarch64_mode="auto"):
    lib = os.path.join(build_dir, "lib", "ojay")
    x64 = os.path.join(build_dir, "bin", "ojay-x86_64")
    arm = os.path.join(build_dir, "bin", "ojay-arm32")

    def link_hosted(obj, exe):
        return ["cc", obj, os.path.join(lib, "libojayrt_x86_64_hosted.a"), "-lm", "-o", exe]

    def link_static(obj, exe):
        return ["ld.lld", "-static", "--gc-sections", obj, os.path.join(lib, "libojayrt_x86_64_freestanding.a"),
                "-o", exe]

    def link_arm(script):
        def link(obj, exe):
            boards = os.path.join(lib, "boards")
            return (["arm-none-eabi-gcc"] + ARM_GCC_FLAGS +
                    ["-nostdlib", "-nostartfiles", "-Wl,--gc-sections", "-Wl,--no-warn-rwx-segments",
                     "-Wl,--no-warn-execstack", "-L" + boards, "-T", os.path.join(boards, script),
                     obj, os.path.join(lib, "libojayrt_arm32_baremetal.a"),
                     "-Wl,--start-group", "-lm", "-lc_nano", "-lgcc", "-Wl,--end-group", "-o", exe])
        return link

    if arm_mode == "auto":
        if mcu_link_present() and shutil.which("openocd") and board_responds("run_mcxn947.py"):
            arm_mode = "board"
        elif find_qemu_arm():
            arm_mode = "qemu"
        else:
            arm_mode = "none"
    run_board = os.path.join(REPO, "tools", "run_mcxn947.py")
    if arm_mode == "board":
        arm_link, arm_run, where = link_arm("mcxn947-ram.ld"), [sys.executable, run_board, "--timeout", "20"], \
            "MCX N947 board (RAM)"
    elif arm_mode == "board-uart":
        arm_link, arm_run, where = link_arm("mcxn947-ram.ld"), \
            [sys.executable, run_board, "--uart", "--timeout", "20"], "MCX N947 board (RAM, UART console)"
    elif arm_mode == "board-flash":
        arm_link, arm_run, where = link_arm("mcxn947-flash.ld"), \
            [sys.executable, run_board, "--flash", "--timeout", "20"], "MCX N947 board (flash)"
    elif arm_mode == "qemu":
        arm_link, arm_run, where = link_arm("mps2-an505.ld"), \
            [find_qemu_arm(), "-M", "mps2-an505", "-nographic", "-monitor", "none", "-serial",
             "none", "-semihosting-config", "enable=on,target=native", "-kernel"], "QEMU mps2-an505"
    elif arm_mode == "qemu-uart":
        arm_link, arm_run, where = link_arm("mps2-an505-uart.ld"), \
            [sys.executable, os.path.join(REPO, "tools", "run_mps2.py"), "--timeout", "30"], \
            "QEMU mps2-an505 (UART console)"
    else:
        arm_link, arm_run, where = link_arm("mcxn947-flash.ld"), False, "linked only, not executed"

    # Without semihosting (no arguments, no files): `// SKIP: uart` skips these.
    arm_suffix = " uart" if arm_mode in ("board-uart", "qemu-uart") else ""

    configs_rv = []
    rv_where = "skipped" if riscv_mode == "skip" else "toolchain (riscv32-esp-elf-gcc) not found; skipped"
    rv_gcc = find_riscv_gcc()
    if rv_gcc and riscv_mode != "skip":
        rv = os.path.join(build_dir, "bin", "ojay-riscv")

        def link_rv(obj, exe):
            boards = os.path.join(lib, "boards")
            return ([rv_gcc] + RISCV_GCC_FLAGS +
                    ["-nostdlib", "-nostartfiles", "-Wl,--gc-sections", "-L" + boards,
                     "-T", os.path.join(boards, "esp32c6.ld"), obj,
                     os.path.join(lib, "libojayrt_riscv32_esp32c6.a"),
                     "-Wl,--start-group", "-lm", "-lc_nano", "-lgcc", "-Wl,--end-group", "-o", exe])

        if riscv_mode == "auto":
            riscv_mode = "board" if (usb_present(("303a", "1001")) and esp_openocd_present()
                                     and board_responds("run_esp32c6.py")) else "none"
        if riscv_mode == "board":
            rv_run = [sys.executable, os.path.join(REPO, "tools", "run_esp32c6.py"), "--timeout", "20"]
            rv_where = "ESP32-C6 board (RAM)"
        else:
            rv_run, rv_where = False, "linked only, not executed"
        rv_cc = [rv_gcc] + RISCV_GCC_FLAGS + ["-ffreestanding", "-c"]
        configs_rv = [Config("riscv -O0", [rv], link_rv, rv_run, rv_cc + ["-O0"]),
                      Config("riscv -O2", [rv, "-O2"], link_rv, rv_run, rv_cc + ["-O2"])]

    # RISC-V with an FPU (ilp32f / ilp32d): the generic RISC-V runtimes on
    # QEMU's virt board. Without riscv-none-elf-gcc, ilp32f still links with
    # the ESP toolchain's rv32imafc/ilp32f multilib (link only).
    configs_fpu = []
    fpu_where = "skipped"
    if riscv_fpu_mode != "skip":
        fpu_gcc, qemu_rv = find_riscv_fpu_tools()
        if riscv_fpu_mode == "none":
            qemu_rv = None
        rv = os.path.join(build_dir, "bin", "ojay-riscv")
        abis = [("ilp32f", "+m,+a,+c,+f", "rv32imafc_zicsr_zifencei"),
                ("ilp32d", "+m,+a,+c,+f,+d", "rv32imafdc_zicsr_zifencei")]
        notes = []
        for abi, features, march in abis:
            gcc = fpu_gcc or (rv_gcc if abi == "ilp32f" else None)
            if not gcc:
                notes.append(f"{abi}: no toolchain (riscv-none-elf-gcc) found; skipped")
                continue
            flags = ["-march=" + march, "-mabi=" + abi]

            def link_fpu(obj, exe, gcc=gcc, flags=flags, abi=abi):
                boards = os.path.join(lib, "boards")
                return ([gcc] + flags +
                        ["-nostdlib", "-nostartfiles", "-Wl,--gc-sections", "-L" + boards,
                         "-T", os.path.join(boards, "qemu-virt-riscv32.ld"), obj,
                         os.path.join(lib, f"libojayrt_riscv32_{abi}.a"),
                         "-Wl,--start-group", "-lm", "-lc_nano", "-lgcc", "-Wl,--end-group", "-o", exe])

            if qemu_rv and fpu_gcc:
                runner = [qemu_rv, "-M", "virt", "-bios", "none", "-nographic", "-monitor", "none", "-serial", "none",
                          "-semihosting-config", "enable=on,target=native", "-kernel"]
                notes.append(f"{abi}: QEMU virt")
            else:
                runner = False
                notes.append(f"{abi}: linked only, not executed")
            compile_cmd = [rv, "--features", features, "--abi", abi]
            cc = [gcc] + flags + ["-ffreestanding", "-c"]
            configs_fpu += [Config(f"riscv {abi} -O0", compile_cmd, link_fpu, runner, cc + ["-O0"]),
                            Config(f"riscv {abi} -O2", compile_cmd + ["-O2"], link_fpu, runner, cc + ["-O2"])]
        fpu_where = ", ".join(notes)

    # AArch64 Linux (ojay-x86_64 --target aarch64-unknown-linux-gnu, the hosted
    # runtime): linked with aarch64-linux-gnu-gcc, run under qemu-aarch64 (user
    # mode, with the cross glibc as its sysroot).
    configs_a64 = []
    a64_where = "skipped"
    if aarch64_mode != "skip":
        a64_gcc, qemu_a64 = find_aarch64_tools()
        if not a64_gcc:
            a64_where = "no toolchain (aarch64-linux-gnu-gcc) found; skipped"
        else:
            sysroot = subprocess.run([a64_gcc, "-print-sysroot"], capture_output=True, text=True).stdout.strip()
            if not sysroot or sysroot == "/":
                sysroot = "/usr/aarch64-linux-gnu"

            def link_a64(obj, exe):
                return [a64_gcc, obj, os.path.join(lib, "libojayrt_aarch64_hosted.a"), "-lm", "-o", exe]

            if qemu_a64 and aarch64_mode == "auto":
                a64_run, a64_where = ["@user", qemu_a64, "-L", sysroot], "qemu-aarch64 (user mode)"
            else:
                a64_run, a64_where = False, "linked only, not executed"
            a64 = [x64, "--target", "aarch64-unknown-linux-gnu"]
            configs_a64 = [Config("aarch64 -O0", a64, link_a64, a64_run, [a64_gcc, "-c", "-O0"]),
                           Config("aarch64 -O2", a64 + ["-O2"], link_a64, a64_run, [a64_gcc, "-c", "-O2"])]

    configs_arm = [
        Config("arm32 -O0" + arm_suffix, [arm], arm_link, arm_run,
               ["arm-none-eabi-gcc"] + ARM_GCC_FLAGS + ["-c", "-O0"]),
        Config("arm32 -O2" + arm_suffix, [arm, "-O2"], arm_link, arm_run,
               ["arm-none-eabi-gcc"] + ARM_GCC_FLAGS + ["-c", "-O2"]),
    ]
    if arm_mode == "skip" or not shutil.which("arm-none-eabi-gcc"):
        configs_arm = []
        where = "skipped" if arm_mode == "skip" else "toolchain (arm-none-eabi-gcc) not found; skipped"
    return [
        Config("x86_64 -O0", [x64], link_hosted, None, ["cc", "-c", "-O0"]),
        Config("x86_64 -O2", [x64, "-O2"], link_hosted, None, ["cc", "-c", "-O2"]),
        Config("x86_64 static", [x64, "-O1", "--no-pic"], link_static, None,
               ["cc", "-c", "-O2", "-fno-pic", "-ffreestanding", "-fno-stack-protector"]),
    ] + configs_arm + configs_rv + configs_fpu + configs_a64, where, rv_where, fpu_where, a64_where


def runner_cmd(runner, exe, args):
    """The command that runs `exe` with arguments `args`: natively, under QEMU
    (semihosting `arg=`), or with a board runner (`--arg`, semihosting)."""
    if runner is None:
        return [exe] + list(args)
    if runner and runner[0] == "@user":  # a user-mode emulator: like a native run
        return list(runner[1:]) + [exe] + list(args)
    if runner and runner[0] and os.path.basename(runner[0]).startswith("qemu"):
        cmd = list(runner)
        i = cmd.index("-semihosting-config") + 1
        for a in [os.path.basename(exe)] + list(args):
            if a == "" or " " in a:
                a = '"' + a + '"'
            cmd[i] += ",arg=" + a.replace(",", ",,")
        return cmd + [exe]
    return list(runner) + [f"--arg={a}" for a in args] + [exe]


def run(cmd, timeout=120, stdin=b""):
    return subprocess.run(cmd, input=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", default=os.path.join(REPO, "build"))
    ap.add_argument("--filter", default="")
    ap.add_argument("--arm", choices=["auto", "board", "board-flash", "board-uart", "qemu", "qemu-uart", "none", "skip"],
                    default="auto", help="where to execute ARM32 tests (default: auto; skip: not even link them)")
    ap.add_argument("--riscv", choices=["auto", "board", "none", "skip"], default="auto",
                    help="where to execute RISC-V tests (default: auto)")
    ap.add_argument("--riscv-fpu", choices=["auto", "none", "skip"], default="auto",
                    help="RISC-V ilp32f / ilp32d tests: under QEMU when found (auto), linked only (none), or not at all")
    ap.add_argument("--aarch64", choices=["auto", "none", "skip"], default="auto",
                    help="AArch64 Linux tests: under qemu-aarch64 when found (auto), linked only (none), or not at all")
    ap.add_argument("--rtos", choices=["auto", "build", "none"], default="auto",
                    help="the RTOS examples: built and, with the ARM32 tests on the board, run (auto), "
                         "only built, or not at all")
    ap.add_argument("--install", choices=["auto", "none"], default="auto",
                    help="install the build into a temporary prefix and build tests/install against it")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()

    configs, where, rv_where, fpu_where, a64_where = make_configs(args.build_dir, args.arm, args.riscv,
                                                                  args.riscv_fpu, args.aarch64)
    print(f"ARM32 tests: {where}")
    print(f"RISC-V tests: {rv_where}")
    print(f"RISC-V FPU tests: {fpu_where}")
    print(f"AArch64 tests: {a64_where}")
    failures = []
    passed = 0
    not_run = 0
    tmp = tempfile.mkdtemp(prefix="ojay-tests-")

    def check_program(name, src, want_out, want_code, want_compile_out="", c_src=None, skip=(), prog_args=(),
                      want_warnings=(), stdin=b"", link_objects=(), link_jai=()):
        nonlocal passed, not_run
        for cfg in configs:
            if any(s in cfg.label for s in skip):
                continue
            base = os.path.join(tmp, name[:-4] + "_" + re.sub(r"\W+", "_", cfg.label))
            obj, exe = base + ".o", base + ".exe"
            r = run(cfg.compile_cmd + [src, "-o", obj])
            if r.returncode != 0:
                failures.append((name, cfg.label, "compile failed:\n" + r.stderr.decode()))
                continue
            err = r.stderr.decode()
            missing = [w for w in want_warnings if w not in err]
            if missing or (not want_warnings and "warning:" in err):
                failures.append((name, cfg.label, f"compiler warnings differ (want {list(want_warnings)!r})\n{err}"))
                continue
            if r.stdout.decode() != want_compile_out:
                failures.append((name, cfg.label, f"compiler output differs\n--- got\n{r.stdout.decode()}"
                                                  f"--- want\n{want_compile_out}"))
                continue
            link = cfg.link(obj, exe)
            failed = False
            for i, part in enumerate(link_jai):
                part_obj = f"{base}.part{i}.o"
                r = run(cfg.compile_cmd + [os.path.join(os.path.dirname(src), part), "-o", part_obj])
                if r.returncode != 0:
                    failures.append((name, cfg.label, f"compile of {part} failed:\n" + r.stderr.decode()))
                    failed = True
                    break
                link.insert(link.index(obj) + 1, part_obj)
            if failed:
                continue
            for extra in reversed(link_objects):
                link.insert(link.index(obj) + 1, os.path.join(os.path.dirname(obj), extra + ".o"))
            if c_src:
                c_obj = base + ".c.o"
                r = run(cfg.cc + ["-Wall", c_src, "-o", c_obj])
                if r.returncode != 0:
                    failures.append((name, cfg.label, "C compile failed:\n" + r.stderr.decode()))
                    continue
                link.insert(link.index(obj) + 1, c_obj)
            r = run(link)
            if r.returncode != 0:
                failures.append((name, cfg.label, "link failed:\n" + r.stderr.decode()))
                continue
            if cfg.runner is False or (prog_args and cfg.runner and "--uart" in cfg.runner):
                not_run += 1  # (without semihosting a board program gets no arguments)
                passed += 1
                continue
            r = run(runner_cmd(cfg.runner, exe, prog_args), stdin=stdin)
            if args.verbose:
                print(f"run  {name} [{cfg.label}]", flush=True)
            out = r.stdout.decode(errors="replace")
            if out != want_out or r.returncode != want_code:
                msg = f"exit {r.returncode} (want {want_code})\n--- got\n{out}--- want\n{want_out}"
                if r.stderr:
                    msg += "--- stderr\n" + r.stderr.decode()
                failures.append((name, cfg.label, msg))
                continue
            passed += 1
            if args.verbose:
                print(f"ok   {name} [{cfg.label}]")

    run_dir = os.path.join(ROOT, "run")
    for name in sorted(os.listdir(run_dir)):
        if not name.endswith(".jai") or args.filter not in name:
            continue
        src = os.path.join(run_dir, name)
        with open(src) as f:
            text = f.read()
        m = re.search(r"^// EXIT: (\d+)", text, re.M)
        compile_out = "".join(line + "\n" for line in re.findall(r"^// COMPILE_OUTPUT: ?(.*)$", text, re.M))
        with open(src[:-4] + ".out") as f:
            want_out = f.read()
        skip = [s.strip() for s in re.findall(r"^// SKIP:(.*)$", text, re.M)]
        c_src = src[:-4] + ".c"
        prog_args = shlex.split(" ".join(re.findall(r"^// ARGS:(.*)$", text, re.M)))
        warnings = [w.strip() for w in re.findall(r"^// WARNING:(.*)$", text, re.M)]
        stdin = "".join(line + "\n" for line in re.findall(r"^// STDIN: ?(.*)$", text, re.M)).encode()
        link_objects = [o.strip() for o in re.findall(r"^// LINK_OBJECT:(.*)$", text, re.M)]
        link_jai = [o.strip() for o in re.findall(r"^// LINK_JAI:(.*)$", text, re.M)]
        check_program(name, src, want_out, int(m.group(1)) if m else 0, compile_out,
                      c_src if os.path.exists(c_src) else None, skip, prog_args, warnings, stdin, link_objects,
                      link_jai)

    # tools/regs2jai.py: X_svd_test.jai #loads the conversion of X.svd (X_h_test.jai: of X.h)
    # as X_svd.jai. An optional `// REGS2JAI: args` line gives extra converter arguments.
    regs_dir = os.path.join(ROOT, "regs2jai")
    for name in sorted(os.listdir(regs_dir)):
        m = re.fullmatch(r"(\w+)_(svd|h)_test\.jai", name)
        if not m or args.filter not in name:
            continue
        with open(os.path.join(regs_dir, name)) as f:
            text = f.read()
        extra = re.search(r"^// REGS2JAI:(.*)$", text, re.M)
        generated = os.path.join(tmp, f"{m.group(1)}_{m.group(2)}.jai")
        r = subprocess.run([sys.executable, os.path.join(REPO, "tools", "regs2jai.py"),
                            f"{m.group(1)}.{m.group(2)}", "-o", generated] +
                           (shlex.split(extra.group(1)) if extra else []),
                           cwd=regs_dir, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        if r.returncode != 0 or r.stderr:
            failures.append((name, "regs2jai", "conversion failed or warned:\n" + r.stderr.decode()))
            continue
        src = os.path.join(tmp, name)
        shutil.copy(os.path.join(regs_dir, name), src)
        with open(os.path.join(regs_dir, name[:-4] + ".out")) as f:
            want_out = f.read()
        check_program(name, src, want_out, 0)

    # tools/c2jai.py: X_test.jai #loads X_h.jai generated from X.h, and links X.c if present.
    c2jai_dir = os.path.join(ROOT, "c2jai")
    if os.path.isdir(c2jai_dir):
        has_libclang = subprocess.run([sys.executable, "-c", "import clang.cindex"],
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
        for name in sorted(os.listdir(c2jai_dir)):
            m = re.fullmatch(r"(\w+)_test\.jai", name)
            if not m or args.filter not in name:
                continue
            if not has_libclang:
                print(f"note: skipping tests/c2jai/{name} (python clang.cindex not installed)")
                continue
            with open(os.path.join(c2jai_dir, name)) as f:
                text = f.read()
            extra = re.search(r"^// C2JAI:(.*)$", text, re.M)
            skip = [s.strip() for s in re.findall(r"^// SKIP:(.*)$", text, re.M)]
            generated = os.path.join(tmp, f"{m.group(1)}_h.jai")
            r = subprocess.run([sys.executable, os.path.join(REPO, "tools", "c2jai.py"),
                                f"{m.group(1)}.h", "-o", generated] +
                               (shlex.split(extra.group(1)) if extra else []),
                               cwd=c2jai_dir, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
            if r.returncode != 0:
                failures.append((name, "c2jai", "generation failed:\n" + r.stderr.decode()))
                continue
            src = os.path.join(tmp, name)
            shutil.copy(os.path.join(c2jai_dir, name), src)
            with open(os.path.join(c2jai_dir, name[:-4] + ".out")) as f:
                want_out = f.read()
            c_src = os.path.join(c2jai_dir, f"{m.group(1)}.c")
            check_program(name, src, want_out, 0, c_src=c_src if os.path.exists(c_src) else None, skip=skip)

    if args.install == "auto" and (not args.filter or args.filter == "install"):
        problem = install_check(os.path.abspath(args.build_dir), tmp)
        if problem:
            failures.append(("tests/install", "install", problem))
        else:
            passed += 1
            if args.verbose:
                print("ok   tests/install [install]")

    if not args.filter or args.filter == "lsp":  # the language server, through tests/lsp/test_lsp.py
        r = run([sys.executable, os.path.join(ROOT, "lsp", "test_lsp.py"),
                 os.path.join(os.path.abspath(args.build_dir), "bin", "ojay-lsp")])
        if r.returncode != 0:
            failures.append(("tests/lsp", "lsp", (r.stdout + r.stderr).decode()))
        else:
            passed += 1
            if args.verbose:
                print("ok   tests/lsp [lsp]")

    if args.filter == "vscode":  # the VS Code extension in an Extension Host (opens a window: only when asked)
        env = dict(os.environ, OJAY_LSP=os.path.join(os.path.abspath(args.build_dir), "bin", "ojay-lsp"))
        r = subprocess.run(["node", os.path.join(ROOT, "..", "editors", "vscode", "test", "run.js")],
                           capture_output=True, env=env)
        out = (r.stdout + r.stderr).decode(errors="replace")
        if r.returncode != 0:
            failures.append(("editors/vscode", "vscode",
                             "\n".join(l for l in out.splitlines() if "FAIL" in l or "vscode" in l) or out[-3000:]))
        else:
            passed += 1
            if args.verbose:
                print("ok   editors/vscode [vscode]")

    rtos_notes = []
    if not args.filter or args.filter == "rtos":
        n, rtos_failures, rtos_notes = rtos_examples(os.path.abspath(args.build_dir), args.rtos,
                                                     where.startswith("MCX N947 board"), args.verbose)
        passed += n
        failures += rtos_failures

    err_dir = os.path.join(ROOT, "errors")
    x64 = os.path.join(args.build_dir, "bin", "ojay-x86_64")
    for name in sorted(os.listdir(err_dir)):
        if not name.endswith(".jai") or args.filter not in name:
            continue
        src = os.path.join(err_dir, name)
        wants = []
        flags = []
        count = None
        with open(src) as f:
            for line in f:
                m = re.match(r"// (ERROR|FLAGS|ERRORS): (.*)", line)
                if not m:
                    break
                if m.group(1) == "FLAGS":
                    flags += shlex.split(m.group(2))
                elif m.group(1) == "ERRORS":
                    count = int(m.group(2))
                else:
                    wants.append(m.group(2).strip())
        if not wants:
            failures.append((name, "error", "missing '// ERROR:' header"))
            continue
        r = run([x64, "-I", os.path.join(ROOT, "run", "modules")] + flags + [src, "-o", os.path.join(tmp, "err.o")])
        err = r.stderr.decode()
        missing = [w for w in wants if w not in err]
        if r.returncode == 0:
            failures.append((name, "error", "compiled successfully but should have failed"))
        elif missing:
            failures.append((name, "error", f"stderr does not contain {missing[0]!r}:\n{err}"))
        elif count is not None and err.count(": error:") != count:
            failures.append((name, "error", f"{err.count(': error:')} errors reported, not {count}:\n{err}"))
        else:
            passed += 1
            if args.verbose:
                print(f"ok   {name} [error]")

    shutil.rmtree(tmp, ignore_errors=True)
    for note in rtos_notes:
        print(note)
    for name, label, msg in failures:
        print(f"FAIL {name} [{label}]\n{msg}\n")
    note = f" ({not_run} embedded programs were linked but not executed)" if not_run else ""
    print(f"{passed} passed, {len(failures)} failed{note}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
