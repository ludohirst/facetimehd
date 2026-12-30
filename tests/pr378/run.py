#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare the two pinned #378 revisions using a local clone."""
from pathlib import Path
import argparse
import subprocess
import sys

root = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("repo", type=Path, help="local facetimehd repository")
parser.add_argument("--suite", choices=["irq", "pci", "isp"], help="only run this model")
args = parser.parse_args()
repo = args.repo.resolve()
old = "170e567d8efb313c0b5c9dd30b4f3d1be99dbdc1"
new = "eef18d7e5e5d26ee970fbc01cb759d81ed22657b"
parent = subprocess.run(["git", "-C", repo, "rev-parse", "--verify", new+"^"],
                        stdout=subprocess.PIPE, text=True)
if parent.returncode or parent.stdout.strip() != old:
    raise SystemExit("Expected eef18d7 and its parent 170e567. See README.md for the fetch command.")
for suite in ([args.suite] if args.suite else ["irq", "pci", "isp"]):
    print("==", suite.upper(), "==", flush=True)
    subprocess.run([sys.executable, "-B", root/suite/"run.py", repo], check=True, timeout=90)
print("Expected observations reproduced, including the cases flagged in README.md.")
