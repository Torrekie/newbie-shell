#!/bin/sh
# Run from the repository root. On Linux, pass Darwin and the target CPU
# to cross-build the macOS archive with Zig's headers and libSystem stub.
set -eu

host_os=$(uname -s)
target_os=${1:-$host_os}
target_cpu=${2:-$(uname -m)}
case $target_cpu in
    amd64|x86_64) arch=amd64 ;;
    arm64|aarch64) arch=arm64 ;;
    *) echo "Unsupported CPU: $target_cpu" >&2; exit 1 ;;
esac
set -- -std=c99 -O2 -Wall -Wextra -Wpedantic
case $target_os in
    Linux)
        os=linux
        # The release builder is Alpine. A static musl binary works on
        # systems with either glibc or musl.
        set -- "$@" -static ;;
    FreeBSD)
        os=freebsd ;;
    Darwin)
        os=darwin
        if [ "$arch" = amd64 ]; then
            minimum=10.13
            cpu=x86_64
            macho_arch=x86_64
        else
            minimum=11.0
            cpu=aarch64
            macho_arch=arm64
        fi ;;
    *) echo "Unsupported OS: $target_os" >&2; exit 1 ;;
esac

stage=$(mktemp -d)
trap 'rm -rf "$stage"' 0
program=$stage/newbie-shell
if [ "$os" = darwin ] && [ "$host_os" = Linux ]; then
    zig_dir=$(dirname "$(readlink -f "$(command -v zig)")")
    zig cc -target "$cpu-macos.$minimum-none" "$@" -DNEWBIE_MACOS_AUDIO_ABI \
        -c newbie-shell.c -o "$stage/newbie-shell.o"
    # Zig 0.15.2 ships macOS 15.5 libc declarations and a TAPI stub.
    # Link explicitly so Intel and Apple Silicon both get an ad-hoc signature.
    ld64.lld-18 -arch "$macho_arch" -platform_version macos "$minimum" 15.5 \
        -adhoc_codesign -o "$program" "$stage/newbie-shell.o" "$zig_dir/lib/libc/darwin/libSystem.tbd"
    llvm-lipo-18 "$program" -verify_arch "$macho_arch"
    llvm-objdump-18 --macho --private-headers "$program" > "$stage/headers"
    awk -v minimum="$minimum" '
      $1 == "cmd" {cmd = $2}
      cmd == "LC_BUILD_VERSION" && $1 == "minos" && $2 == minimum {ok = 1}
      cmd == "LC_VERSION_MIN_MACOSX" && $1 == "version" && $2 == minimum {ok = 1}
      cmd == "LC_CODE_SIGNATURE" && $1 == "datasize" && $2 > 0 {signed_image = 1}
      END {if (!ok || !signed_image) {print "Unexpected deployment target or missing code signature."; exit 1}}
    ' "$stage/headers"
    if [ -n "${RELEASE_TAG:-}" ]; then
        # The Linux runner cannot execute this image. Inspect its version
        # literal; the native Linux and FreeBSD jobs also exercise --version.
        strings -a "$program" | grep -Fx "newbie-shell ${RELEASE_TAG#v}"
    fi
else
    if [ "$os" = darwin ]; then set -- "$@" "-mmacosx-version-min=$minimum"; fi
    cc "$@" newbie-shell.c -o "$program"
    if [ "$os" = darwin ]; then codesign --force --sign - "$program"; fi
    version=$("$program" --version)
    printf '%s (%s/%s)\n' "$version" "$os" "$arch"
    if [ -n "${RELEASE_TAG:-}" ] && [ "$version" != "newbie-shell ${RELEASE_TAG#v}" ]; then
        echo "Tag $RELEASE_TAG does not match the program version." >&2
        exit 1
    fi
fi
cp newbie-shell.6 LICENSE NOTICE.md "$stage/"
mkdir -p dist
COPYFILE_DISABLE=1 tar -czf "dist/newbie-shell-$os-$arch.tar.gz" \
    -C "$stage" newbie-shell newbie-shell.6 LICENSE NOTICE.md
