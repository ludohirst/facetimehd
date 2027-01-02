# Build and capture on MacBook10,1

[Runtime PM on top of #378, commit `7563f95`](https://github.com/jonathanmaxberman/facetimehd/commit/7563f956e8d0dc36ec40adf47060357b27ee7e13) built and captured successfully on Fedora 45, kernel `7.3.11-300.fc45.x86_64`. The test build added a module version marker.

With `power/control=on`, the camera delivered 300 frames via mmap at 848×588 YUYV, configured for 30 fps. The first frame arrived after 325 ms.

With `power/control=auto`, the camera woke and captured 30 frames on each of three opens. The driver reloaded `1675_01XX.dat` each time. The camera and parent port were in D3hot before and after each cycle.

| Runtime wake | Capture | First frame | Return to idle |
| --- | --- | ---: | ---: |
| 1 | read, 30 frames | 870 ms | 2,594 ms |
| 2 | mmap, 30 frames | 868 ms | 2,516 ms |
| 3 | read, 30 frames | 871 ms | 2,436 ms |

Timings run from open to first frame and from close to observed runtime suspension. This run did not test system sleep.

## Restoration

The test module unloaded and the immediate journal check passed. The runner marked the overall run `STOPPED` at the final log check. The journal showed `Failed to lock S2 PLL: 0xc902c902` about 560 ms after the test driver's final teardown, during the switch back to the installed driver. The message does not identify the driver version.

The original driver and power settings were restored and verified. The original driver captured 30 frames both before and after the trial.

## Awake idle power

A [separate power comparison](power.md) used the same revision with the camera closed. With automatic camera suspension the processor spent 62.33% of the lit interval in package C8 and 70.16% of the blanked interval in package C10. The [minute readings](power.csv) and [test log](power.log) include both camera policies.

[Six kernel builds](build.log) · [Userspace simulations](results.txt)
