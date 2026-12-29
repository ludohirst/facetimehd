#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if (( $# == 0 )); then
    set -- "/lib/modules/$(uname -r)/build"
fi

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

for headers in "$@"; do
    headers=$(realpath -e "$headers")
    release=$(sed -n 's/^#define UTS_RELEASE "\(.*\)"$/\1/p' "$headers/include/generated/utsrelease.h")
    if [[ -z $release || ! -s $headers/Module.symvers ]]; then
        echo "Incomplete kernel build tree at $headers" >&2
        exit 1
    fi

    echo "Building facetimehd for $release"
    build=$(mktemp -d "$work/build.XXXXXXXX")
    cp Makefile *.c *.h "$build/"
    make -C "$build" -j"$(nproc)" KDIR="$headers" KCFLAGS=-Werror

    module=$build/facetimehd.ko
    vermagic=$(modinfo -F vermagic "$module")
    [[ ${vermagic%% *} == "$release" ]]
    [[ $(modinfo -F name "$module") == facetimehd ]]
    modinfo -F alias "$module" | grep -Fx 'pci:v000014E4d00001570sv*sd*bc*sc*i*'
    modinfo -F firmware "$module" | grep -Fx 'facetimehd/firmware.bin'
    if [[ -n ${MODULE_OUT:-} ]]; then
        install -Dm0644 "$module" "$MODULE_OUT/$release/extra/facetimehd/facetimehd.ko"
    fi
    echo "Verified facetimehd.ko for $release"
done
