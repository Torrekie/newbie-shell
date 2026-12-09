# Before you open a session · 运行前请阅读

## 简体中文

本程序会在终端窗口内显示突然变化、闪动和高对比度的重复图案，后段有可能令人强烈不适的图像。声音默认关闭，开启后可能听到连续短促的警铃。视觉变化会在静音或关闭颜色后继续，当前版本没有关闭全部闪动的选项。

**光敏性癫痫警示**

闪光和重复图案可能诱发光敏性癫痫发作。如果你曾因这类刺激发作，建议跳过动态体验，直接阅读静态手册。如果已经感到不适，请移开视线并停止观看。也请给身旁能看到屏幕的人选择避开的机会。

**怎样停止**

请用单独的终端标签页或窗口启动。想停下时，直接用终端应用的菜单或窗口按钮关闭这个标签页或窗口；如果应用询问是否结束其中的进程，选择结束。`exit`、Ctrl-C 和 Ctrl-D 在练习中各有作用，在一些画面里会让画面继续。用 SSH 或终端复用器运行时，也可以从另一会话向这个 `newbie-shell` 进程发送 SIGTERM。

<details>
<summary>具体会出现什么？（含画面细节）</summary>

有时刚读过的字会留在原处，日志会回放你亲手写过的文字。之后终端可能看起来像坏了：颜色分离、窗口尺寸短暂变化，或者光标、滚动和鼠标看起来偏离预期。后段会出现带血丝的眼睛，可能随指针移动而转向。这里描述的是程序在终端内生成的画面。文件练习在进程的内存中进行；系统信息命令可读取本机的真实信息。练习或录屏时请使用可以公开的示例文字。

</details>

## English

The terminal can show abrupt visual changes, flashes, repeated high-contrast patterns and, later, intensely disturbing imagery. Sound starts off. If enabled it can include short bursts of bells. The visual effects continue with sound or colour turned off. This version has no switch that removes all flashing.

**Photosensitivity.** Flashing light and repeated patterns can trigger seizures in people with photosensitive epilepsy. If these have triggered a seizure for you, consider reading the static manual and skipping the interactive session. If the display causes discomfort, look away and stop. Consider others who can see your screen.

**Stopping.** Start in a dedicated terminal tab or window. To stop at any point, close that tab or window through the terminal application's own controls. Confirm termination of its process if asked. Typing `exit`, Ctrl-C or Ctrl-D can advance the display. For an SSH or multiplexer session, another shell can send SIGTERM to the particular `newbie-shell` process.

<details>
<summary>What is on screen? (Includes visual details.)</summary>

Printed letters can linger in old positions. The journal plays back text you typed. Later the terminal can resemble a failed display, with separated colour channels, brief resize requests and changes in cursor, mouse and scroll behaviour. Images of bloodshot eyes can turn towards the pointer. The program draws these effects in the terminal. Practice files live in process memory. System information commands can report real host details. Use sample text that you would be comfortable sharing in a screenshot.

</details>

The installer asks for your choice before it downloads a build or writes an installation. The same choice applies to its one-session run mode. A binary launched directly opens at the shell prompt. The archive includes this notice and the manual for offline reading. The BSD-2-Clause license and its warranty disclaimer are in LICENSE.
