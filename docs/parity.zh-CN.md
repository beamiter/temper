# Temper 与 Anvil、Forge 的功能对照

参考版本为 [Anvil 2056ac3](https://github.com/beamiter/anvil/tree/2056ac300707654e739f7621e070084e0527a42c) 和 [Forge ed9ca47](https://github.com/beamiter/forge/tree/ed9ca47c0c19d3f7c9ea5288aa12f9bf5049e2df)。Temper 采用 C++20、GTK 4 和 VTE。下表按用户操作列出实现范围，尚未达到完整功能对等。

| 功能 | 状态 | 当前行为与限制 |
| --- | --- | --- |
| 交互终端和标签 | 已支持 | 真实 PTY、标签重命名、置顶、标记、私密标题、中英文筛选、侧栏与顶栏切换。 |
| 窗格与布局 | 已支持 | 横向与纵向嵌套分屏、方向导航、缩放、调整大小、拆到新标签、关闭前检查前台进程。 |
| 四种视图 | 部分支持 | Shell 连续显示，Unified 提供命令导航，Block 和 Chat 显示历史卡片。默认使用 Unified。命令边界依赖 Shell 集成，建议用 Bash 验收。 |
| 命令记录与审阅 | 部分支持 | 可查找失败命令、复制、回填、比较两次输出和导出选中记录。快速连续执行、全屏程序或滚屏裁剪可能使快照缺失或不完整。跨区域拖选和书签尚未对齐。 |
| 查找与命令面板 | 已支持 | 普通或正则查找、中英文动作、按目录和时间筛选历史、快速提取网址与文件位置。匹配计数和提取范围受快照大小限制。 |
| 工作流和笔记本 | 部分支持 | TOML 和 YAML 工作流先填参再插入。可逐段运行和停止 `.jtnb.md` 中的 Shell 单元，分别显示标准输出和错误输出。尚无整本顺序运行。 |
| 文件与 Git | 已支持 | 目录浏览、源文件预览、查找和行列跳转、图片预览、Git 分支及工作区变更标记。 |
| 配置和外观 | 部分支持 | TOML 热重载、配置备份、可定制快捷键、终端配色和 12 个壁纸场景。只应用 Temper 识别的字段，未逐项兼容上游配置。 |
| 多窗口恢复 | 部分支持 | 用 Temper 自己的快照恢复布局、目录和焦点，重新启动 Shell。私密标签与外部命令跳过保存。无法直接导入 Anvil 或 Forge 的窗口快照。 |
| 托管命令行 | 部分支持 | 通过本地 tmux 分离、筛选和接回 Temper 创建的会话。相同名称的 `--jterm-*` 参数只查询本机 Temper 会话。 |
| SSH | 部分支持 | 可选 OpenSSH 主机别名或填写用户、主机和端口。尚无应用级连接复用管理和自动重连。 |
| AI 和 Agent Workspace | 部分支持 | 支持 OpenAI、Anthropic 和 Ollama 对话，审阅后可插入单行命令。对话保存在当前对话窗口内。本地任务草稿可逐项审阅、批准、排队、停止和验证。跨会话归档、共享任务编排和完整 Shell Agent 尚未对齐。 |
| Eva | 部分支持 | 本地 ASCII 角色、跟随鼠标、任务状态和十段表演。尚未接入 Shared Eva 协调器、共享记忆和项目计划移交。 |
| 原生 Vim9 IDE | 待实现 | `--ide` 和 `Ctrl+Alt+I` 在终端中启动 Vim。GTK 原生编辑缓冲区、项目构建和诊断面板仍待实现。 |
| JWM 和终端多媒体 | 待实现 | 尚未接入 JWM 手机配对、远程桌面控制和上游终端多媒体渲染管线。 |

## 验收步骤

1. 在仓库根目录执行 `make -j4`、`xvfb-run -a make check`、`make check-gui`。后两步需要 Xvfb 和 xauth，窗口测试另需 xdotool。测试覆盖范围见 [tests](../tests/)。
2. 用 `build/temper --mode block --no-restore` 启动，逐条执行 `echo before`、`echo after`、`false`。每次等提示符返回再继续。按 `Ctrl+Shift+X` 检查失败定位，再按 `Ctrl+Shift+G`，仅勾选前两条并比较。导出 JSON 后检查两条记录的顺序及内容。
3. 按 `Ctrl+Shift+E` 和 `Ctrl+Shift+D` 创建三个窗格，用 `Ctrl+Shift+Z` 放大并恢复。关闭窗口后执行 `build/temper --list-windows --ids`，用返回的编号替换 `build/temper --inspect-window ID --json --layouts` 中的 `ID`，核对布局。
4. 安装 tmux 后执行 `build/temper --manage --title demo bash`。在新窗口里执行 `export TEST_VALUE=42`，按 `Ctrl+]` 分离。回到原终端执行 `build/temper --jterm-reattach --pick --filter demo`，选择该会话。执行 `echo "$TEST_VALUE"` 应显示 `42`，最后执行 `exit` 结束测试会话。

验收导出时请只用无敏感内容的样例。命令历史默认只记录元数据，手动导出的文件可以包含完整的已保留输出。
