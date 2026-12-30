#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare PCI lifecycle ordering on the last two revisions of PR #378."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

if len(sys.argv) != 2:
    raise SystemExit("Usage: python3 run.py /path/to/facetimehd")
repo = Path(sys.argv[1]).resolve()
root = Path(__file__).resolve().parent
versions = (
    '170e567d8efb313c0b5c9dd30b4f3d1be99dbdc1',
    'eef18d7e5e5d26ee970fbc01cb759d81ed22657b',
)


def git(*args):
    return subprocess.check_output(['git', '-C', repo, *args], text=True)


def extract(sha, filename, functions):
    source = git('show', f'{sha}:{filename}')
    for name in functions.split():
        matches = list(re.finditer(rf'^[\w \t]+\b{name}\([^;{{}}]*\)\s*\{{.*?^\}}', source, re.S | re.M))
        if len(matches) != 1:
            raise RuntimeError(f'expected a single definition of {name} in {filename} at {sha}')
        line = source.count('\n', 0, matches[0].start()) + 1
        yield f'#line {line} "{filename}"\n{matches[0].group(0)}\n'


for updated, sha in enumerate(versions):
    print(f'PCI model {sha}', flush=True)
    definitions = [
        *extract(sha, 'fthd_buffer.c', 'iommu_allocator_init iommu_allocator_destroy fthd_buffer_init fthd_buffer_exit'),
        *extract(sha, 'fthd_isp.c', 'isp_powerdown isp_uninit'),
        *extract(sha, 'fthd_hw.c', 'fthd_irq_enable fthd_irq_disable fthd_hw_init fthd_hw_deinit'),
        *extract(sha, 'fthd_drv.c',
                 'fthd_pci_release_mem fthd_pci_reserve_mem fthd_irq_uninstall fthd_irq_install '
                 'fthd_pci_set_dma_mask fthd_stop_firmware fthd_pci_remove fthd_pci_init '
                 'fthd_firmware_start fthd_pci_probe fthd_pci_suspend fthd_pci_resume'),
    ]
    with tempfile.TemporaryDirectory() as work:
        directory = Path(work)
        (directory / 'callbacks.inc').write_text(''.join(definitions))
        executable = directory / 'pci'
        subprocess.run(['gcc', '-O2', '-Wall', '-Werror', '-std=gnu11',
                        '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error',
                        f'-DUPDATED={updated}', '-I', directory, root/'model.c',
                        '-o', executable], check=True)
        subprocess.run([executable], check=True, timeout=5)
