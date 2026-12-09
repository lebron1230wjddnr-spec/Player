import os, sys, subprocess, concurrent.futures as cf, pathlib, re

# usage: python -m ziglang 가 되는 환경에서  python build.py <출력폴더>
HERE = pathlib.Path(__file__).resolve().parent
SRC = HERE.parent.parent / "melonDS-android-lib" / "src"
OUT = pathlib.Path(sys.argv[1])
OBJ = OUT / "obj"; OBJ.mkdir(parents=True, exist_ok=True)
ZIG = [sys.executable, "-m", "ziglang"]
TARGET = ["-target", "x86_64-windows-gnu"]

(OUT / "gen").mkdir(exist_ok=True)
(OUT / "gen" / "version.h").write_text('#pragma once\n#define MELONDS_URL "x"\n#define MELONDS_VERSION_BASE "1.1"\n#define MELONDS_VERSION_SUFFIX ""\n#define MELONDS_VERSION "1.1"\n')

cm = (SRC / "CMakeLists.txt").read_text(encoding="utf-8")
block = cm[cm.index("add_library(core STATIC"):cm.index("blip-buf/blip_buf.c)") + len("blip-buf/blip_buf.c")]
srcs = [SRC / s for s in re.findall(r"[\w/\-]+\.(?:cpp|c)\b", block)]
teakra = SRC / "teakra" / "src"
tcm = (teakra / "CMakeLists.txt").read_text(encoding="utf-8")
tblock = tcm[tcm.index("add_library(teakra"):tcm.index(")", tcm.index("add_library(teakra"))]
srcs += [teakra / s for s in re.findall(r"[\w]+\.cpp\b", tblock)]
srcs.append(HERE / "harness.cpp")

defs = ["-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-D_USE_MATH_DEFINES"]
inc = ["-I", str(SRC), "-I", str(SRC / "teakra" / "include"), "-I", str(OUT / "gen")]

def compile(src):
    obj = OBJ / (("teakra_" if "teakra" in str(src) else "") + src.parent.name + "_" + src.name + ".o")
    if obj.exists() and obj.stat().st_mtime > src.stat().st_mtime and src.name != "harness.cpp":
        return src, 0, ""
    if src.suffix == ".c":
        cmd = ZIG + ["cc"] + TARGET + ["-O2", "-std=c11", "-fwrapv"] + defs + inc + ["-c", str(src), "-o", str(obj)]
    else:
        extra = ["-I", str(teakra)] if "teakra" in str(src) else []
        cmd = ZIG + ["c++"] + TARGET + ["-O2", "-std=c++17", "-fwrapv", "-Wno-invalid-offsetof", "-w"] + defs + inc + extra + ["-c", str(src), "-o", str(obj)]
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    return src, r.returncode, r.stderr

fails = 0
with cf.ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
    for src, rc, err in ex.map(compile, srcs):
        if rc:
            fails += 1
            print("FAIL", src.name); print(err[:3000])
print("compiled", len(srcs), "fails", fails)
if fails: sys.exit(1)
exe = OUT / "harness.exe"
r = subprocess.run(ZIG + ["c++"] + TARGET + ["-O2", "-o", str(exe)] + [str(p) for p in OBJ.glob("*.o")] + ["-lws2_32"], capture_output=True, text=True, encoding="utf-8", errors="replace")
print("link rc", r.returncode); print(r.stderr[:4000])
sys.exit(r.returncode)
