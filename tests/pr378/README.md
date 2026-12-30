# FaceTime HD regression tests for [#378](https://github.com/patjak/facetimehd/pull/378)

These tests compare [170e567](https://github.com/ghostzali/facetimehd/commit/170e567d8efb313c0b5c9dd30b4f3d1be99dbdc1) with [eef18d7](https://github.com/ghostzali/facetimehd/commit/eef18d7e5e5d26ee970fbc01cb759d81ed22657b). With one pending bit, a failed SHAREDMALLOC request used to spin until the harness stopped it. On eef18d7 the worker returns after one attempt, leaving the request in the ring for a later matching interrupt.

| Test cases | Recorded output |
| --- | --- |
| [SHAREDMALLOC, stuck IRQ and removal with a running worker](irq/irq.c) | [IRQ traces for both revisions](results.txt#L1-L36) |
| [Probe, resume and teardown](pci/model.c) | [PCI traces](results.txt#L37-L59) |
| [ISP allocation, firmware and cleanup](isp/model.c) | [ISP traces](results.txt#L60-L107) |

The [six kernel builds](build/build.log) and [MacBook10,1 capture, reload and S3 results](hardware.md) cover eef18d7. Fault injection and the forced worker schedules run in userspace.

## Run the tests

Use Linux, Python 3, Git, GCC with undefined-behaviour sanitizer support and pthreads. The branch includes both tested commits in its history. Use a regular Git clone so the runner can read them.

    git clone --single-branch --branch pr378-tests https://github.com/ludohirst/facetimehd.git facetimehd-pr378
    cd facetimehd-pr378
    python3 -B tests/pr378/run.py . --suite irq

For the full suite, run the following command from the repository root.

    python3 -B tests/pr378/run.py .

The [runner](run.py) reads pinned Git objects, builds in temporary directories and requires no root access or camera. Compare the output with [results.txt](results.txt). A successful exit means the observations matched the assertions, including the control failures and the remaining issues below.

## Observations

| Model case | 170e567 | eef18d7 |
| --- | --- | --- |
| One pending bit, 32-byte request, persistent kzalloc or allocate_resource failure | Harness cutoff at 1,024 attempts and one status read | One attempt, no reply, same slot, worker returned |
| Fail once, then succeed | Retried immediately in the same drain | The next supplied matching IRQ produced one reply and advanced one slot |
| Zero-size allocation | Cut off after 1,024 reads of the size | One size read, zero allocations, no reply |
| First firmware command fails, normal remove, or remove after a powerdown timeout | Last ISP_IRQ_ENABLE and PCI 0x94 values at free_irq were 0xf8 and 0x200 | Both were zero |
| Status stays high for 500 passes | Called disable_irq, then wrote 0x200 to PCI 0x94 | Called disable_irq and returned without that write |

A retry needs the matching status bit again. The harness supplies it explicitly. If the same bit reappears during the current worker, the retry can occur on the next pass of that worker. With the bit permanently asserted and allocation always failing, eef18d7 made 500 attempts over 500 passes and called disable_irq once. Real firmware behaviour after an unanswered request remains unknown.

### Separate observations on both revisions

* **Work already running during removal.** In [irq/irq.c](irq/irq.c#L141-L168), `teardown()` starts the extracted worker on a pthread. After the worker reads a quiet status and releases io_lock, a barrier pauses it. Removal runs through the stubbed free_irq and reaches cancel_work_sync. The worker continues, writes 0x200 to PCI 0x94 and finishes before cancellation returns. On eef18d7 the ISP mask stays zero and hardware deinit clears PCI 0x94 again. In a second schedule paused after the 500th pending read, disable_irq runs after free_irq. These traces show call ordering only. They do not establish MSI delivery or a hardware failure.
* **Exactly 500 clears.** With 499 pending passes the worker reads back zero. With 500 it calls disable_irq even if the last clear drained the bit. A final read could distinguish that case from a persistent source without issuing another clear.
* **Continuous refill.** In a deliberately busy one-slot IO_T2H simulation, the harness stopped after 1,024 replies inside one status pass. This is separate from the failed memory request.

### Coverage and limits

The harness extracts selected functions with Git and compiles them against userspace stand-ins. The IRQ test includes the ring implementation and the real worker. The PCI test stubs worker execution, injects 26 startup failures each in probe and resume, and checks ordering and retries. The ISP model covers 57 cases per revision, including 20 host allocation failures and four failed reservations. All 24 cleaned up. Two existing behaviours are recorded separately. A synthetic zero heap returns success without an IO channel. A shared allocation survives uninit if firmware never frees it or the reply stub fails.

There was no camera, module load, live firmware or kernel scheduler in these tests. The forced worker schedules use barriers and stubbed firmware stop commands. This suite exercises upstream #378 alone.

## Kernel builds

[build/build.log](build/build.log) records six x86-64 module builds of eef18d7. Ubuntu 5.4.0-26, 5.4.0-216, 6.8.0-31, Debian 6.12.122 and Fedora 7.2.11 and 7.3.11 all passed. The build checks module name, vermagic, PCI alias and firmware declaration. Kbuild emitted compiler version notices and skipped some BTF generation without vmlinux.

From the repository root, run `bash tests/pr378/build/build.sh /path/to/headers` with a prepared kernel build tree, make, GCC and modinfo. This builds the current checkout in a temporary directory. This branch retains the driver sources from eef18d7.

To repeat the matrix, `python3 -B tests/pr378/build/rebuild.py .` reads eef18d7 from Git and requires four cached Podman images with the listed headers. Set `FACETIMEHD_U20`, `FACETIMEHD_U24`, `FACETIMEHD_DEB` and `FACETIMEHD_FED` to equivalent local images. The script uses offline containers and never pulls images or installs modules.
