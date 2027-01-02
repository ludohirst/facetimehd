# FaceTime HD · combining runtime PM with #378

The [merge commit](https://github.com/ludohirst/facetimehd/commit/2ee92ba7557edb52175db8f5d9e98d8d02049de8) combines [Jonathan’s runtime-pm-fixes at f4e3f40](https://github.com/jonathanmaxberman/facetimehd/commit/f4e3f4065cb36e2147a0461e86ba6f9bd1b9d660) with [ghostzali’s #378 at eef18d7](https://github.com/ghostzali/facetimehd/commit/eef18d7e5e5d26ee970fbc01cb759d81ed22657b). The head of [#372](https://github.com/patjak/facetimehd/pull/372) was `3390912` when we tested. The fixes branch includes the additional calibration and lifecycle fixes.

The merge alone has tree ID `45ace0545d0e20bdf6fe1987da1b0d952c5a7c05`. This is the version tested on the [MacBook10,1](hardware.md). The next commit adds only the material in this directory.

## Follow-up on [`runtime-pm-on-378` at `7563f95`](https://github.com/jonathanmaxberman/facetimehd/commit/7563f956e8d0dc36ec40adf47060357b27ee7e13)

Jonathan added the driver-local PM wrapper on top of `2ee92ba`. The [MacBook10,1 test](7563f95/hardware.md) passed build and capture, including three runtime wakes. The notes cover a separate log message during restoration. [All six kernel builds](7563f95/build.log) passed, including Ubuntu 5.4.0-216. The [userspace results](7563f95/results.txt) cover the wrapper and simulated resume failures.

The [awake idle measurements](7563f95/power.md) compare both camera power policies with the display on and off. The camera and port reached D3hot in both automatic intervals. The processor reached package C10 with the display off.

The driver files on this branch still contain the original merge. The instructions below reproduce that merge.

## Review the changes

Choose the starting point you have. Each diff leads to the same tree. Apply just one if you want to reproduce it locally. The `pr372-tests` branch already contains the resolution.

| Starting point | Review on GitHub | Patch |
| --- | --- | --- |
| `runtime-pm-fixes` at `f4e3f40` | [Three changed files](https://github.com/ludohirst/facetimehd/compare/f4e3f4065cb36e2147a0461e86ba6f9bd1b9d660...2ee92ba7557edb52175db8f5d9e98d8d02049de8) | [from-f4e3f40.patch](from-f4e3f40.patch) |
| #378 at `eef18d7` | [Seven changed files](https://github.com/ludohirst/facetimehd/compare/eef18d7e5e5d26ee970fbc01cb759d81ed22657b...2ee92ba7557edb52175db8f5d9e98d8d02049de8) | [from-eef18d7.patch](from-eef18d7.patch) |

### Probe, runtime suspend and cleanup

- Probe allocates the private state. A failed probe releases it. A failed resume keeps the device registered and releases the resources acquired during that boot.
- After PCI setup, [`fthd_hw_release()`](https://github.com/ludohirst/facetimehd/blob/2ee92ba7557edb52175db8f5d9e98d8d02049de8/fthd_drv.c#L501-L551) handles both failed startup and normal shutdown. It masks interrupts if the ISP started, frees the IRQ and waits for the worker before releasing ISP resources.
- Standalone #378 cleans up within `isp_init()` on failure. Here `isp_init()` returns the error to the shared release path. The `isp_started` flag determines whether the ISP needs a reset. Only a completed firmware boot receives stop commands.
- [ISP resource cleanup](https://github.com/ludohirst/facetimehd/blob/2ee92ba7557edb52175db8f5d9e98d8d02049de8/fthd_isp.c#L461-L504) clears `set_file`, `fw_args`, `heap`, `ipc_queue`, `firmware`, `mem` and channel aliases. This lets the next resume load calibration into the same private state.
- On a stuck IRQ this tree uses `fthd_irq_disable()` to mask the device. Standalone #378 calls `disable_irq()`. The PM model stubs the worker. The [standalone IRQ tests](https://github.com/ludohirst/facetimehd/tree/pr378-tests/tests/pr378) cover worker ordering separately.

## Run the userspace tests

Use Linux, Python 3, Git with `--path-format` support and GCC with undefined-behaviour sanitizer support. A regular clone includes both parents. Run these commands from the repository root after cloning.

    git clone --single-branch --branch pr372-tests https://github.com/ludohirst/facetimehd.git facetimehd-pr372
    cd facetimehd-pr372
    python3 -B tests/pr372/run.py . --base eef18d7
    python3 -B tests/pr372/run.py . --base f4e3f40

The [runner](run.py) uses a temporary Git index, applies the selected diff and checks the full tree ID before compiling the [model](model.c). It leaves your checkout unchanged and never installs or loads a module.

Append `--compat` to include the [optional patch](optional-0438a0c.patch) from [0438a0c](https://github.com/ludohirst/facetimehd/commit/0438a0c30882a4ea995ba045d9fd8defbc3f537e). This accounts for backported PM helpers and corrects a debugfs return value on older kernels. The resulting tree ID is `d5502afd607adb47a6392dfec4242ad021dfc8f9`.

To build the selected driver too, append `--headers /path/to/headers` with make, modinfo and prepared kernel headers available.

## Results

[Hardware observations](hardware.md) cover five runtime wakes on the fixes branch and twenty on the merge. The merge also passed three closed-camera S3 cycles. The open-handle trial ended before same-handle capture could be checked.

[Userspace results](results.txt) cover both patch directions with and without the compatibility change. Each run uses simulated 1675 and 1871 calibration profiles. Each profile completed 30 calibrated resume/suspend cycles on the same private state, including successful retries after 28 injected failures. The model checks cleanup, resource counts, pointer resets and busy suspend. Real streaming, interrupt delivery and the Linux PM core are outside this simulation.

| x86-64 kernel | [Combined](build-plain.log) | [With 0438a0c](build-compat.log) |
| --- | --- | --- |
| Ubuntu 5.4.0-26 | Pass | Pass |
| Ubuntu 5.4.0-216 | Duplicate `pm_runtime_resume_and_get` | Pass |
| Ubuntu 6.8.0-31 | Pass | Pass |
| Debian 6.12.122 | Pass | Pass |
| Fedora 7.2.11 | Pass | Pass |
| Fedora 7.3.11 | Pass | Pass |
