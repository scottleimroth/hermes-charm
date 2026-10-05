#!/usr/bin/env python3
"""Build + run the headless LVGL simulator and write PNG screenshots to sim/out/.
Needs only gcc + python3 (no make/SDL). LVGL comes from ../managed_components
(populated by the firmware build).  Usage:  python3 build_sim.py"""
import concurrent.futures as cf, glob, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
LVGL = os.path.join(HERE, "..", "managed_components", "lvgl__lvgl")
OBJ = os.path.join(HERE, "build")
CFLAGS = ["-O1", "-w", "-DLV_CONF_INCLUDE_SIMPLE", "-DLV_LVGL_H_INCLUDE_SIMPLE",
          "-I" + HERE, "-I" + os.path.join(HERE, "..", "main"), "-I" + LVGL, "-I" + os.path.join(LVGL, "src")]

def compile_one(src, extra=()):
    rel = os.path.relpath(src, os.path.join(HERE, ".."))
    obj = os.path.join(OBJ, rel.replace(os.sep, "_").replace("..", "up") + ".o")
    deps = [src, os.path.join(HERE, "lv_conf.h")]
    if os.path.exists(obj) and all(os.path.getmtime(obj) >= os.path.getmtime(d) for d in deps):
        return obj
    subprocess.run(["gcc", *CFLAGS, *extra, "-c", src, "-o", obj], check=True)
    return obj

def main():
    if not os.path.isdir(LVGL):
        sys.exit("LVGL not found: run the firmware build once first (it downloads managed_components)")
    os.makedirs(OBJ, exist_ok=True)
    srcs = glob.glob(os.path.join(LVGL, "src", "**", "*.c"), recursive=True)
    with cf.ThreadPoolExecutor(os.cpu_count() or 4) as ex:
        objs = list(ex.map(compile_one, srcs))
    objs.append(compile_one(os.path.join(HERE, "..", "main", "ui.c"), ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers"]))
    objs.append(compile_one(os.path.join(HERE, "sim_main.c")))
    exe = os.path.join(OBJ, "charm_sim")
    subprocess.run(["gcc", "-o", exe, *objs, "-lm"], check=True)
    out = os.path.join(HERE, "out")
    os.makedirs(out, exist_ok=True)
    for f in glob.glob(os.path.join(out, "*.png")):
        os.remove(f)
    subprocess.run([exe, out], check=True)
    subprocess.run([sys.executable, os.path.join(HERE, "raw2png.py"), out], check=True)

if __name__ == "__main__":
    main()
