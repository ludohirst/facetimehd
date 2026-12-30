# Standalone #378 on a MacBook10,1

Tested `eef18d7e5e5d26ee970fbc01cb759d81ed22657b` on Fedora 45, kernel `7.3.11-300.fc45.x86_64`. The test build added a module version marker. The internal camera was `14e4:1570`, configured for 848×588 YUYV at 30 fps. The camera power policy stayed at `on`.

| Test | Complete frames | Open to first frame |
| --- | ---: | ---: |
| Continuous capture via mmap | 300 | 327 ms |
| Unload while idle, reload, capture via read | 30 | 324 ms |
| Deep S3 with the camera closed, then capture via mmap | 60 | 319 ms |

The driver logged `1675_01XX.dat` on both probes and during the S3 and recapture interval. The external camera resume helper was temporarily masked. The same module stayed bound across S3 and the helper was restored. The final idle unload succeeded. The filtered kernel log showed no matching errors during this build's tests.

First-frame timing starts at camera open. The post-sleep capture began after unlocking. Frame checks covered buffer delivery and size. The allocation failures, stuck interrupt and forced worker orderings in [the test suite](README.md) were simulated separately.
