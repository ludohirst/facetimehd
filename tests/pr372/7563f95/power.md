# Camera runtime power and package idle on MacBook10,1

On 2 January 2027, one 2017 MacBook reached **62.33% package C8 with the display on** and **70.16% package C10 with it off** when the camera and its PCIe port suspended. With the camera held awake, neither interval recorded any time in package C8, C9 or C10. The laptop stayed awake throughout.

[Five-second readings and counters](power.log) · [One-minute results](power.csv) · [Separate capture tests](hardware.md)

## Test conditions

- Intel Core m3-7Y32, Fedora 45, Linux `7.3.11-300.fc45.x86_64`, on battery. The internal display brightness setting was 23/90 and keyboard lighting was off.
- All four intervals used Jonathan Berman's [runtime-pm-on-378 at `7563f95`](https://github.com/jonathanmaxberman/facetimehd/commit/7563f956e8d0dc36ec40adf47060357b27ee7e13), built with a module version marker. The installed module was used only before and after the comparison.
- The test changed `power/control` on the FaceTime HD camera (`14e4:1570`, `03:00.0`). The parent port (`00:1d.1`) stayed on `auto`. The Wi-Fi and SSD policies were unchanged. No camera application opened the device.
- Each phase ran once, in order A to D, with 60 seconds to settle followed by 300 seconds of measurements. GNOME blanked the panel for C and D and woke it between them. The test checked panel state and sampled the battery, camera, port and latency report every five seconds.

## Results

| Phase | Screen | Camera policy | Camera and port | PC8 | PC9 | PC10 | Package | Laptop |
| --- | --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| A | On | `on` | D0 | 0% | 0% | 0% | 0.338 W | 3.157 W |
| B | On | `auto` | D3hot | 62.33% | 0% | 0% | 0.345 W | 3.127 W |
| C | Off | `on` | D0 | 0% | 0% | 0% | 0.181 W | 1.124 W |
| D | Off | `auto` | D3hot | 0.77% | 0.17% | 70.16% | 0.119 W | 1.037 W |

All 240 device samples matched the intended states. Runtime suspension counters for the camera and port each covered 100% of B and D and 0% of A and C. Package C10 accounted for 210.55 of 300.09 seconds in D and ranged from 54.62% to 79.23% across its five minutes.

The Intel power management controller's `package_cstate_show` counters give time in each package state. The test divided their changes by elapsed time. Package power comes from the change in the RAPL energy counter divided by elapsed time. Laptop power is the mean of 60 battery readings per phase, calculated from current and voltage. The CSV gives the reported minute averages. Phase differences use unrounded measurements.

## PCIe and display counters

| Phase | 61.44 µs samples | 3,145.728 µs samples | DC5 entries | DC6 entries |
| --- | ---: | ---: | ---: | ---: |
| A | 60 | 0 | 0 | 0 |
| B | 12 | 48 | 0 | 0 |
| C | 60 | 0 | 113 | 0 |
| D | 9 | 51 | 10,676 | 10,583 |

The `SOUTHPORT_C` latency tolerance report (LTR) read `0x883c883c` at 61.44 µs and `0x90039003` at 3,145.728 µs. The latter allows a longer response time. The [controller groups ports 9 and 10](https://github.com/tianocore/edk2-platforms/blob/de65831e5a68a2edb0a7af24507ebde383bd3040/Silicon/Intel/KabylakeSiliconPkg/Pch/Library/PeiDxeSmmPchPcieRpLib/PchPcieRpLib.c#L22-L49), used by Wi-Fi and the camera on this model. Those samples cannot identify which device issued an individual request or establish that latency alone limited package entry. Wi-Fi stayed runtime-active in all four phases.

The i915 `i915_dmc_info` counters record display power state entries. They bracket setup, settling and any blanking and wake transitions as well as the timed interval. They do not measure time spent in DC5 or DC6.

## Limits and restoration

With the screen off, automatic suspension reduced measured package power by 62 mW and laptop power by 87 mW in this run. With the screen lit, package power rose by 6 mW and laptop power fell by 29 mW. The fixed order and one interval per condition limit conclusions about battery savings. The five minutes within a phase are consecutive observations. This test did not measure normal-use battery life, streaming or system suspend.

The runner reported the known S2 PLL message during restoration. It verified the original module, camera binding, video node, power policies, display and brightness and removed the temporary build. No frames were captured to check streaming in this run. The log omits launch instructions and exact timestamps and retains the elapsed times and recovery record.
