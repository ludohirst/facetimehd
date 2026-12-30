#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reproduce the integration in a disposable Git index. No checkout or branch changes."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

here = Path(__file__).resolve().parent
bases = {
    "eef18d7": "eef18d7e5e5d26ee970fbc01cb759d81ed22657b",
    "f4e3f40": "f4e3f4065cb36e2147a0461e86ba6f9bd1b9d660",
}
expected = {
    False: "45ace0545d0e20bdf6fe1987da1b0d952c5a7c05",
    True: "d5502afd607adb47a6392dfec4242ad021dfc8f9",
}
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("repo", type=Path, help="local facetimehd clone containing the selected base")
parser.add_argument("--base", choices=bases, default="eef18d7")
parser.add_argument("--compat", action="store_true", help="also apply 0438a0c")
parser.add_argument("--headers", type=Path, nargs="+", help="also compile against local kernel headers")
args = parser.parse_args()
objects = subprocess.check_output(["git", "-C", args.repo.resolve(), "rev-parse",
                                   "--path-format=absolute", "--git-path", "objects"], text=True).strip()
env = dict(os.environ, GIT_ALTERNATE_OBJECT_DIRECTORIES=objects)

def git(*cmd):
    return subprocess.check_output(["git", "-C", tmp, *cmd], env=env)

def read(path):
    return git("show", ref + ":" + path).decode()

def prepare():
    subprocess.run(["git", "init", "-q", tmp], check=True)
    git("read-tree", bases[args.base])
    git("apply", "--cached", here / ("from-" + args.base + ".patch"))
    if args.compat:
        git("apply", "--cached", here / "optional-0438a0c.patch")
    tree = git("write-tree").decode().strip()
    if tree != expected[args.compat]:
        raise SystemExit("Unexpected tree " + tree)
    print("Base", args.base, "compat", args.compat, "verified tree", tree, flush=True)
    return tree

def function(path, name):
    src = read(path)
    match = re.search(r"^\w[^;\n]*\b"+name+r"\([^;{}]*\)\s*\{.*?^\}",src,re.M|re.S)
    if not match:
        raise RuntimeError(name)
    n = src[:match.start()].count("\n")+1
    return f'#line {n} "{path}"\n{match[0]}\n'

def part(text, start, end):
    return text[text.index(start):text.index(end,text.index(start))]

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as d:
        tmp = Path(d)
        ref = prepare()
        isp, drv = read("fthd_isp.h"),read("fthd_drv.h")
        (tmp / "types.inc").write_text(
            part(isp, "#define FTHD_MEM_FIRMWARE", "enum fthd_isp_cmds") +
            part(isp, "struct isp_mem_obj {", "struct isp_cmd_channel_info {") +
            part(read("fthd_reg.h"), "#define ISP_FW_CHAN_CTRL", "#endif") +
            part(read("fthd_ringbuf.h"), "#define FTHD_RINGBUF_ENTRY_SIZE", "struct fw_channel;") +
            part(drv, "struct fw_channel {", "struct fthd_private {") +
            "struct fthd_private { struct pci_dev *pdev; bool isp_started, hw_active; int users, irq_work;\n" +
            part(drv,"struct resource *mem;", "/* camera config */") +
            "int sensor_id0, sensor_id1; };\n")
        names = ["isp_mem_create","isp_mem_init","isp_mem_destroy","isp_load_firmware",
                 "isp_free_channel_info","isp_get_chan_index","isp_fill_channel_info",
                 "isp_free_set_file", "isp_release_resources", "isp_uninit", "isp_powerdown",
                 "fthd_isp_cmd_set_loadfile", "isp_init"]
        hw = ["fthd_irq_enable", "fthd_irq_disable", "fthd_hw_init", "fthd_hw_deinit"]
        drv_names = ["fthd_irq_uninstall", "fthd_firmware_start", "fthd_stop_firmware",
                     "fthd_hw_release", "fthd_hw_up", "fthd_hw_down",
                     "fthd_runtime_resume", "fthd_runtime_suspend"]
        (tmp / "functions.inc").write_text(
            "".join(function("fthd_isp.c", n) for n in names)
            + "".join(function("fthd_hw.c", n) for n in hw)
            + "".join(function("fthd_drv.c", n) for n in drv_names))
        exe = tmp/"test"
        subprocess.run(["gcc","-std=gnu11","-g","-O1","-Wall","-Werror",
                        "-fsanitize=undefined","-fsanitize-undefined-trap-on-error",
                        "-I",d,str(here/"model.c"),"-o",str(exe)],check=True)
        subprocess.run([str(exe)],check=True,timeout=8)
        if args.headers:
            for name in git("ls-tree", "--name-only", ref).decode().splitlines():
                if name == "Makefile" or name.endswith((".c", ".h")):
                    (tmp/name).write_bytes(git("show", ref + ":" + name))
            subprocess.run(["bash", here/"build.sh", *(h.resolve() for h in args.headers)],
                           cwd=tmp, check=True)
