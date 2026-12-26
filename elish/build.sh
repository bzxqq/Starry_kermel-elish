#!/usr/bin/env bash
set -euo pipefail
root=$PWD
cd kernel
git init -q
git apply "$root/elish/mglru.patch"
export ARCH=arm64
args=(O=out CC=clang LD=ld.lld AR=llvm-ar NM=llvm-nm OBJCOPY=llvm-objcopy
      OBJDUMP=llvm-objdump STRIP=llvm-strip READELF=llvm-readelf
      HOSTCC=clang HOSTCXX=clang++ CLANG_TRIPLE=aarch64-linux-gnu-
      CROSS_COMPILE=aarch64-linux-gnu- CROSS_COMPILE_ARM32=arm-linux-gnueabi-)
build() {
    make -j"$(nproc)" "${args[@]}" "$@"
}
mkdir out
# Restore the elish MIUI boot and display settings from the A17 device build.
for panel in arch/arm64/boot/dts/vendor/qcom/dsi-panel-k81-{35-02-0b,42-02-0a}-video.dtsi; do
    sed -i -E '/mdss-pan-physical-width-dimension/s/<14[78]>/<1474>/;
               /mdss-pan-physical-height-dimension/s/<236>/<2359>/' "$panel"
    grep -q 'physical-width-dimension = <1474>' "$panel"
    grep -q 'physical-height-dimension = <2359>' "$panel"
done
build elish_defconfig
scripts/config --file out/.config --set-str STATIC_USERMODEHELPER_PATH /system/bin/micd \
    -e PERF_CRITICAL_RT_TASK -e SF_BINDER -e OVERLAY_FS -e MIGT -e MIGT_ENERGY_MODEL \
    -e MIHW -e PACKAGE_RUNTIME_INFO -e BINDER_OPT -e KPERFEVENTS -e MILLET \
    -e PERF_HUMANTASK -e XIAOMI_MIUI -d MI_MEMORY_SYSFS -e TASK_DELAY_ACCT \
    -e MIUI_ZRAM_MEMORY_TRACKING -e PERF_HELPER -e BOOTUP_RECLAIM -e MI_RECLAIM \
    -e RTMM -d REKERNEL -d REKERNEL_NETWORK
scripts/config --file out/.config -d CFI_CLANG -d LTO_CLANG -e LTO_NONE \
    -d SHADOW_CALL_STACK -e MODULES -e MODVERSIONS -e KALLSYMS -e KALLSYMS_ALL \
    -e SWAP -e ZRAM -e MEMCG -e LRU_GEN -e LRU_GEN_ENABLED -e IKCONFIG -e IKCONFIG_PROC
build olddefconfig
for opt in MACH_XIAOMI_ELISH TOUCHSCREEN_NT36523_HOSTDL_SPI MILLET MODULES MODVERSIONS ZRAM LRU_GEN LRU_GEN_ENABLED; do
    grep -x "CONFIG_$opt=y" out/.config || { echo "Missing $opt"; exit 1; }
done
build -k mm/{vmscan,swap,memcontrol,workingset,pagewalk,memory,compaction,mlock,swapfile,rmap,shmem,page_alloc}.o kernel/{fork,exit,sched/core}.o fs/{exec,fuse/dev}.o
build Image dtbo.img modules
test -s out/Module.symvers
git clone --depth=1 --branch v3.3.2-elish-4.19.325 https://github.com/justistab3-bot/elish-ksu-v331-lkm.git "$root/ksu"
test "$(git -C "$root/ksu" rev-parse HEAD)" = "$KSU_REV"
build M="$root/ksu/ksu_kernel" modules
module="$root/ksu/ksu_kernel/kernelsu.ko"
test "$(modinfo -F vermagic "$module" | cut -d' ' -f1)" = "$(cat out/include/config/kernel.release)"
mkdir "$root/artifacts"
cp "$module" out/arch/arm64/boot/{Image,dtbo.img} out/Module.symvers "$root/artifacts/"
cp out/.config "$root/artifacts/kernel.config"
cd out/arch/arm64/boot/dts/vendor/qcom
cat kona.dtb kona-v2.dtb kona-v2.1.dtb > "$root/artifacts/dtb"
cd "$root/ksu/ksuinit_419"
rustup target add aarch64-unknown-linux-musl
export CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_LINKER=aarch64-linux-gnu-gcc
export RUSTFLAGS="-C target-feature=+crt-static -C link-self-contained=yes"
cargo build --release --target aarch64-unknown-linux-musl --bin ksuinit
cp target/aarch64-unknown-linux-musl/release/ksuinit "$root/artifacts/"
cd "$root/artifacts"
printf 'APTKernel %s\nKernelSU %s\nStarry %s\n' "$APT_REV" "$KSU_REV" "$GITHUB_SHA" > sources.txt
sha256sum * > SHA256SUMS

