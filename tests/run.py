#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compile the driver's recovery and streaming paths against userspace mocks."""

import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def section(filename, first, last=None):
    """Copy complete driver definitions and keep diagnostics in the original file."""
    source = (ROOT / filename).read_text()

    def definition(name):
        # Driver definitions start in column zero, with the closing brace there too.
        pattern = rf"^\w[\w \t*]*\b{name}\s*(?:\([^;{{}}]*\)|=)\s*\{{.*?^\}};?"
        matches = list(re.finditer(pattern, source, re.M | re.S))
        if len(matches) != 1:
            raise ValueError(f"expected one definition of {name} in {filename}")
        return matches[0]

    start = definition(first).start()
    end = definition(last or first).end()
    if start >= end:
        raise ValueError(f"check function order in {filename}")
    line = source.count("\n", 0, start) + 1
    return f'#line {line} "{filename}"\n{source[start:end]}\n'


def prepare(work):
    # Keep the real driver types and PM compatibility helper. mock.h supplies
    # the kernel types used by these headers.
    for name in ("drv", "reg", "ringbuf", "buffer", "v4l2", "isp"):
        filename = f"fthd_{name}.h"
        source = (ROOT / filename).read_text()
        (work / filename).write_text(re.sub(r"^#include <(linux|media)/.*>", "", source, flags=re.M))

    drv = "fthd_drv.c"
    video = "fthd_v4l2.c"
    (work / "abort.inc").write_text(section(drv, "fthd_camera_abort"))
    (work / "mapping.inc").write_text(
        section(video, "fthd_find_buffer", "fthd_buffer_cleanup")
        + section(video, "fthd_buffer_prepare")
    )
    (work / "video.inc").write_text(
        section(video, "fthd_find_buffer")
        + section(video, "fthd_complete_buffer", "fthd_buffer_queue")
        + section(video, "fthd_buffer_return_handler", "fthd_stop_streaming")
        + section(drv, "fthd_camera_ready", "fthd_camera_get")
        + section(video, "fthd_v4l2_open", "fthd_v4l2_release")
    )
    # Include the actual callback registration so an eager resume regression
    # runs through the simulated PM core.
    (work / "power.inc").write_text(
        section("fthd_ringbuf.c", "get_entry_addr", "fthd_channel_wait_ready")
        + section("fthd_isp.c", "isp_acpi_set_power", "isp_enable_sensor")
        + section("fthd_isp.c", "isp_defer_command", "fthd_stop_channel")
        + section(drv, "buf_t2h_handler", "fthd_camera_abort")
        + section(drv, "fthd_irq_work")
        + section(drv, "fthd_stop_firmware")
        + section(drv, "fthd_firmware_start", "fthd_camera_get")
        + section(drv, "fthd_runtime_suspend", "fthd_pm_ops")
        + section(video, "fthd_buffer_queue_setup")
        + section(video, "fthd_s_ctrl")
        + section(video, "fthd_v4l2_open", "fthd_v4l2_release")
        + section(video, "fthd_v4l2_unregister")
    )


def run(work, suite, major, minor):
    print(f"Testing {suite} with the {major}.{minor} model", flush=True)
    binary = work / suite
    subprocess.run([
        "gcc", "-std=gnu11", "-O2", "-Wall", "-Werror", "-fno-strict-aliasing",
        "-fsanitize=undefined", "-fsanitize-undefined-trap-on-error",
        f"-DLINUX_VERSION_CODE=KERNEL_VERSION({major},{minor},0)",
        "-I", work, ROOT / "tests" / f"{suite}.c", "-o", binary,
    ], check=True, timeout=60)
    subprocess.run([binary], cwd=work, check=True, timeout=15)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="facetimehd-") as directory:
        build = Path(directory)
        prepare(build)
        run(build, "mapping", 7, 3)
        run(build, "video", 7, 3)
        for version in [(5, 4), (6, 8), (7, 3)]:
            run(build, "power", *version)
