# Source this file from the root of the repository. All of these overrides are
# scoped to the calling shell. A pre-existing system Rust installation also works.
export MACOSX_DEPLOYMENT_TARGET=13.0
if [[ -x "$PWD/.tools/cargo/bin/rustc" ]]; then
    export CARGO_HOME="$PWD/.tools/cargo" RUSTUP_HOME="$PWD/.tools/rustup"
    export PATH="$CARGO_HOME/bin:$PATH"
fi
if [[ -d "$PWD/.tools/llvm/bin" ]];then
    export LLVM_MINGW="$PWD/.tools/llvm"
    export PATH="$LLVM_MINGW/bin:$PATH"
fi
if [[ -x "$PWD/.tools/nsis/bin/makensis" ]];then
    export NSISDIR="$PWD/.tools/nsis/share/nsis"
    export PATH="$PWD/.tools/nsis/bin:$PATH"
fi
if [[ -x "$PWD/.tools/nasm/bin/nasm" ]];then
    export PATH="$PWD/.tools/nasm/bin:$PATH"
fi
export OPENH264=${OPENH264:-"$PWD/.tools/openh264"}
export CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER=x86_64-w64-mingw32-clang
export CC_x86_64_pc_windows_gnullvm=x86_64-w64-mingw32-clang
export AR_x86_64_pc_windows_gnullvm=x86_64-w64-mingw32-ar
# Avoid embedding local project and registry paths in packaged Rust panics.
if [[ -z "${RUSTFLAGS:-}" && -z "${CARGO_ENCODED_RUSTFLAGS:-}" ]];then
    export CARGO_ENCODED_RUSTFLAGS="--remap-path-prefix=$PWD=/luma"$'\x1f'"--remap-path-prefix=${CARGO_HOME:-$HOME/.cargo}=/cargo"
fi
export OPUS_ROOT=${OPUS_ROOT:-"$PWD/.tools"}
export OPUS_INCLUDE="$OPUS_ROOT/opus-1.6.1/include"
