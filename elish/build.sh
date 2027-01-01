#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root/kernel"
export ARCH=arm64
args=(O=out CC=clang LD=ld.lld AR=llvm-ar NM=llvm-nm OBJCOPY=llvm-objcopy
      OBJDUMP=llvm-objdump STRIP=llvm-strip READELF=llvm-readelf
      HOSTCC=clang HOSTCXX=clang++ CLANG_TRIPLE=aarch64-linux-gnu-
      CROSS_COMPILE=aarch64-linux-gnu- CROSS_COMPILE_ARM32=arm-linux-gnueabi-)
build() {
    make -j"$(nproc)" "${args[@]}" "$@"
}

for panel in arch/arm64/boot/dts/vendor/qcom/dsi-panel-k81-{35-02-0b,42-02-0a}-video.dtsi; do
    grep -F 'physical-width-dimension = <1474>' "$panel"
    grep -F 'physical-height-dimension = <2359>' "$panel"
done

build elish_defconfig
scripts/config --file out/.config --set-str LOCALVERSION "-Starry_Kernel"
if [[ "${MEMCOMP:-false}" == true ]]; then
    scripts/config --file out/.config -d ZRAM -d ZSWAP -e ZSMALLOC -e MEMCOMP
    scripts/config --file out/.config -e CRYPTO_LZ4KD --set-str MEMCOMP_DEFAULT_COMPRESSOR lz4kd
    gcc -O2 -fno-strict-aliasing -fsanitize=address -no-pie -Icrypto/lz4kd \
        ../elish/check-lz4kd.c crypto/lz4kd/lz4kd_{encode,decode}.c -o out/check-lz4kd
    out/check-lz4kd
fi
build olddefconfig
grep -x 'CONFIG_LOCALVERSION="-Starry_Kernel"' out/.config

for opt in MACH_XIAOMI_ELISH TOUCHSCREEN_NT36523_HOSTDL_SPI MILLET KSU MODULES MODVERSIONS LRU_GEN LRU_GEN_ENABLED; do
    grep -x "CONFIG_$opt=y" out/.config || { echo "Missing CONFIG_$opt"; exit 1; }
done
if [[ "${MEMCOMP:-false}" == true ]]; then
    grep -x CONFIG_MEMCOMP=y out/.config
    grep -x CONFIG_CRYPTO_LZ4KD=y out/.config
    grep -x 'CONFIG_MEMCOMP_DEFAULT_COMPRESSOR="lz4kd"' out/.config
    grep -x CONFIG_CRYPTO_ZSTD=y out/.config
    grep -x "# CONFIG_ZRAM is not set" out/.config
else
    grep -x CONFIG_ZRAM=y out/.config
fi

# KernelSU uses the generated SELinux headers when its objects are built.
build security/selinux/
build Image dtbo.img modules
test -s out/Module.symvers
embedded_config=$(mktemp)
trap 'rm -f "$embedded_config"' EXIT
bash scripts/extract-ikconfig out/arch/arm64/boot/Image > "$embedded_config"
cmp out/.config "$embedded_config"
grep -w kernelsu_init out/System.map
grep -w lru_gen_add_mm out/System.map
if [[ "${MEMCOMP:-false}" == true ]]; then
    grep -w lz4kd_mod_init out/System.map
    grep -w memcomp_init out/System.map
fi
grep -F Starry_Kernel out/include/config/kernel.release

artifacts="$root/artifacts"
mkdir -p "$artifacts"
cp out/arch/arm64/boot/{Image,dtbo.img} out/Module.symvers "$artifacts/"
cp out/.config "$artifacts/kernel.config"
dts=out/arch/arm64/boot/dts/vendor/qcom
cat "$dts"/kona{,-v2,-v2.1}.dtb > "$artifacts/dtb"
case $(od -An -tx1 -j 56 -N 4 "$artifacts/Image" | tr -d ' \n') in
    41524d64) ;;
    *) echo 'Invalid arm64 Image magic' >&2; exit 1 ;;
esac

cd "$artifacts"
cp "$root/elish/sources.txt" sources.txt
printf 'Starry %s\n' "${GITHUB_SHA:-$(git -C "$root" rev-parse HEAD)}" >> sources.txt
sha256sum Image dtb dtbo.img Module.symvers kernel.config sources.txt > SHA256SUMS
