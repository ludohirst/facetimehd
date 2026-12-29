Run from the root of the checkout on x86_64 with Podman or Docker.

    podman build --target ubuntu20 -f ci/Dockerfile . &&
    podman build --target ubuntu24 -f ci/Dockerfile . &&
    podman build --target fedora45 -f ci/Dockerfile .

Ubuntu 20.04 covers Linux 5.4 before and after the pm_runtime_resume_and_get
backport. Ubuntu 24.04 covers 6.8 and Fedora 45 covers 7.2 and 7.3.

To test local kernel headers with make, gcc and modinfo installed, run
ci/build.sh for the running kernel or pass one or more kernel build directories.

    ci/build.sh /usr/src/kernels/7.3.11-300.fc45.x86_64

Each build starts in a temporary directory and checks the module name, kernel
release, PCI ID and firmware declaration. Nothing is installed or loaded.
