#!/bin/sh
# Bootstrap for Torrekie/newbie-shell. All prompts use the controlling terminal.
set -eu

repo=https://github.com/Torrekie/newbie-shell
locale_name=${LC_ALL:-${LC_MESSAGES:-${LANG:-C}}}
case ${NEWBIE_SHELL_LANG:-$locale_name} in
    zh|zh.*|zh_CN*|zh_SG*|zh_Hans*|zh-CN*|zh-SG*|zh-Hans*) lang=zh ;;
    *) lang=en ;;
esac
message() {
    if [ "$lang" = zh ]; then printf '%s\n' "$2"; else printf '%s\n' "$1"; fi
}
die() { message "$1" "$2" >&2; exit 1; }

usage() {
    printf '%s\n' 'Usage: sh install.sh [--install | --run] [--prefix /absolute/path] [--tag v1.2]'
    message 'With no mode, choose after reading the notice. Default install prefix: $HOME/.local.' \
            '省略模式时，阅读须知后可选择安装或仅运行一次。默认安装到 $HOME/.local。'
}
mode= prefix= tag=
while [ "$#" -gt 0 ]; do
    case $1 in
        --install|--run)
            [ -z "$mode" ] || die 'Choose one mode.' '请选择一种模式。'
            mode=${1#--} ;;
        --prefix)
            [ "$#" -ge 2 ] || { usage >&2; exit 2; }
            prefix=$2; shift
            case $prefix in /*) ;; *) die 'The prefix must be an absolute path.' '安装路径必须是绝对路径。';; esac ;;
        --tag)
            [ "$#" -ge 2 ] || { usage >&2; exit 2; }
            tag=$2; shift
            case $tag in *[!A-Za-z0-9._-]*|v|''|[!v]*) die 'Expected a release tag such as v1.2.' '请输入 v1.2 这样的发行标签。';; esac ;;
        --help|-h) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
    shift
done

# Receive consent from the operator even when sh is reading this file from a pipe.
if ! ( : <> /dev/tty ) 2>/dev/null; then
    die 'Open this installer in an interactive terminal to read and accept the notice.' \
        '请在交互式终端中打开安装器，阅读并确认使用须知。'
fi
exec 3<>/dev/tty
say() { message "$1" "$2" >&3; }
cancel() { say 'Cancelled.' '已取消。'; exit 1; }

notice() {
    printf 'newbie-shell  /  setup\n\n' >&3
    # A printer alignment sample. A second impression of the accent sits
    # one baseline down. The notice itself stays still in all terminals.
    printf '  tty   0123456789    café\n                         ´\n\n' >&3
    say 'Before you continue' '继续之前'
    say 'The exercises run in a virtual filesystem in memory.' '练习使用内存中的虚拟文件系统。'
    say 'The display may flicker or resize and capture the pointer. Later images can be intensely distressing.' \
        '画面可能闪烁、改变窗口大小，并接管窗口内的鼠标。后续图像可能令人强烈不适。'
    if [ "$lang" = en ]; then
        printf '%s\n' 'Flashes and repeating high-contrast patterns can trigger seizures in photosensitive viewers.' >&3
    fi
    say 'There is no setting that disables all visual effects.' '程序没有关闭所有视觉效果的设置。'
    say 'Sound starts off. If enabled, bells or short bursts of audio may play.' \
        '声音默认关闭。开启后可能出现终端铃声或短促的连续声音。'
    say 'Use a separate terminal window. Inside the program, exit, Ctrl-C and Ctrl-D can change the display.' \
        '请另开一个终端窗口使用。在程序里，exit、Ctrl-C 和 Ctrl-D 可能引起新的画面变化。'
    say 'Close that window to end the session. Unsaved work in the same window may be lost.' \
        '关闭这个窗口即可结束会话。同一窗口里的其他未保存工作也可能丢失。'
    if [ "$lang" = zh ]; then
        printf '\n%s\n%s\n%s\n' '【光敏性癫痫警示】' \
          '闪光和反复变化的高对比图案可能诱发光敏性癫痫发作。' \
          '若你对这类刺激敏感，请勿运行。观看时如感不适，请立即停止。' >&3
    fi
    printf '\n' >&3
    say 'Provided as is, without warranty. Read the full notice and the BSD 2-Clause license here.' \
        '本软件按现状提供，不附带担保。完整体验须知与 BSD 二条款许可证见下方。'
    if [ -n "$tag" ]; then docs=$repo/blob/$tag; else docs=$repo/releases/latest/download; fi
    printf '%s/NOTICE.md\n%s/LICENSE\n\n' "$docs" "$docs" >&3
    say 'Accepting continues this session. You retain your statutory rights.' \
        '同意表示你选择继续本次操作，你仍然享有法定权利。'
    say 'Type AGREE and press Return to accept this notice. Press Return alone to cancel.' \
        '接受以上使用须知及免责声明，请输入「同意」并按回车。直接回车即可取消。'
    printf '> ' >&3
    IFS= read -r answer <&3 || cancel
    case $answer in AGREE|同意) ;; *) cancel ;; esac
}

download() {
    if command -v curl >/dev/null 2>&1; then
        curl -q --proto '=https' --proto-redir '=https' -fsSL -o "$2" "$1"
    elif command -v wget >/dev/null 2>&1; then
        wget -q -O "$2" "$1"
    else
        fetch -q -o "$2" "$1"
    fi
}
digest() {
    case $sha_tool in
        sha256sum) computed=$(sha256sum < "$1") || return 1 ;;
        shasum) computed=$(shasum -a 256 < "$1") || return 1 ;;
        sha256) computed=$(sha256 -q < "$1") || return 1 ;;
    esac
    printf '%s\n' "${computed%% *}"
}
entry_hash() {
    LC_ALL=C awk -v file="$2" '$2 == file || $2 == "*" file { sum = $1; ++n }
        END { if (n != 1 || length(sum) != 64 || sum !~ /^[[:xdigit:]]+$/) exit 1; print tolower(sum) }' "$1"
}
cleanup() {
    if [ -n "$staged" ]; then rm -f "$staged"; fi
    if [ -n "$lock" ]; then rmdir "$lock" || :; fi
    if [ -n "$tmp" ]; then rm -rf "$tmp"; fi
}
destination() {
    case $1 in
        newbie-shell) printf '%s/bin/newbie-shell\n' "$prefix" ;;
        newbie-shell.6) printf '%s/share/man/man6/newbie-shell.6\n' "$prefix" ;;
        *) printf '%s/%s\n' "$license_dir" "$1" ;;
    esac
}
put_file() {
    file_src=$1; file_dst=$2; file_mode=$3
    staged=$(mktemp "${file_dst%/*}/.newbie-shell.XXXXXXXX") || exit 1
    cat "$file_src" > "$staged"
    chmod "$file_mode" "$staged"
    mv -f "$staged" "$file_dst"
    staged=
}

main() {
    notice
    if [ -z "$mode" ]; then
        say 'Choose 1 to install, 2 to run once, or Return to cancel.' \
            '输入 1 安装，输入 2 仅运行一次；直接回车取消。'
        printf '> ' >&3
        IFS= read -r answer <&3 || cancel
        case $answer in 1) mode=install ;; 2) mode=run ;; *) cancel ;; esac
    fi
    if [ "$mode" = install ] && [ -z "$prefix" ]; then
        case ${HOME:-} in /*) prefix=$HOME/.local ;; *) die 'Set an absolute --prefix.' '请使用 --prefix 指定绝对路径。';; esac
    fi
    case $(uname -s) in Darwin) os=darwin ;; Linux) os=linux ;; FreeBSD) os=freebsd ;;
        *) die 'No prebuilt release for this operating system.' '这个系统暂无预构建版本。';; esac
    case $(uname -m) in amd64|x86_64) arch=amd64 ;; arm64|aarch64) arch=arm64 ;;
        *) die 'No prebuilt release for this CPU.' '这个处理器暂无预构建版本。';; esac
    if ! command -v curl >/dev/null 2>&1 && ! command -v wget >/dev/null 2>&1 &&
       ! command -v fetch >/dev/null 2>&1; then
        die 'A release download requires curl, wget or fetch.' '下载发行包需要 curl、wget 或 fetch。'
    fi
    for sha_tool in sha256sum shasum sha256; do
        if command -v "$sha_tool" >/dev/null 2>&1; then break; fi
    done
    command -v "$sha_tool" >/dev/null 2>&1 || die 'A SHA-256 utility is required.' '需要 SHA-256 校验工具。'

    staged= lock= tmp=
    trap cleanup 0
    trap 'exit 129' HUP; trap 'exit 130' INT; trap 'exit 143' TERM
    temp_root=${TMPDIR:-/tmp}
    case $temp_root in /*) ;; *) die 'TMPDIR must be absolute.' 'TMPDIR 必须为绝对路径。';; esac
    tmp=$(mktemp -d "$temp_root/newbie-shell.XXXXXXXX")
    asset=newbie-shell-$os-$arch.tar.gz
    if [ -n "$tag" ]; then base=$repo/releases/download/$tag; else base=$repo/releases/latest/download; fi
    say "Downloading $asset" "正在下载 $asset"
    download "$base/SHA256SUMS" "$tmp/sums" && download "$base/$asset" "$tmp/package" ||
        die 'Release download failed.' '发行包下载失败。'
    expected=$(entry_hash "$tmp/sums" "$asset") ||
        die 'Missing or invalid checksum for this package.' '这个发行包缺少有效的校验值。'
    [ "$(digest "$tmp/package")" = "$expected" ] || die 'SHA-256 mismatch.' 'SHA-256 校验失败。'
    # Only stream the named members to regular files that we create.
    for name in newbie-shell newbie-shell.6 LICENSE NOTICE.md; do
        tar -xzOf "$tmp/package" "$name" > "$tmp/$name" && [ -s "$tmp/$name" ] ||
            die "Missing or empty package member: $name" "发行包成员缺失或为空：$name"
    done
    chmod 755 "$tmp/newbie-shell"
    if [ "$mode" = run ]; then
        "$tmp/newbie-shell" <&3 >&3 2>&3 3>&-
        return
    fi

    license_dir=$prefix/share/licenses/newbie-shell
    mkdir -p "$prefix/bin" "$prefix/share/man/man6" "$license_dir"
    mkdir "$license_dir/.installing" 2>/dev/null ||
        die "Cannot acquire the installation lock in $license_dir." "无法取得安装锁：$license_dir。"
    lock=$license_dir/.installing
    receipt=$license_dir/.installed-sha256
    marker='# newbie-shell installation receipt v1'
    if [ -L "$receipt" ] || { [ -e "$receipt" ] &&
        { [ ! -f "$receipt" ] || [ "$(sed -n '1p' "$receipt")" != "$marker" ]; }; }; then
        die "Unrecognized receipt: $receipt" "已有不属于本安装器的文件：$receipt"
    fi
    printf '%s\n' "$marker" > "$tmp/receipt"
    for name in newbie-shell newbie-shell.6 LICENSE NOTICE.md; do
        dest=$(destination "$name")
        hash=$(digest "$tmp/$name")
        printf '%s  %s\n' "$hash" "$name" >> "$tmp/receipt"
        if [ -L "$dest" ] || { [ -e "$dest" ] && [ ! -f "$dest" ]; }; then
            die "Cannot replace $dest" "无法替换 $dest"
        fi
        if [ -f "$dest" ]; then
            before=$(digest "$dest")
            if [ "$before" != "$hash" ] && { [ ! -f "$receipt" ] ||
                [ "$(entry_hash "$receipt" "$name")" != "$before" ]; }; then
                die "An existing or edited file occupies $dest. Choose a different --prefix." \
                    "目标处有其他文件或本地修改：$dest。请另选 --prefix。"
            fi
        fi
    done
    for name in newbie-shell.6 LICENSE NOTICE.md newbie-shell; do
        dest=$(destination "$name")
        if [ "$name" = newbie-shell ]; then perm=755; else perm=644; fi
        put_file "$tmp/$name" "$dest" "$perm"
    done
    put_file "$tmp/receipt" "$receipt" 644
    say "Installed. Start it in a separate terminal window with:" '已安装。在单独的终端窗口里运行：'
    printf "  '" >&3
    printf '%s' "$prefix/bin/newbie-shell" | sed "s/'/'\\\\''/g" >&3
    printf "'\n" >&3
}

# Parse the complete script before reading from a pipe or starting a download.
main "$@"
