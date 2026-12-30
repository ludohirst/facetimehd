#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Replay the module builds with local images. Never pull or install a module."""
from pathlib import Path
import io
import os
import sys
import tarfile
import subprocess
import tempfile

repo = Path(sys.argv[1]).resolve()
rev = "eef18d7e5e5d26ee970fbc01cb759d81ed22657b"
images = [
    ("U20", "7de179ea0972", "/usr/src/linux-headers-5.4.*-generic", ["5.4.0-26-generic","5.4.0-216-generic"]),
    ("U24", "9d4355365b30", "/usr/src/linux-headers-6.8.*-generic", ["6.8.0-31-generic"]),
    ("DEB", "6ab6dcd9756d", "/usr/src/linux-headers-6.12.*-amd64", ["6.12.122+deb13-amd64"]),
    ("FED", "3d8115cbab2a", "/usr/src/kernels/7.*", ["7.2.11-300.fc45.x86_64","7.3.11-300.fc45.x86_64"]),
]
def git(*args):
    return subprocess.check_output(["git","-C",repo,*args])

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root/"build.sh").write_bytes(Path(__file__).with_name("build.sh").read_bytes())
    for file in git("ls-tree", "--name-only", rev).decode().splitlines():
        if file == "Makefile" or file.endswith((".c",".h")):
            (root / file).write_bytes(git("show",rev+":"+file))
    data = io.BytesIO()
    with tarfile.open(mode="w",fileobj=data) as tf:
        tf.add(root, arcname=".")
for target, local_id, headers, releases in images:
    image = os.getenv("FACETIMEHD_"+target,local_id)
    shell = """mkdir /tmp/test
cd /tmp/test
tar --no-same-owner -xf -
echo "Testing eef18d7"
bash build.sh """+headers
    cmd = ["podman","run","--rm","--network=none","--pull=never","--user","65534:65534",
           "-i",image,"sh","-ec",shell]
    r = subprocess.run(cmd, input=data.getvalue(), stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=300)
    buf = r.stdout.decode(errors="replace")
    print(buf,end="",flush=True)
    r.check_returncode()
    verified = [s.split(" for ")[-1] for s in buf.splitlines() if s.startswith("Verified facetimehd.ko for ")]
    if sorted(releases) != sorted(verified):
        raise RuntimeError((rev, target, releases, verified))
