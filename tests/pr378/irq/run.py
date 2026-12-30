#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise upstream #378 IRQ handling. Usage: python3 run.py /path/to/facetimehd"""
import pathlib
import re
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
REVS = (
    "170e567d8efb313c0b5c9dd30b4f3d1be99dbdc1",
    "eef18d7e5e5d26ee970fbc01cb759d81ed22657b",
)

def extract(path, sha, file, names):
    src = subprocess.check_output(["git", "-C", path, "show", sha + ":" + file], text=True)
    code = []
    for name in names:
        defs = list(re.finditer(r"^\w[\w \t*]*\b" + name + r"\s*\([^;{}]*\)\s*\{.*?^\}", src, re.M | re.S))
        if len(defs) != 1:
            raise ValueError((sha, file, name))
        line = src[:defs[0].start()].count("\n") + 1
        code += [f'#line {line} "{file}"', defs[0].group(0), ""]
    return "\n".join(code)

def run(path):
    with tempfile.TemporaryDirectory() as tmp:
        temp = pathlib.Path(tmp)
        for idx, sha in enumerate(REVS):
            print("Revision", sha, flush=True)
            main = extract(path, sha, "fthd_ringbuf.c", [
                "get_entry_addr", "fthd_channel_ringbuf_send", "fthd_channel_ringbuf_receive"])
            main += extract(path, sha, "fthd_hw.c", ["fthd_irq_enable", "fthd_irq_disable", "fthd_hw_deinit"])
            main += extract(path, sha, "fthd_isp.c", ["isp_mem_create", "isp_mem_destroy"])
            main += extract(path, sha, "fthd_drv.c", [
                "sharedmalloc_handler", "terminal_handler", "buf_t2h_handler", "io_t2h_handler",
                "fthd_handle_irq", "fthd_irq_uninstall", "fthd_irq_work", "fthd_irq_handler",
                "fthd_stop_firmware", "fthd_pci_remove"])
            (temp / "driver.inc").write_text(main)
            subprocess.run(["gcc", "-std=gnu11", "-O2", "-Wall", "-Werror", "-Wno-unused-but-set-variable", "-pthread",
                            "-fsanitize=undefined", "-fsanitize-undefined-trap-on-error", "-I", tmp, f"-DSTAGE={idx}",
                            str(HERE / "irq.c"), "-o", str(temp / "irq")], check=True)
            subprocess.run([str(temp / "irq")], check=True, timeout=10)
    print("IRQ traces matched. See README for remaining observations.")

if __name__ == "__main__":
    run(sys.argv[1])
