#!/bin/sh
# Run in the target OS, from the repository root.
set -eu

case $(uname -m) in
    amd64|x86_64) arch=amd64 ;;
    arm64|aarch64) arch=arm64 ;;
    *) echo "Unsupported CPU: $(uname -m)" >&2; exit 1 ;;
esac
set -- -std=c99 -O2 -Wall -Wextra -Wpedantic
case $(uname -s) in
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
            set -- "$@" -mmacosx-version-min=10.13
        else
            set -- "$@" -mmacosx-version-min=11.0
        fi ;;
    *) echo "Unsupported OS: $(uname -s)" >&2; exit 1 ;;
esac

stage=$(mktemp -d)
trap 'rm -rf "$stage"' 0
cc "$@" newbie-shell.c -o "$stage/newbie-shell"
if [ "$os" = darwin ]; then
    codesign --force --sign - "$stage/newbie-shell"
fi
version=$("$stage/newbie-shell" --version)
printf '%s (%s/%s)\n' "$version" "$os" "$arch"
if [ -n "${RELEASE_TAG:-}" ] && [ "$version" != "newbie-shell ${RELEASE_TAG#v}" ]; then
    echo "Tag $RELEASE_TAG does not match the program version." >&2
    exit 1
fi
cp newbie-shell.6 LICENSE NOTICE.md "$stage/"
mkdir -p dist
COPYFILE_DISABLE=1 tar -czf "dist/newbie-shell-$os-$arch.tar.gz" \
    -C "$stage" newbie-shell newbie-shell.6 LICENSE NOTICE.md
