#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

[[ $PWD == /src && -d /tmp/builder/rpmbuild/RPMS/x86_64 ]]
mkdir /out
cd /tmp/builder/rpmbuild/RPMS/x86_64
cp akmod-facetimehd-pm-*.rpm facetimehd-pm-[0-9]*.rpm /out/
cd /out
sha256sum *.rpm > SHA256SUMS

# The direct builds stand in for a previously installed camera module.
kernels=()
for original in /usr/lib/modules/*/extra/facetimehd/facetimehd.ko; do
    kernel=${original#/usr/lib/modules/}
    kernel=${kernel%%/*}
    kernels+=("$kernel")
    depmod -a "$kernel"
    [[ $(modinfo -k "$kernel" -F filename facetimehd) == */extra/facetimehd/facetimehd.ko ]]
    sha256sum "$original" >> /tmp/originals
done
[[ ${#kernels[@]} == 2 ]]

kmodgenca -a
dnf -y --disablerepo='*' install ./*.rpm
version=$(rpm -q --qf '%{VERSION}-%{RELEASE}' akmod-facetimehd-pm)
test -f /usr/src/akmods/facetimehd-pm-kmod.latest
for kernel in "${kernels[@]}"; do
    kmod=kmod-facetimehd-pm-$kernel
    if ! akmods --force --kernels "$kernel" --akmod facetimehd-pm || ! rpm -q "$kmod"; then
        cat /var/cache/akmods/facetimehd-pm/*.log >&2
        exit 1
    fi
    module=$(modinfo -k "$kernel" -F filename facetimehd)
    [[ $module == */extra/facetimehd-pm/facetimehd.ko* ]]
    [[ $(rpm -qf --qf '%{NAME}' "$module") == "$kmod" ]]
    [[ $(modinfo -F version "$module") == "$version" ]]
    [[ $(modinfo -F vermagic "$module") == "$kernel "* ]]
    [[ -n $(modinfo -F signer "$module") ]]
    modinfo -F alias "$module" | grep -Fx 'pci:v000014E4d00001570sv*sd*bc*sc*i*'
    modinfo -F firmware "$module" | grep -Fx 'facetimehd/firmware.bin'
    echo "Verified signed akmod build for $kernel ($version)"
done

dnf -y --disablerepo='*' remove --no-autoremove akmod-facetimehd-pm facetimehd-pm
[[ ! -L /usr/src/akmods/facetimehd-pm-kmod.latest && ! -e /usr/lib/depmod.d/facetimehd-pm.conf ]]
sha256sum -c /tmp/originals
for kernel in "${kernels[@]}"; do
    [[ ! -d /usr/lib/modules/$kernel/extra/facetimehd-pm ]]
    [[ $(modinfo -k "$kernel" -F filename facetimehd) == */extra/facetimehd/facetimehd.ko ]]
    echo "Verified rollback for $kernel"
done
sha256sum -c SHA256SUMS
