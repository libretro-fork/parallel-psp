#!/usr/bin/env python3
"""What new code in the core is held to.

C89: every C file of the core compiles as the C89 that MSVC takes, and no C++
file comes in: those that are left are in Tools/cxx_left.txt, which only gets
shorter. A file that was converted or removed goes from the list
(--update does that, and refuses to add one).

Clocks: nothing reads the host's clock but what is listed below.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIST = "Tools/cxx_left.txt"
DIRS = ("Common", "Core", "GPU", "ext", "libretro")
SKIP = ("libretro/libretro-common", "libretro/test", "ext/vulkan", "ext/glext")

# C from elsewhere, and what needs a platform's own headers to compile.
NOT_C89 = ("ext/libkirk/", "ext/sfmt19937/", "ext/aemu_postoffice_client/",
           "Common/GPU/OpenGL/gl3stub.c", "Common/GPU/D3D12/psp_d3d12.c")

# How long a socket on a real network has been silent, where the calendar starts
# when the frontend has none, and the seed of the MAC address a new console gets. Nothing else asks the host what time it is.
CLOCKS_ALLOWED = ("Common/HostClock.h", "Common/Net/NetWait.c", "Core/Config.c",
                  "Core/HLE/proAdhoc.c", "Core/HLE/AdhocServer.c",
                  "Core/HLE/AdhocSockets.c", "Core/HLE/sceRtc.c")
CLOCKS = re.compile(r"\b(time\s*\(\s*(?:NULL|nullptr|0|&\w+)\s*\)|gettimeofday|clock_gettime|clock\s*\(\s*\)"
                    r"|QueryPerformanceCounter|GetTickCount(?:64)?|GetSystemTime\w*|GetLocalTime|timeGetTime"
                    r"|steady_clock|system_clock|high_resolution_clock|cpu_features_get_time_usec"
                    r"|HOST_CLOCK_\w+|mach_absolute_time|usleep|nanosleep|retro_sleep|Sleep\s*\(|sleep_for)")
BLANK = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', re.S)

# What in std:: is in which header, as far as it has gone wrong or is likely to.
STD = [(h, re.compile(r"\bstd::(?:%s)\b" % n)) for h, n in (
    ("algorithm", r"find_if|find_if_not|sort|stable_sort|partial_sort|nth_element|any_of|all_of|none_of|count_if|remove_if"
                  r"|remove|reverse|unique|copy_if|transform|lower_bound|upper_bound|binary_search|for_each|replace|rotate"
                  r"|max_element|min_element|minmax|clamp|find(?=\s*\()"),
    ("functional", r"function|bind|hash"), ("memory", r"unique_ptr|shared_ptr|weak_ptr|make_unique|make_shared"),
    ("limits", r"numeric_limits"), ("vector", r"vector"), ("map", r"map|multimap"), ("set", r"set|multiset"),
    ("unordered_map", r"unordered_map"), ("unordered_set", r"unordered_set"), ("deque", r"deque"), ("list", r"list"),
    ("array", r"array"), ("atomic", r"atomic"), ("string", r"string|to_string"), ("string_view", r"string_view"))]

FLAGS = ["-fsyntax-only", "-std=c89", "-ansi", "-pedantic", "-Werror=pedantic",
         "-Werror=declaration-after-statement", "-Wno-long-long", "-Wno-variadic-macros",
         "-DHAVE_THREADS", "-D_M_X64", "-D_ARCH_64", "-msse2"]
# What only the compiler of that CPU or system sees anything of, which is checked where there is one.
CPU_FILES = ((re.compile(r"(Core/MIPS/ARM64/|GPU/Common/VertexDecoderArm64\.c)"), "aarch64-linux-gnu-gcc", []),
             (re.compile(r"(Core/MIPS/ARM/|GPU/Common/VertexDecoderArm\.c)"), "arm-linux-gnueabihf-gcc",
              ["-march=armv7-a", "-mfpu=neon"]),
             (re.compile(r"(Common/RiscVEmitter\.c|Core/MIPS/RiscV/|Core/MIPS/IR/IR(Native|RegCache)|GPU/Common/VertexDecoder(RiscV|Native)\.c)"),
              "riscv64-linux-gnu-gcc", []),
             (re.compile(r"(Common/LoongArch64Emitter\.c|Core/MIPS/LoongArch64/|GPU/Common/VertexDecoderLoongArch64\.c)"),
              ("loongarch64-linux-gnu-gcc", "loongarch64-linux-gnu-gcc-14"), []),
             (re.compile(r"(GPU/D3D11/|GPU/Directx9/|Common/GPU/D3D9/D3D(9StateCache|CompilerLoader)\.c|Common/GPU/D3D\d+/thin3d_|libretro/LibretroD3D\d+Context)"), "x86_64-w64-mingw32-gcc", []))
INCLUDES = ["-I.", "-ICommon", "-Iext", "-Ilibretro", "-Ilibretro/libretro-common/include"]


def sources():
    out = subprocess.run(["git", "ls-files", "-co", "--exclude-standard", "--"] + list(DIRS),
                         stdout=subprocess.PIPE, universal_newlines=True, check=True).stdout.split("\n")
    return sorted(f for f in out if f and os.path.exists(f)
                  and not any(f.startswith(s + "/") for s in SKIP))


def check_cxx(files, update):
    now = set(f for f in files if f.endswith((".cpp", ".cc", ".cxx", ".mm")))
    if not os.path.exists(LIST):
        left = now
    else:
        with open(LIST) as f:
            left = set(l.strip() for l in f if l.strip() and not l.startswith("#"))
    new, gone = sorted(now - left), sorted(left - now)
    for f in new:
        print("%s: new C++, write it in C89" % f)
    if (gone or not os.path.exists(LIST)) and update and not new:
        with open(LIST, "w") as f:
            f.write("# C++ that is still to become C89. Tools/CheckSource.py --update takes files out.\n")
            f.writelines(p + "\n" for p in sorted(now))
        gone = []
    for f in gone:
        print("%s: is gone, take it out of %s (Tools/CheckSource.py --update)" % (f, LIST))
    lines = sum(sum(1 for _ in open(f, "rb")) for f in now)
    print("C++ left: %d files, %d lines" % (len(now), lines))
    return bool(new or gone)


def plain_vulkan(folder):
    """Vulkan's headers without their comments, which are of a later C, so that what includes them can be checked."""
    comment = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', re.S)
    for root, _, names in os.walk("ext/vulkan"):
        for name in names:
            with open(os.path.join(root, name), encoding="utf-8") as f:
                text = comment.sub(lambda m: m.group(0) if m.group(0)[0] == '"' else " ", f.read())
            for to in ("", "ext"):
                target = os.path.join(folder, to, os.path.relpath(root, "ext"))
                os.makedirs(target, exist_ok=True)
                with open(os.path.join(target, name), "w", encoding="utf-8") as f:
                    f.write(text)


