#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 The PureDarwin Project
# build-rust.sh RUSTC LIBRARY-SOURCE OUT: the add-on's Rust half for the kernel, OUT/libagxstart.a.
# The kernel does not save floating-point registers for its own threads, so neither this code nor
# Rust's `core` may use them; the ready-made `core` does, which is why it is built here.
set -e
rustc=$1 library=$2 out=$3
here=$(cd "$(dirname "$0")" && pwd)
export RUSTC_BOOTSTRAP=1
mkdir -p "$out"
flags="--target $here/kernel-target.json -Zunstable-options -C panic=abort -C opt-level=2 -C debuginfo=0 -C embed-bitcode=no --out-dir $out -L $out"

"$rustc" $flags --edition 2024 --crate-name core --crate-type rlib --cfg no_fp_fmt_parse --cap-lints allow "$library/core/src/lib.rs"
echo '#![no_core] #![feature(no_core, compiler_builtins)] #![compiler_builtins]' > "$out/builtins.rs"
"$rustc" $flags --edition 2021 --crate-name compiler_builtins --crate-type rlib --cap-lints allow "$out/builtins.rs"
"$rustc" $flags --edition 2021 --crate-name agxstart --crate-type staticlib --extern "core=$out/libcore.rlib" \
    --extern "compiler_builtins=$out/libcompiler_builtins.rlib" "$here/lib.rs"
