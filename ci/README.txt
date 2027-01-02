Regression tests

Run from the root of the checkout with Python 3.9+ and GCC.

    python3 tests/run.py

The runner compiles selected functions and headers from this checkout in a
temporary directory. It needs no camera, firmware, kernel headers or root
access. The tests simulate kernel services and camera hardware. They check
specific event orderings without exercising real kernel scheduling or S3.

mapping.c checks descriptor size, mapping reuse and partial allocation
failures. video.c checks frame delivery and stream teardown. A failed start
stops the camera. The test verifies that another attempt on the same handle
fails, then closes the handle, reopens the camera and captures frames.
The driver decides when to restart the ISP. Hardware startup is simulated.

power.c checks ring ownership, firmware faults, interrupts, PM references
and disconnect using models of Linux 5.4, 6.8 and 7.3. System sleep tests
keep files open across suspend and check deferred startup on the original
handles, rejected queues and recovery from failures. If driver functions
move, check the source ranges in tests/run.py. CI runs these tests before
building the modules and experimental RPMs.

Kernel builds

Run from the root of the checkout on x86_64 with Podman or Docker.

    podman build --target ubuntu20 -f ci/Dockerfile . &&
    podman build --target ubuntu24 -f ci/Dockerfile . &&
    podman build --target debian13 -f ci/Dockerfile . &&
    podman build --target fedora45 -f ci/Dockerfile .

Ubuntu 20.04 covers Linux 5.4 before and after the pm_runtime_resume_and_get
backport. Ubuntu 24.04 covers 6.8, Debian 13 tracks 6.12 LTS and Fedora 45
covers 7.2 and 7.3.

To test local kernel headers with make, gcc and modinfo installed, run
ci/build.sh for the running kernel or pass one or more kernel build directories.

    ci/build.sh /usr/src/kernels/7.3.11-300.fc45.x86_64

Each build starts in a temporary directory and checks the module name, kernel
release, PCI ID and firmware declaration. Nothing is installed or loaded.

Experimental Fedora 45 akmod

Download facetimehd-pm-fedora45-x86_64 from a successful runtime-pm-dev,
runtime-pm-ci or runtime-pm-sleep push and unpack it in an empty directory.
See series.txt for the driver revisions or build from a clean checkout.

    podman build --target akmod -f ci/Dockerfile \
        --build-arg "SNAPSHOT=$(git log -1 --format=%ct.git%h --abbrev=12)" \
        --output type=local,dest=rpms .

The container builds and signs modules for both test kernels, checks which
copy is selected and removes the test packages. Only the two unsigned RPMs
and their checksums are exported. The MacBook builds its own kernel modules
using its existing akmods signing setup.

Use a Fedora 45 x86_64 MacBook with a working camera and matching kernel
headers. Keep the original driver, firmware and macbook12-camera-config
installed. Record the original module path before installing anything.

    rpm -q "kernel-devel-$(uname -r)"
    modinfo -n facetimehd

From the directory containing SHA256SUMS and the two RPMs, run

    sha256sum -c SHA256SUMS &&
    sudo dnf install ./akmod-facetimehd-pm-*.rpm ./facetimehd-pm-*.rpm

Wait for the background build to finish, then check the current kernel.

    sudo akmods --force --akmod facetimehd-pm --kernels "$(uname -r)"
    rpm -q "kmod-facetimehd-pm-$(uname -r)"
    modinfo -n facetimehd

Only reboot if the build succeeded and the path contains extra/facetimehd-pm/.
After reboot these versions should match. Check that the camera captures video.

    cat /sys/module/facetimehd/version
    rpm -q --qf '%{VERSION}-%{RELEASE}\n' akmod-facetimehd-pm

The RPMs leave power/control and the existing suspend helper alone.
The helper unloads an idle camera before S3, so a normal lid test still
exercises the workaround.

To roll back, close camera apps and remove the test packages. DNF should
also remove their per-kernel kmods. Check the transaction before accepting.

    sudo dnf remove --no-autoremove akmod-facetimehd-pm facetimehd-pm
    modinfo -n facetimehd

Check the original path is back for this kernel, then reboot.
