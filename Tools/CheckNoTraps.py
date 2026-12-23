#!/usr/bin/env python3
# A core reports through the log and carries on: nothing in it writes to stdout or stderr, ends
# the process, raises a trap or opens a dialog. This scans the core's sources for the calls that
# would, outside comments and strings. Run from the repo root; exits 1 with the list when any is found.
import os
import re
import sys

DIRS = ("Common", "Core", "GPU", "libretro", "ext/libkirk", "ext/aemu_postoffice_client")
SKIP = ("libretro/libretro-common", "libretro/test")
EXTS = (".c", ".cpp", ".h", ".m", ".mm")

# Debug builds only: the _dbg_assert_ family and the checks under _DEBUG.
ALLOWED = {
    "Common/Log.h": ("Crash",),
    "Common/CommonFuncs.h": ("Crash", "__debugbreak"),
    "GPU/Common/TextureCacheCommon.h": ("Crash",),
    "Core/MIPS/IR/IRInterpreter.cpp": ("Crash",),
}

CALLS = re.compile(
    r"(?<![\w.>:])(?:std::)?"
    r"(printf|puts|putchar|perror|abort|exit|_exit|_Exit|quick_exit|terminate|assert|_assert_|_assert_msg_"
    r"|Crash|DebugBreak|__debugbreak|__builtin_trap|MessageBoxA|MessageBoxW|MessageBox|ExitProcess|TerminateProcess)"
    r"\s*\(")
STREAMS = re.compile(r"\b(?:fprintf|fputs|fputc|fwrite|vfprintf|fflush)\s*\([^;]*?\b(stderr|stdout)\b")
BLANK = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"\((?:.|\n)*?\)"|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)


def blank(m):
    return re.sub(r"[^\n]", " ", m.group(0))


def main():
    found = []
    for top in DIRS:
        for base, dirs, names in os.walk(top):
            rel = base.replace(os.sep, "/")
            if any(rel == s or rel.startswith(s + "/") for s in SKIP):
                dirs[:] = []
                continue
            for name in sorted(names):
                if not name.endswith(EXTS):
                    continue
                path = rel + "/" + name
                with open(path, encoding="utf-8", errors="replace") as f:
                    text = BLANK.sub(blank, f.read())
                allowed = ALLOWED.get(path, ())
                for m in CALLS.finditer(text):
                    if m.group(1) not in allowed:
                        found.append((path, text.count("\n", 0, m.start()) + 1, m.group(1)))
                for m in STREAMS.finditer(text):
                    found.append((path, text.count("\n", 0, m.start()) + 1, m.group(1)))
    for path, line, what in found:
        print("%s:%d: %s" % (path, line, what))
    if found:
        print("FAIL: %d calls that print, trap or end the process" % len(found))
        return 1
    print("No prints, traps or exits in the core's sources.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
