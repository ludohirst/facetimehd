# Runtime PM on a MacBook10,1 with calibration

Fedora 45, kernel `7.3.11-300.fc45.x86_64`, FaceTime HD `14e4:1570`, 848×588 YUYV configured at 30 fps. Each build added a module version marker. The open PR head `3390912` was excluded.

- **Fixes** — `runtime-pm-fixes` commit `f4e3f4065cb36e2147a0461e86ba6f9bd1b9d660`.
- **Combined** — the same fixes with #378 at `eef18d7`, resolved as tree `45ace0545d0e20bdf6fe1987da1b0d952c5a7c05`. Both patch directions in [the README](README.md) produce this tree. The optional `0438a0c` was excluded.

## Runtime wake and capture

Both builds captured 300 frames under `on`. Under `auto`, each cycle began with the camera runtime-suspended, opened the camera, captured 30 frames, closed it and waited for it to suspend again. Capture alternated between read and mmap, starting with read. In all 25 cycles the driver logged `1675_01XX.dat`, the video node stayed registered, and the camera and parent port were both in D3hot before and after capture. Both builds passed the switch to `on`, another 30 frames and the return to `auto`.

| Build | Cycles passed | Median first frame (range) | Median time to idle (range) |
| --- | ---: | ---: | ---: |
| Fixes | 5/5 | 872 ms (870–873) | 2,132 ms (2,106–2,590) |
| Combined, first five | 5/5 | 870 ms (869–872) | 2,516 ms (2,190–2,605) |
| Combined, including the first five | 20/20 | 872 ms (869–875) | 2,478 ms (2,109–2,605) |

Timing runs from open to the first complete frame and from final close to the first observed runtime suspension. These samples do not establish a performance difference or a power saving.

The combined build also delivered 30 frames after rapid reopen and 30 frames through a second handle after the first closed. Reading `channel_io` in debugfs woke the suspended camera, returned output and allowed it to suspend again.

## System sleep on the combined build

With no camera clients open, the same module remained bound through all three confirmed deep S3 cycles. The external camera resume helper was temporarily masked and restored each time. The driver logged `1675_01XX.dat` in each sleep and recapture interval.

| Before closing the lid | Capture after unlocking | Open to first frame | Camera and port after capture |
| --- | ---: | ---: | --- |
| auto, both in D3hot | 60 frames | 893 ms | D3hot |
| auto, both in D3hot | 60 frames | 880 ms | D3hot |
| on, both in D0 | 60 frames | 317 ms | D0 |

**Separate open-handle trial — inconclusive.** With one idle handle open under `on`, the kernel logged `facetimehd 0000:03:00.0: PM: failed to suspend async: error -16`. This is consistent with the expected `-EBUSY` refusal. The system counters did not match exactly one failed suspend and zero successes. The runner did not record the actual deltas and stopped before recapturing on the same handle.

The runner verified restoration of the installed driver and power policies and removed temporary files. It skipped the final installed-driver capture after stopping. System sleep was not tested on the fixes branch alone in this run.
