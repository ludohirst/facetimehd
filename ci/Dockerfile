FROM docker.io/library/ubuntu:20.04@sha256:8feb4d8ca5354def3d8fce243717141ce31e2c428701f6682bd2fafe15388214 AS ubuntu20
RUN apt-get -o Acquire::Retries=3 update && \
    DEBIAN_FRONTEND=noninteractive apt-get -o Acquire::Retries=3 install -y --no-install-recommends \
        build-essential kmod libelf-dev linux-headers-5.4.0-26-generic linux-headers-5.4.0-216-generic
COPY Makefile *.c *.h ci/build.sh /src/
USER 65534:65534
RUN cd /src && ./build.sh /usr/src/linux-headers-5.4.0-26-generic /usr/src/linux-headers-5.4.0-216-generic

FROM docker.io/library/ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09 AS ubuntu24
RUN apt-get -o Acquire::Retries=3 update && \
    DEBIAN_FRONTEND=noninteractive apt-get -o Acquire::Retries=3 install -y --no-install-recommends \
        build-essential kmod libelf-dev linux-headers-6.8.0-31-generic
COPY Makefile *.c *.h ci/build.sh /src/
USER 65534:65534
RUN cd /src && ./build.sh /usr/src/linux-headers-6.8.0-31-generic

FROM docker.io/library/debian:13-slim@sha256:faa19aad47c2bab02ff384beff2e98af8a452d6a089015a639b502e123d48979 AS debian13
RUN apt-get -o Acquire::Retries=3 update && \
    DEBIAN_FRONTEND=noninteractive apt-get -o Acquire::Retries=3 install -y --no-install-recommends \
        build-essential kmod libelf-dev linux-headers-amd64
COPY Makefile *.c *.h ci/build.sh /src/
USER 65534:65534
RUN cd /src && ./build.sh /usr/src/linux-headers-6.12.*-amd64

FROM registry.fedoraproject.org/fedora:45@sha256:6c31b01881a9df4df772618565cce0d229b7093a120b4d16d6ad809d29a13553 AS fedora-headers
RUN set -eu; \
    for version in 7.2.11 7.3.11; do \
        rpm=kernel-devel-$version-300.fc45.x86_64.rpm; \
        curl -fsSL --retry 3 -o "$rpm" "https://kojipkgs.fedoraproject.org/packages/kernel/$version/300.fc45/data/signed/f577861e/x86_64/$rpm"; \
    done; \
    echo 'f3733a0e6fe2870b7d389d23b1772584f28e5594a46c042a14756c250dacdf7a  kernel-devel-7.2.11-300.fc45.x86_64.rpm' | sha256sum -c -; \
    echo '2f5b96f99cfe260a4c9473edacbc8b2110e6b914f00a7b55aaebbcd2a2b844fb  kernel-devel-7.3.11-300.fc45.x86_64.rpm' | sha256sum -c -; \
    dnf -y --setopt=install_weak_deps=False --setopt=localpkg_gpgcheck=True install kmod pahole ./kernel-devel-*.rpm

FROM fedora-headers AS fedora45
COPY Makefile *.c *.h ci/build.sh /src/
USER 65534:65534
RUN cd /src && MODULE_OUT=/tmp/stock ./build.sh /usr/src/kernels/7.2.11-300.fc45.x86_64 /usr/src/kernels/7.3.11-300.fc45.x86_64

FROM fedora-headers AS akmod-tools
RUN set -eu; \
    for headers in /kernel-devel-[0-9]*.rpm; do \
        kernel=${headers#/kernel-devel-}; version=${kernel%%-*}; \
        for package in kernel-core kernel-modules-core kernel-modules; do \
            curl -fsSL --retry 3 -o "$package-$kernel" \
                "https://kojipkgs.fedoraproject.org/packages/kernel/$version/300.fc45/data/signed/f577861e/x86_64/$package-$kernel"; \
        done; \
    done; \
    curl -fsSL --retry 3 -O "https://kojipkgs.fedoraproject.org/packages/kernel/$version/300.fc45/data/signed/f577861e/x86_64/kernel-devel-matched-$kernel"
# Stage signed kernels without running bootloader hooks in the container.
RUN dnf -y --setopt=install_weak_deps=False install akmods dracut rpm-build redhat-rpm-config && \
    dnf -y --disablerepo='*' --setopt=localpkg_gpgcheck=True --setopt=tsflags=noscripts,notriggers \
        install ./kernel-core-*.rpm ./kernel-modules-*.rpm ./kernel-devel-matched-*.rpm && \
    dnf clean all

FROM akmod-tools AS akmod-test
COPY Makefile LICENSE fthd_*.c fthd_*.h ci/facetimehd-pm-kmod.spec.in /src/
ARG SNAPSHOT=0.local
USER 65534:65534
WORKDIR /src
RUN --network=none set -eu; \
    export HOME=/tmp/builder; \
    mkdir -p "$HOME/rpmbuild/SPECS" "$HOME/rpmbuild/SOURCES"; \
    tar czf "$HOME/rpmbuild/SOURCES/facetimehd-pm.tar.gz" Makefile LICENSE fthd_*.c fthd_*.h; \
    spec="$HOME/rpmbuild/SPECS/facetimehd-pm-kmod.spec"; \
    sed "s/@SNAPSHOT@/$SNAPSHOT/" facetimehd-pm-kmod.spec.in > "$spec"; \
    rpmbuild -bb "$spec"
USER root
COPY --from=fedora45 /tmp/stock/ /usr/lib/modules/
COPY ci/test-akmod.sh /src/
RUN --network=none bash test-akmod.sh

FROM scratch AS akmod
COPY --from=akmod-test /out/ /
