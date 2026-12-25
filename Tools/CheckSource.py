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
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIST = "Tools/cxx_left.txt"
DIRS = ("Common", "Core", "GPU", "ext", "libretro")
SKIP = ("libretro/libretro-common", "libretro/test", "ext/vulkan", "ext/glext")

# C from elsewhere, and what needs a platform's own headers to compile.
NOT_C89 = ("ext/libkirk/", "ext/sfmt19937/", "ext/aemu_postoffice_client/",
           "Common/GPU/OpenGL/gl3stub.c", "Common/GPU/D3D12/psp_d3d12.c")

# How long a socket on a real network has been silent, and where the calendar
# starts when the frontend has none. Nothing else asks the host what time it is.
CLOCKS_ALLOWED = ("Common/HostClock.h", "Common/Net/Cancel.cpp",
                  "Core/HLE/proAdhoc.cpp", "Core/HLE/proAdhocServer.cpp",
                  "Core/HLE/sceNetAdhoc.cpp", "Core/HLE/sceRtc.c")
CLOCKS = re.compile(r"\b(time\s*\(\s*(?:NULL|nullptr|0|&\w+)\s*\)|gettimeofday|clock_gettime|clock\s*\(\s*\)"
                    r"|QueryPerformanceCounter|GetTickCount(?:64)?|GetSystemTime\w*|GetLocalTime|timeGetTime"
                    r"|steady_clock|system_clock|high_resolution_clock|cpu_features_get_time_usec"
                    r"|HOST_CLOCK_\w+|mach_absolute_time|usleep|nanosleep|retro_sleep|Sleep\s*\(|sleep_for)")
BLANK = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', re.S)

FLAGS = ["-fsyntax-only", "-std=c89", "-ansi", "-pedantic", "-Werror=pedantic",
         "-Werror=declaration-after-statement", "-Wno-long-long", "-Wno-variadic-macros",
         "-DHAVE_THREADS", "-D_M_X64", "-D_ARCH_64", "-msse2"]
INCLUDES = ["-I.", "-ICommon", "-Iext", "-Ilibretro", "-Ilibretro/libretro-common/include",
            "-isystem", "ext/vulkan"]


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


def check_c89(files):
    bad = False
    cc = os.environ.get("CC", "cc").split()
    for f in files:
        if not f.endswith(".c") or f.startswith(NOT_C89):
            continue
        # Vulkan's headers are of a later C; as system headers they may be.
        inc = INCLUDES + (["-isystem", "."] if f == "Common/GPU/Vulkan/VulkanHeap.c" else [])
        if f == "Common/GPU/Vulkan/VulkanHeap.c":
            inc = ["-isystem", "."]
        # The console's library, by the header the checks have of it.
        if f.startswith("Common/GPU/Deko3D/"):
            inc = ["-DHAVE_DEKO3D", "-Dinline=__inline__", "-isystem", "Tools/deko3d/include"] + INCLUDES
        r = subprocess.run(cc + FLAGS + inc + [f], stderr=subprocess.PIPE, universal_newlines=True)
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


def main():
    os.chdir(ROOT)
    files = sources()
    bad = check_cxx(files, "--update" in sys.argv[1:])
    bad = check_c89(files) or bad
    bad = check_clocks(files) or bad
    if bad:
        print("FAIL: see above")
        return 1
    print("New code is C89, and nothing reads the host's clock but sockets.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
