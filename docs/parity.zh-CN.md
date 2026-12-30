# Temper 与 Anvil、Forge 的功能对照

参考版本为 [Anvil 2056ac3](https://github.com/beamiter/anvil/tree/2056ac300707654e739f7621e070084e0527a42c) 和 [Forge ed9ca47](https://github.com/beamiter/forge/tree/ed9ca47c0c19d3f7c9ea5288aa12f9bf5049e2df)。Temper 采用 C++20、GTK 4 和 VTE。下表按用户操作列出实现范围，尚未达到完整功能对等。

| 功能 | 状态 | 当前行为与限制 |
| --- | --- | --- |
| 交互终端和标签 | 已支持 | 真实 PTY、标签重命名、置顶、标记、私密标题、中英文筛选、侧栏与顶栏切换。执行期间曾开启私密的记录不进入 Temper 历史或报告，取消私密后此限制仍保留。 |
| 窗格与布局 | 已支持 | 横向与纵向嵌套分屏、方向导航、循环焦点、交换、均分、缩放、调整大小、拆到新标签、关闭前检查前台进程。 |
| 四种视图 | 部分支持 | Shell 连续显示，Unified 提供命令导航，Block 和 Chat 显示历史卡片。默认使用 Unified。命令边界依赖 Shell 集成，建议用 Bash 验收。 |
| 命令记录与审阅 | 部分支持 | 可按失败、慢命令（至少一秒）和窗格内书签前后跳转，复制、回填、比较两次输出和导出选中记录。保留末尾换行。最后一行与提示符同行时，需能识别未变化的提示符。快速连续执行、窗口缩放、全屏程序或滚屏裁剪可能使快照缺失或不完整。Block、Chat 卡片和可定位的 Unified 命令行支持右键菜单。可按行筛选卡片输出、跨卡片标题拖选多条记录，或用 Shift+↑↓ 扩选。Enter 回填单条命令，长按时拦截重复按键。若切换窗口导致松键事件丢失，返回时可能需要松开再按一次。因无法证明历史命令完全匹配原始输入，Ctrl+Enter 暂不直接重跑。审阅中可匹配同目录同命令的上一次运行，或跨筛选固定比较基准。Block 和 Chat 支持用 Delete 或右键菜单删除高亮卡片，整批撤销最近一次删除或清除。非私密窗格可记住最多 64 条勾选，导出选中或整个窗格的保留记录，单个文件上限 8 MiB。选中记录可分页预览和保存脱敏报告、仅命令与退出码或完整原文。原文预览禁用报告复制，直接导出仍写入原文。单条输出仍用原生按字选区。书签优先保留，仍受窗格容量限制。 |
| 查找与命令面板 | 部分支持 | 普通或正则查找、中英文动作、按目录和时间筛选历史、快速提取网址与文件位置。历史优先列出当前窗格命令，后台读取最多一万条磁盘记录，每页 120 个匹配。Preview 逐个高亮同一行内的重复匹配，冻结文本以 1 MiB 和 4096 个字段为上限。可复制命中行、全部命中行或前后各两行的上下文，批量复制上限为 500 行和 64 KiB。遇到不完整的命中行、不安全字符或超限时取消复制。暂不能从预览直接跳回命令卡片。 |
| 工作流和笔记本 | 部分支持 | TOML 和 YAML 工作流先填参再插入，原终端不可用时保留表单。可从文件树或命令面板打开 `.jtnb.md`（忽略后缀大小写），支持反引号和波浪号两种代码块围栏。在文件所在目录逐段运行和停止 Shell 单元，分别显示标准输出和错误输出。可整本顺序运行、遇错停止或继续、手动停止。 |
| 文件与 Git | 部分支持 | 目录浏览、源文件预览、查找和行列跳转、图片预览。页脚显示当前目录的 Git 分支及工作区变更，历史命令卡片尚无分支记录。文件树跟随 Shell 目录，缺少独立路径栏和前进后退、右键文件管理、批量操作及跨主机文件传输。 |
| 配置和外观 | 部分支持 | TOML 热重载、配置备份、可定制快捷键、顶栏侧栏独立缩放、终端配色和 12 个壁纸场景，支持悬停和方向键预览。只应用 Temper 识别的字段，未逐项兼容上游配置。 |
| 多窗口恢复 | 部分支持 | 用 Temper 自己的快照恢复布局、目录和焦点，重新启动 Shell。私密标签与外部命令跳过保存。可从命令面板预览和导入 Anvil 的 JSON 快照与 Forge 的 tab 记录，保留分屏、焦点、模式、私密与置顶设置。单次最多导入 32 个标签，每标签最多 16 个窗格，合并后最多 64 个窗格。不会执行原快照中的命令。 |
| 托管命令行 | 部分支持 | 通过本地 tmux 分离、筛选和接回 Temper 创建的会话。侧栏 CLI sessions 与 `--jterm-*` 参数只查询本机 Temper 会话。可在新标签中打开和恢复已安装的 Codex CLI 或 agy。 |
| SSH | 部分支持 | 可选 OpenSSH 主机别名或填写用户、主机和端口。可用 GIO SFTP 只读浏览目录和预览最多 256 KiB 的 UTF-8 文本。可用 `connect_remote_1` 至 `connect_remote_9` 直接连接前九个本地配置。可选 OpenSSH 连接复用，主连接空闲保留 120 秒。开启重连后，仅在确认主套接字消失且 SSH 返回 255 时按 2、4、8 秒间隔使用 BatchMode 重试，无法恢复远端已退出的进程。测试使用模拟客户端。 |
| AI 和 Agent Workspace | 部分支持 | 支持 OpenAI、Anthropic 和 Ollama 对话，审阅后可插入单行命令。对话可手动保存、搜索、归档、恢复和删除。本地任务可逐项审阅、批准、排队、停止和验证，按工作目录保存列表。Block Shell Agent 可审阅和批准单条命令，使用当前目录下的独立 Shell，不继承交互会话状态，不自动上传输出。收到 Eva 交接后可新建本地草稿并在原连接有效时报告状态。未实现跨连接任务恢复。 |
| Eva 角色 | 部分支持 | 本地 ASCII 角色、跟随鼠标、任务状态和十段表演。共享角色支持基础和扩展 v1 握手、位置与输入状态、召回、皮肤、动效及窗口撤回。模拟协调器验证了实际 GTK 画面。真实桌面的跨应用角色交接仍待验证。 |
| [Shared Eva 工作区](shared-eva.zh-CN.md) | 部分支持 | 单次或连续问答、对话来源、同项目会话移交、选区草稿、按范围读取历史、移交历史分页、项目材料审阅和单次发送、项目与任务及全局记忆管理、记忆类型和置信度、依赖计划、计划控制权移交和断线恢复、命令状态监看、目标提醒、提案收件箱和模型设置。真实 jcompaniond 离线测试覆盖两个宿主间的会话移动、撤销、分块发送、记忆共享、计划交接和恢复码。项目材料按项目和任务保存在本机，尚未与其他应用的材料库同步。仍缺计划修复、已归档报告的访问恢复等功能。 |
| Vim9 IDE | 部分支持 | `--ide` 和 `Ctrl+Alt+I` 在 VTE 中启动 Vim。GTK 工具栏支持快速打开、项目搜索、netrw 侧栏、保存、分屏、缓冲区和 quickfix 导航，可手动启动异步构建并跳转到报错位置。Vim 9 的普通缓冲区可通过私有套接字同步给 GTK/Pango，原生绘制文本、光标和语法颜色。支持字符、行和矩形选区，折叠行、水平滚动及嵌套分屏。弹窗及不支持的窗口选项会使整个编辑区交还 VTE。工具栏尚未集成 SimpleGit 差异导航与分块暂存、定义与引用查找、悬停文档、格式化和符号重命名。 |
| JWM 远程桌面 | 部分支持 | 通过 `jwm-remote session` 调用独立查看器，支持 X11 和 Wayland、选择来源、帧率和分辨率、显式请求键鼠控制。X11 可选嵌入式查看器和受控剪贴板，Wayland 可在主机允许时申请和释放控制。测试使用本地模拟程序，未连接真实桌面。 |
| JWM 手机配对 | 部分支持 | [上游手机协议 v1](https://github.com/beamiter/forge/blob/ed9ca47c0c19d3f7c9ea5288aa12f9bf5049e2df/vendor/terminal_remote/wire.rs) 只识别五个应用。Temper 提供独立的 v1 适配器和 [JWM 补丁](../integration/jwm/)。一次只共享一个窗格。默认只有当前画面，可单独授权输入、共享不超过 48 行回滚或本次连接的新卡片输出。已用打过补丁的真实 JWM 代理验证本机只读画面、48 行历史和帧缓存。未向上游提交补丁，未用实体手机验证。 |
| 终端多媒体 | 部分支持 | 本地 Shell 可用 SIXEL（VTE 缺少支持时由 C++ 解码）、Kitty 直接传输 PNG、RGB、RGBA 和 OSC 1337 内联图片、GIF、MP4、WebM。内联文件解码后最多 4 MiB，视频静音预览最长 120 秒。Kitty 支持分块、zlib、能力查询、裁剪、偏移、同图多位置和选择性删除。历史导出保留占位文字。尚不支持 Kitty 共享内存、外部文件、图层与动画控制和视频音轨。显式外部命令、SSH、IDE 和安全模式直接使用 VTE。 |

## 验收步骤

1. 在仓库根目录执行 `make -j4`、`xvfb-run -a make check`、`make check-gui`。后两步需要 Xvfb 和 xauth，窗口测试另需 xdotool。执行 `python3 tests/eva_host.py` 运行独立的共享伙伴窗口测试。用 `python3 tests/phone_host.py` 和 `python3 tests/shell_agent_host.py` 验证手机授权和本机模拟的 Agent 交互。测试覆盖范围见 [tests](../tests/)。
2. 用 `build/temper --mode block --no-restore` 启动，逐条执行 `echo before`、`echo after`、`false`。每次等提示符返回再继续。按 `Ctrl+Shift+X` 检查失败定位，再按 `Ctrl+Shift+G`，仅勾选前两条并比较。导出 JSON 后检查两条记录的顺序及内容。
3. 按 `Ctrl+Shift+E` 和 `Ctrl+Shift+D` 创建三个窗格，用 `Ctrl+Shift+Z` 放大并恢复。关闭窗口后执行 `build/temper --list-windows --ids`，用返回的编号替换 `build/temper --inspect-window ID --json --layouts` 中的 `ID`，核对布局。
4. 安装 tmux 后执行 `build/temper --manage --title demo bash`。在新窗口里执行 `export TEST_VALUE=42`，按 `Ctrl+]` 分离。回到原终端执行 `build/temper --jterm-reattach --pick --filter demo`，选择该会话。执行 `echo "$TEST_VALUE"` 应显示 `42`，最后执行 `exit` 结束测试会话。

另可在安装了 x11-utils 的 Debian 环境运行右键菜单的窗口测试。测试先用键盘选中第二条，再右键回填第一条，确认执行前还可在提示符中编辑。另有一组测试检查长按 Delete 批量移除、一次撤销、右键定位、提示符编辑和标签快捷键改绑。私密测试覆盖两种取消私密的时机、历史与导出，以及命令面板打开期间原 Shell 退出。测试使用独立的 Xvfb 显示器和临时用户目录。

```sh
xvfb-run -a python3 tests/live/private_history.py build/temper
for mode in block chat unified; do
    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/menu.py build/temper "$mode" || exit 1
done
for mode in block chat; do
    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/card_edit.py build/temper "$mode" || exit 1
done
```

用样例命令 `echo API_KEY=example` 验收导出。在审阅中勾选该条记录，点击 **Preview export…**，确认默认预览遮盖样例值，**Commands** 省略输出，**Original** 能看到原文。脱敏仅按常见模式识别，分享前仍需核对。命令历史默认只记录元数据，手动导出的文件可以包含完整的已保留输出。
