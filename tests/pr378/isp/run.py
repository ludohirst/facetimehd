#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run extracted ISP functions in a single-threaded userspace model. No real I/O."""
import re
import sys
import tempfile
import subprocess
from pathlib import Path

here = Path(__file__).resolve().parent
if len(sys.argv) != 2:
    raise SystemExit("Usage: python3 run.py /path/to/facetimehd")
repo = Path(sys.argv[1]).resolve()
refs = ("170e567d8efb313c0b5c9dd30b4f3d1be99dbdc1",
        "eef18d7e5e5d26ee970fbc01cb759d81ed22657b")

def read(path):
    return subprocess.check_output(["git", "-C", str(repo), "show", ref + ":" + path], text=True)

def function(path, name):
    src = read(path)
    match = re.search(r"^\w[^;\n]*\b"+name+r"\([^;{}]*\)\s*\{.*?^\}",src,re.M|re.S)
    if not match:
        raise RuntimeError(name)
    n = src[:match.start()].count("\n")+1
    return f'#line {n} "{path}"\n{match[0]}\n'

def part(text, start, end):
    return text[text.index(start):text.index(end,text.index(start))]

for updated, ref in enumerate(refs):
    print("ISP model", ref, flush=True)
    with tempfile.TemporaryDirectory() as d:
        tmp = Path(d)
        isp, drv = read("fthd_isp.h"),read("fthd_drv.h")
        (tmp / "types.inc").write_text(
            part(isp, "#define FTHD_MEM_FIRMWARE", "enum fthd_isp_cmds") +
            part(isp, "struct isp_mem_obj {", "struct isp_cmd_channel_info {") +
            part(read("fthd_reg.h"), "#define ISP_FW_CHAN_CTRL", "#endif") +
            part(read("fthd_ringbuf.h"), "#define FTHD_RINGBUF_ENTRY_SIZE", "struct fw_channel;") +
            part(drv, "struct fw_channel {", "struct fthd_private {") +
            "struct fthd_private { struct pci_dev *pdev;\n" +
            part(drv,"struct resource *mem;", "/* camera config */") +
            "int sensor_id0, sensor_id1; };\n")
        names = ["isp_mem_create","isp_mem_init","isp_mem_destroy","isp_load_firmware",
                 "isp_free_channel_info","isp_get_chan_index","isp_fill_channel_info",
                 "isp_free_mem", "isp_uninit",
                 "fthd_isp_cmd_set_loadfile", "isp_init"]
        (tmp / "functions.inc").write_text("".join(function("fthd_isp.c", n) for n in names)
                                      + function("fthd_drv.c", "sharedmalloc_handler"))
        exe = tmp/"test"
        subprocess.run(["gcc","-std=gnu11","-g","-O1","-Wall","-Werror",
                        "-fsanitize=undefined","-fsanitize-undefined-trap-on-error",
                        "-I",d,f"-DUPDATED={updated}",str(here/"model.c"),"-o",str(exe)],check=True)
        subprocess.run([str(exe)],check=True,timeout=8)