def check_c89(files):
    with tempfile.TemporaryDirectory(prefix="c89-") as folder:
        plain_vulkan(folder)
        return check_c89_with(files, folder)


def check_c89_with(files, vulkan):
    bad = False
    cc = os.environ.get("CC", "cc").split()
    for f in files:
        if not f.endswith(".c") or f.startswith(NOT_C89):
            continue
        inc = ["-I" + vulkan, "-I" + vulkan + "/ext/vulkan"] + INCLUDES
        # The console's library, by the header the checks have of it.
        if f.startswith("Common/GPU/Deko3D/"):
            inc = ["-DHAVE_DEKO3D", "-Dinline=__inline__", "-isystem", "Tools/deko3d/include"] + INCLUDES
        command = cc + FLAGS
        for pattern, compiler, cpu in CPU_FILES:
            if pattern.match(f):
                if isinstance(compiler, tuple):
                    compiler = next((c for c in compiler if shutil.which(c)), compiler[0])
                command = [compiler] + cpu + FLAGS[:FLAGS.index("-D_M_X64")]
        if not shutil.which(command[0]):
            continue
        r = subprocess.run(command + inc + [f], stderr=subprocess.PIPE, universal_newlines=True)
        if r.returncode:
            print("%s: not C89\n%s" % (f, r.stderr[:2000]))
            bad = True
    return bad


def check_clocks(files):
    bad = False
    for f in files:
        if not f.endswith((".c", ".cpp", ".h", ".mm", ".m", ".inc")) or f in CLOCKS_ALLOWED:
            continue
        with open(f, encoding="utf-8", errors="replace") as h:
            text = BLANK.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), h.read())
        for m in CLOCKS.finditer(text):
            print("%s:%d: %s: count emulated time or frames" % (f, text.count("\n", 0, m.start()) + 1, m.group(1)))
            bad = True
    return bad


def check_includes(files):
    """Which standard headers bring in others differs from one compiler to the next: a file has the
    ones it needs, itself or in one of this tree's headers."""
    known = {}

    def headers(f):
        if f not in known:
            known[f] = found = set()
            with open(f, encoding="utf-8", errors="replace") as h:
                text = h.read()
            for kind, name in re.findall(r'^[ \t]*#[ \t]*include[ \t]*([<"])([^>"]+)[>"]', text, re.M):
                paths = [os.path.normpath(os.path.join(d, name)) for d in (os.path.dirname(f), ".", "Common", "ext", "libretro")]
                path = next((p for p in paths if os.path.isfile(p)), None) if kind == '"' else None
                found.add(name)
                if path:
                    found |= headers(path)
        return known[f]

    bad = False
    for f in files:
        if not f.endswith((".cpp", ".h", ".mm")) or f.startswith("ext/"):
            continue
        with open(f, encoding="utf-8", errors="replace") as h:
            text = BLANK.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), h.read())
        for header, names in STD:
            m = names.search(text)
            if m and header not in headers(f):
                print("%s:%d: %s needs #include <%s>" % (f, text.count("\n", 0, m.start()) + 1, m.group(0).strip(), header))
                bad = True
    return bad


def main():
    os.chdir(ROOT)
    files = sources()
    bad = check_cxx(files, "--update" in sys.argv[1:])
    bad = check_c89(files) or bad
    bad = check_clocks(files) or bad
    bad = check_includes(files) or bad
    if bad:
        print("FAIL: see above")
        return 1
    print("New code is C89, nothing reads the host's clock but sockets, and all have their includes.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
