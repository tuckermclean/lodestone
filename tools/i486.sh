#!/bin/sh
# The Stele builder's target uses GCC's static unwinder for musl.
set -eu
cd "$(dirname "$0")/.."
export CC_i486_monolith_linux_musl=i486-linux-musl-gcc
export AR_i486_monolith_linux_musl=i486-linux-musl-ar
shim=$(mktemp -d)
trap 'rm -rf "$shim"' EXIT
lib=$("$CC_i486_monolith_linux_musl" -print-file-name=libgcc_eh.a)
test -f "$lib"
ln -s "$lib" "$shim/libunwind.a"
export RUSTFLAGS="-L $shim"
cargo build --locked --release --examples --target targets/i486-monolith-linux-musl.json \
    -Zbuild-std=std,panic_abort -Zjson-target-spec "$@"
