# newbie-shell

![一台终端显示 pwd 和 /workshop，桌边的连孔纸还没撕下来。](media/first-command.png)

第一次打开终端，只看到一个等着输入的光标。可以从三个字母开始：敲下 `pwd`，按回车。终端会告诉你，你在 `/workshop`。

newbie-shell 是一本可以动手操作的 Unix 入门手册。带 `#` 的行讲解当前步骤，缩进的一行给出可以照打的命令。你可以照着学，也可以在某一页多待一会儿，把同一份文件读两遍。备忘里那个带重音的 **é** 是个很好的书签。

## 打开工作台

先开一个单独的终端标签页。[运行前的显示与声音说明](NOTICE.md)也可以单独阅读。把下面这一行粘贴进去，再按回车。

```sh
curl -fsSL https://raw.githubusercontent.com/Torrekie/newbie-shell/main/install.sh | sh
```

在只装了基础工具的 FreeBSD 上，同一条命令可以写成：

```sh
fetch -qo - https://raw.githubusercontent.com/Torrekie/newbie-shell/main/install.sh | sh
```

脚本会先显示使用告知，等你明确同意后，再让你选择安装或只运行这一次。按回车留空即可取消。安装使用自己的用户目录，无需管理员密码。默认安装后，在终端输入：

```sh
~/.local/bin/newbie-shell
```

想直接选择「只运行这一次」，可以使用下面这行。同样会先出现确认。

```sh
curl -fsSL https://raw.githubusercontent.com/Torrekie/newbie-shell/main/install.sh | sh -s -- --run
```

## 拿一份草稿来练手

在 newbie-shell 里逐行输入下面三条命令，每输入一条就按一次回车。第一条进入备忘目录，第二条为你制作一份可写副本，最后一条比较原件和副本。

```sh
cd /workshop/notes
cp index.txt draft.txt
cmp index.txt draft.txt
```

如果 `cmp` 后面直接出现下一个提示符，说明两个文件的字节完全相同。接下来用 `nano draft.txt` 写上自己的字。按 **Ctrl-O**、**回车** 保存，再按 **Ctrl-X** 回到命令行。用 `head -n 2 draft.txt` 看一眼，还记得原来的第一行是什么吗？

练习文件保存在这次会话的内存里。下次打开，书还是要在 08:40 归还。

| 在工作台里输入 | 可以做什么 |
| --- | --- |
| `hint` | 重看当前一步，包括该输入的命令。 |
| `help grep` | 看一个命令的用途、写法和例子。 |
| `man` | 按目录翻阅整本手册。按小写 `q` 返回。 |
| `guide off` / `guide on` | 暂停或恢复逐步讲解。 |
| `sound status` | 查看声音设置。新会话默认静音。 |

## 平台与语言

预构建覆盖 Linux、FreeBSD 和 macOS 的 amd64 与 arm64。Linux 版静态链接 musl，FreeBSD 版在 13.5 上构建。两个 macOS 包由 Linux runner 交叉编译，部署目标为 Intel 10.13 和 Apple Silicon 11.0。终端需要能显示 UTF-8。[下载发行包、校验和与离线告知](https://github.com/Torrekie/newbie-shell/releases/latest)

教学文字跟随语言环境。用 `NEWBIE_SHELL_LANG=en` 或 `NEWBIE_SHELL_LANG=zh` 可以指定英文或简体中文，`NO_COLOR=1` 可以关闭教学配色。若要自己构建，在仓库目录运行：

```sh
cc -std=c99 -O2 newbie-shell.c -o newbie-shell
./newbie-shell
```

静态英文手册可以在系统终端用 `man ./newbie-shell.6` 阅读。代码采用 BSD-2-Clause 许可。[英文手册](newbie-shell.6) · [许可证](LICENSE)

## In English

A hands-on Unix primer in a small working directory. Find out where you are, copy a file, make an edit and read it back with your own commands. The installer above offers a one-session run or a user-local install after you read the notice. In the program, type `hint` for the next step or `man` to browse the lessons. For the English edition, start with `NEWBIE_SHELL_LANG=en ~/.local/bin/newbie-shell`. [Before running](NOTICE.md#english)
