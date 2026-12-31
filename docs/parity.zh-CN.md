# Temper 与 Anvil、Forge 的功能对照

参考版本为 [Anvil 2056ac3](https://github.com/beamiter/anvil/tree/2056ac300707654e739f7621e070084e0527a42c) 和 [Forge ed9ca47](https://github.com/beamiter/forge/tree/ed9ca47c0c19d3f7c9ea5288aa12f9bf5049e2df)。Temper 采用 C++20、GTK 4 和 VTE。下表按用户操作列出实现范围，尚未达到完整功能对等。

| 功能 | 状态 | 当前行为与限制 |
| --- | --- | --- |
| 交互终端和标签 | 已支持 | 真实 PTY、双击顶栏或侧栏标签改名、置顶、标记、私密标题、中英文筛选、侧栏与顶栏切换。执行期间曾开启私密的记录不进入 Temper 历史或报告，取消私密后此限制仍保留。 |
| 窗格与布局 | 已支持 | 横向与纵向嵌套分屏、方向导航、循环焦点、交换、均分、缩放、调整大小、拆到新标签、关闭前检查前台进程。 |
| 四种视图 | 部分支持 | 本地空闲提示符的 Ctrl+Shift+V 和 Shift+Insert 最多读取 1 MiB UTF-8 文本，等候最多 3 秒。拒绝嵌入控制序列，关闭括号粘贴时只插入首行并丢弃等待的回车。同一提示符按顺序处理最多 8 次未决读取，最多 512 步、4 MiB 已就绪的待发内容。可排队输入无修饰或仅 Shift 的可打印 ASCII，末尾只等一次普通回车。失焦、超时、异常、截断及回车后继续编辑会取消余下的输入，不撤销已插入部分。输入法组合、导航和一般控制键不排队。Shell 连续显示，Unified 提供命令导航，Block 和 Chat 显示历史卡片，空闲提示符可用 PageUp 或 PageDown 逐页阅读，保留输入和选区。默认使用 Unified。命令边界依赖 Shell 集成，建议用 Bash 验收。 |
| 命令记录与审阅 | 部分支持 | 可按失败、慢命令（至少一秒）和窗格内书签前后跳转，复制、回填、比较两次输出和导出选中记录。保留末尾换行。最后一行与提示符同行时，需能识别未变化的提示符。快速连续执行、窗口缩放、全屏程序或滚屏裁剪可能使快照缺失或不完整。Block、Chat 卡片和可定位的 Unified 命令行支持右键菜单。可按行筛选卡片输出、从标题或输出正文跨卡拖选整条记录，或用 Shift+↑↓ 扩选。Enter 回填单条命令，长按时拦截重复按键。若切换窗口导致松键事件丢失，返回时可能需要松开再按一次。因无法证明历史命令完全匹配原始输入，Ctrl+Enter 暂不直接重跑。审阅中可匹配同目录同命令的上一次运行，或跨筛选固定比较基准。Block 和 Chat 支持用 Delete 或右键菜单删除高亮卡片，整批撤销最近一次删除或清除。非私密窗格可记住最多 64 条勾选，导出选中或整个窗格的保留记录，单个文件上限 8 MiB。选中记录可分页预览和保存脱敏报告、仅命令与退出码或完整原文。原文预览禁用报告复制，直接导出仍写入原文。单条输出仍用原生按字选区。书签优先保留，仍受窗格容量限制。 |
| 查找与命令面板 | 部分支持 | 普通或正则查找、中英文动作、按目录和时间筛选历史、快速提取网址与文件位置。普通本地查询依次显示操作、工作流和历史，支持 `>`、`:` 和 `@` 限定范围。历史优先列出当前窗格命令，后台读取最多一万条磁盘记录，每页 120 个匹配。Preview 逐个高亮同一行内的重复匹配，冻结文本以 1 MiB 和 4096 个字段为上限。可复制命中行、全部命中行或前后各两行的上下文，批量复制上限为 500 行和 64 KiB。遇到不完整的命中行、不安全字符或超限时取消复制。可按命令或输出筛选、每块只看首处、最近优先、切换书签及跳转。卡片输出仅在原文与可见位置一致时标记。VTE 列数改变前的记录只保留预览，不复用旧行号。清屏后也要重新核对。Ctrl+Shift+G 仍以记录为单位审阅，逐行匹配在 Ctrl+Shift+F 的 Preview 中。 |
| 工作流和笔记本 | 部分支持 | 命令面板直接列出 TOML 和 YAML 工作流。无参数时仅回填命令，有参数时预览保留缺值占位符，填全后才能插入，原终端不可用时保留表单。可从文件树或命令面板打开 `.jtnb.md`（忽略后缀大小写），支持反引号和波浪号两种代码块围栏。在文件所在目录逐段运行和停止 Shell 单元，分别追加标准输出和错误输出，跨读取边界保留 UTF-8 字符。可整本顺序运行、遇错停止或继续、手动停止。 |
| 本地源码摘录 | 部分支持 | 源码预览正文和 **Excerpts** 菜单支持复制链接、代码或 Markdown，跨文件收集最多 8 段，逐项核对、合并、重新定位、清除失效项。每个终端窗格保留独立合集，私密切换时清空。按 `b` 查看已提交代码的行来源，按 `d` 比较 HEAD 与磁盘文件。Codex 专用预览只提供读取、查找、定位和复制，未接入摘录合集。 |
| 文件预览 | 部分支持 | 支持行号、语法高亮、折行、行列跳转和最多 4096 个匹配。Alt+O 列出最多 160 个标题、符号和配置段，复杂声明可能遗漏。重载失败时标注旧快照。PNG 和 JPEG 支持透明网格、双击、拖动及 25% 到 400% 的固定倍率。多页文档支持首末页、逐页、直接输入页码和重载旧页。 |
| 表格和记录 | 部分支持 | CSV、TSV、TAB、PSV、XLSX、XLSM、XLTX、XLTM、ODS 支持按列组和行翻页。支持日志、字幕、JSONL、NDJSON、JSON、GeoJSON 和 IPYNB 输入。查找仅覆盖当前文字页。GeoJSON 只显示结构化文字。 |
| PDF、Office 和 EPUB | 部分支持 | PDF 借助 poppler-utils 查看单页图像，无表单与文字查找。DOCX、DOCM、DOTX、DOTM、ODT 显示正文，PPTX、PPTM、POTX、POTM、PPSX、PPSM、ODP 和 EPUB 按页提取文字。单个 XML 部件最多 8 MiB，合计最多 32 MiB，不还原图文版式。旧版 DOC、XLS、PPT 暂无正文预览。 |
| Markdown 阅读 | 部分支持 | 复用同一源码快照，支持标题、大纲、列表、静态任务、表格、引用、行内格式与代码复制。最多解析 512 块，余文按纯文本显示。单表最多 24 列、128 个数据行，整篇共 1024 格。超过限制的表格按原文显示。最多为 32 个不超过 64,000 字节的已知语言代码块着色。不执行 HTML 或 MDX。 |
| 文件与 Git | 部分支持 | 地址栏、上级目录菜单、目录历史、过滤与隐藏文件。可右键新建、重命名、复制、移动、移入回收站，支持多选和从桌面拖入复制。复制路径按显示顺序逐行输出。本地空闲 Bash、Zsh、Fish 可插入带引号的路径。批量粘贴跳过重名项，剪切只移除已成功移动的项。页脚显示分支与变更，非私密本地 Block 和 Chat 卡片保留异步读到的分支名。Git 窗口按路径筛选暂存、未暂存及未跟踪文件，可逐块查看差异，确认后按块或整文件暂存和取消暂存。新增与删除限整文件，工作树保持不变。可从 HEAD 搜索提交，按仓库内文件筛选、预览相对首个父提交的补丁并逐行追溯。历史搜索最多检查 2048 个提交，溯源限首父链 128 版。Vim 中可将本地分支或标签的内容与磁盘文件比较。冲突需要在外部解决。 |
| 配置和外观 | 部分支持 | TOML 热重载、配置备份、可定制快捷键、顶栏侧栏独立缩放、终端配色和 12 个壁纸场景，支持悬停和方向键预览。Block 和 Chat 可切换紧凑卡片。支持逐项覆盖终端前景、背景、光标和光标下文字颜色。只应用 Temper 识别的字段，未逐项兼容上游配置。 |
| 多窗口恢复 | 部分支持 | 用 Temper 自己的快照恢复布局、目录和焦点，重新启动 Shell。通过 Saved windows 检查分屏缩略图、复制编号、选择起始标签。恢复前和新进程取得独占锁后均重新核对已检查的快照。私密标签与外部命令跳过保存。复制当前或后台标签时保留私密状态和自定义标题，使用所选窗格的模式与本地目录新开 Shell。可从命令面板预览和导入 Anvil 的 JSON 快照与 Forge 的 tab 记录，保留分屏、焦点、模式、私密与置顶设置。单次最多导入 32 个标签，每标签最多 16 个窗格，合并后最多 64 个窗格。不会执行原快照中的命令。 |
| Codex 会话文件 | 部分支持 | 从本机 Codex app-server 按项目读取索引中的会话。按文件或消息筛选，固定引用、跳回原文、确认后预览本地文件。可查看最近变更，逐文件标记、筛选未阅、连续审阅、复制 Markdown 清单。仅在当前会话内记忆标记。尚无实时跟随、跨会话审阅缓存、逐文件批注和超大对话分段读取。 |
| 托管命令行 | 部分支持 | 通过本地 tmux 分离、筛选和接回 Temper 创建的会话。侧栏 CLI sessions 与 `--jterm-*` 参数只查询本机 Temper 会话。可在新标签中打开和恢复已安装的 Codex CLI 或 agy。 |
| SSH | 部分支持 | 可选 OpenSSH 主机别名或填写用户、主机和端口。GIO SFTP 可浏览目录，预览最多 256 KiB 的 UTF-8 文本，确认后上传或下载单个不超过 16 MiB 的普通文件。暂不支持目录传输、续传和主机间中转。可用 `connect_remote_1` 至 `connect_remote_9` 直接连接前九个本地配置。可选 OpenSSH 连接复用，主连接空闲保留 120 秒。开启重连后，仅在确认主套接字消失且 SSH 返回 255 时按 2、4、8 秒间隔使用 BatchMode 重试，无法恢复远端已退出的进程。已用本机 OpenSSH 验证连接复用和 SFTP 往返。 |
| AI 和 Agent Workspace | 部分支持 | 支持 OpenAI、Anthropic 和 Ollama 对话，审阅后可插入单行命令。对话可手动保存、搜索、归档、恢复和删除。本地任务可逐项审阅、批准、排队、停止和验证，按工作目录保存列表。可单独重跑验证，逐项确认 Git 任务快照，隐藏或恢复已结束任务。可按目录手动保存任务结果，重启后从 **History** 只读核对当前差异。不会恢复执行权限，未保存的结果和任务上下文随队列关闭而丢弃。可将已显示的差异和最近一次验证日志加入各自的上下文草稿，编辑后手动复制到同一连接下的 Eva 项目材料页。Block Shell Agent 可审阅和批准单条命令，使用当前目录下的独立 Shell，不继承交互会话状态，不自动上传输出。收到 Eva 交接后可新建本地草稿并在原连接有效时报告状态。任务可在独立 Git 工作树中执行，按起始提交审阅改动，并核对验证前后的快照。可从同一仓库找回最多 48 个保留的工作树。未实现跨连接恢复执行、跨任务应用已审阅修复或同步验证记录。 |
| Eva 角色 | 部分支持 | 本地 ASCII 角色、跟随鼠标、任务状态和十段表演。共享角色支持基础和扩展 v1 握手、位置与输入状态、召回、皮肤、动效及窗口撤回。模拟协调器验证了实际 GTK 画面。真实桌面的跨应用角色交接仍待验证。 |
| Workspace 历史搜索 | 部分支持 | 通过已运行的同用户 v2 服务按正文、状态、项目、提供方、会话和归档范围查找。每页 30 条，最多保留 240 条。可继续查空页后的内容，查看索引覆盖情况，核对会话、事件、版本、来源、消息序号及截断状态后读回正文，取消请求或清空正文。仅查已索引的材料，不恢复源会话，尚未支持把摘录写入上游会话上下文。 |
| Workspace 任务材料 | 部分支持 | 通过已运行的本地 v2 服务查看 Anvil 和 Forge 已关联的任务。独立窗口可列出最多 64 个保存的项目，按名称、目标或仓库搜索，载入前重新读取所选版本。按仓库、任务或运行编号筛选，复查原始来源，保留截断标记。支持单独查看以及从 Shared Eva 提问。尚无上游写入、任务接管和自动同步。 |
| [Shared Eva 工作区](shared-eva.zh-CN.md) | 部分支持 | 单次或连续问答、对话来源、同项目会话移交、选区草稿、按范围读取历史、移交历史分页、项目材料审阅和单次发送、项目与任务及全局记忆管理、记忆类型和置信度、依赖计划、节点草稿准备和批准、收件箱提案绑定到就绪节点、已保存目标校验结果、失败修复提案、计划控制权移交和断线恢复、计划退役、报告封存和分页校验、报告访问权恢复与释放、命令状态监看、目标提醒、提案收件箱和模型设置。真实 jcompaniond 离线测试覆盖两个宿主间的会话移动、撤销、分块发送、记忆共享、计划交接、恢复码、普通退役、节点草稿交接和收件箱提案绑定。本地草稿与上游只读材料分开。可按 Mission 读取已保存的 Workspace 任务材料，在准备和单次发送前核对来源。未接入上游 Workspace 的任务持久化与断线恢复。本地命令成功无法单独解锁后续节点。 |
| Vim9 IDE | 部分支持 | `--ide` 和 `Ctrl+Alt+I` 在 VTE 中启动 Vim。普通模式支持缓存项目文件名索引、按文件名和行列快速打开、查找关联文件、查找内置命令、查看快捷键与冲突、用 `$关键词` 搜索提交、`]main` 对比引用、`+文本` 搜索改动文件、`[git` 查看和跳转差异块、筛选 quickfix 与位置列表、查找缓冲区和窗口、最近文件与修改位置、按 tags 查询文档和项目符号、查找待办项、按正则及路径过滤搜索项目、netrw 侧栏、保存、分屏、关闭缓冲区、跳转历史和 quickfix 导航，可手动启动异步构建、跳转到报错位置和导入诊断。符号来自本地 tags，`[` 可检查本文件的 quickfix、位置列表、符号、测试符号和 Git 差异块。Ctrl+Enter 可预览当前缓冲区的目标行。关联文件和测试符号依赖命名规则。尚未实现上游检查器中的全部操作、调试器和测试工作台。Vim 9 的普通缓冲区可通过私有套接字同步给 GTK/Pango，原生绘制文本、光标和语法颜色。支持字符、行和矩形选区，折叠行、水平滚动及嵌套分屏。分屏内可同时绘制简单浮窗和补全菜单，支持前缀过滤、翻页、当前选中行和滚动条。最多检查 512 个候选、256 个匹配项。浮层合计最多 2048 个显示单元、128 段。使用每行的基本高亮，未逐段还原插件的文本属性。带边框、遮罩或滚动条的浮窗、无法唯一确定当前页的补全列表、超限或不支持的窗口选项会暂时将整个编辑区交还 VTE。工具栏提供 Git 差异与暂存和 Code 菜单，可用 Vim tags 或已有的 LSP 插件命令跳转定义。悬停、引用、格式化和重命名依赖插件，未内置语言服务器。 |
| JWM 远程桌面 | 部分支持 | 通过 `jwm-remote session` 调用独立查看器，支持 X11 和 Wayland、选择来源、帧率和分辨率、显式请求键鼠控制。X11 可选嵌入式查看器和受控剪贴板，Wayland 可在主机允许时申请和释放控制。测试使用本地模拟程序，未连接真实桌面。 |
| JWM 手机配对 | 部分支持 | [上游手机协议 v1](https://github.com/beamiter/forge/blob/ed9ca47c0c19d3f7c9ea5288aa12f9bf5049e2df/vendor/terminal_remote/wire.rs) 只识别五个应用。Temper 提供独立的 v1 适配器和 [JWM 补丁](../integration/jwm/)。一次只共享一个窗格。默认只有当前画面，可单独授权输入、共享不超过 48 行回滚或本次连接的新卡片输出。已用打过补丁的真实 JWM 代理验证本机只读画面、48 行历史和帧缓存。未向上游提交补丁，未用实体手机验证。 |
| 终端多媒体 | 部分支持 | 本地 Shell 可用 SIXEL（VTE 缺少支持时由 C++ 解码）、Kitty 直接传输 PNG、RGB、RGBA 和 OSC 1337 内联图片、GIF、MP4、WebM。内联文件解码后最多 4 MiB，视频静音预览最长 120 秒。Kitty 支持分块、zlib、能力查询、裁剪、偏移、同图多位置和选择性删除。直接传输并显示（`a=T`）支持非零 `i` 和可选 `p` 的成功或错误回执，分块按首块编号应答，支持 `q=1` 和 `q=2`。回执要求同一独立前台进程组使用非规范输入且关闭回显，输入积压时跳过。显式尺寸按终端总列数和行数检查，最多 256 列、24 行。靠近右边缘放置仍可能被视口裁剪。历史导出保留占位文字。尚不支持 Kitty 共享内存、外部文件、图层与动画控制和视频音轨。显式外部命令、SSH、IDE 和安全模式直接使用 VTE。 |

## 验收步骤

1. 在仓库根目录执行 `make -j4`、`xvfb-run -a make check`、`make check-gui`。后两步需要 Xvfb 和 xauth，窗口测试另需 xdotool。执行 `python3 tests/eva_host.py` 运行独立的共享伙伴窗口测试。用 `python3 tests/phone_host.py` 和 `python3 tests/shell_agent_host.py` 验证手机授权和本机模拟的 Agent 交互。测试覆盖范围见 [tests](../tests/)。
2. 用 `build/temper --mode block --no-restore` 启动，逐条执行 `echo before`、`echo after`、`false`。每次等提示符返回再继续。按 `Ctrl+Shift+X` 检查失败定位，再按 `Ctrl+Shift+G`，仅勾选前两条并比较。导出 JSON 后检查两条记录的顺序及内容。
3. 按 `Ctrl+Shift+E` 和 `Ctrl+Shift+D` 创建三个窗格，用 `Ctrl+Shift+Z` 放大并恢复。关闭窗口后执行 `build/temper --list-windows --ids`，用返回的编号替换 `build/temper --inspect-window ID --json --layouts` 中的 `ID`，核对布局。
4. 安装 tmux 后执行 `build/temper --manage --title demo bash`。在新窗口里执行 `export TEST_VALUE=42`，按 `Ctrl+]` 分离。回到原终端执行 `build/temper --jterm-reattach --pick --filter demo`，选择该会话。执行 `echo "$TEST_VALUE"` 应显示 `42`，最后执行 `exit` 结束测试会话。
5. 在临时目录里打开 **Files**，用 Ctrl+L 输入路径，用 Ctrl+Shift+N 新建目录。复制文件到该目录，再次粘贴时应提示重名。拖入文件后先取消再确认，检查源文件仍在。安全模式下应看不到写入菜单。已安装 Git 和 `python3-tk` 时，可用 `xvfb-run -a python3 tests/live/files.py build/temper` 检查快捷键是否会把文件树输入发给后台 Shell。
6. 在同时存在暂存和未暂存修改的仓库里打开 **Git changes**，按文件名筛选，检查两个版本。用 F7 和 Shift+F7 切换分块，选中一块确认暂存，用 `git diff --cached` 核对，然后在 Staged 中取消暂存。切换分支后按 F5 重新扫描。单个文件每侧最多读取 1 MiB，二进制、符号链接和未解决的冲突不显示双侧文本差异。
7. 在有 tags 文件的项目中执行 `build/temper --ide 源文件路径`，把光标放到符号上，用 **Code → Go to definition** 验证跳转。插件命令未安装时，对应菜单应不可用。按 Ctrl+Shift+P 输入 `:2:1`，核对行列后再次打开并输入 `>search`。搜索仅报告磁盘文件的内容。确认命中行列，按 F8 在 quickfix 中跳转，用 `:colder` 回到此前的列表。Ctrl+Shift+B 只打开构建窗口，在该窗口内按 F5 才运行显示的命令。
8. 用 **Browse files via SFTP** 连接测试主机，在空目录上传文件并下载到另一个空目录。用 `cmp` 核对文件内容，再次传输同名文件应被拒绝。操作中断可能留下不完整的文件，先核对再重试。
9. 在 Git 仓库的 Vim 快速打开中输入 `$fix`。核对提交摘要、作者或 ID 中的匹配项。Ctrl+L 填写相对仓库根目录的文件名，回车筛选，选中提交并点击 **Blame**，核对逐行来源。切换到私密标签后再试，历史窗口应无法打开。回到非私密标签，用 `]main` 核对项目与 main 的差异。用 `+needle` 检查未改动文件中的同名词是否被排除。在有多处修改的文件中用 `[git` 选择第二块，Ctrl+D 确认内容后按 Esc，再按回车核对行号。可用 `xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/vim_git.py build/temper` 重复测试。
10. 在有一次提交的临时仓库中保留一份未提交的文件，打开 Ctrl+Alt+Shift+G。勾选独立工作树，命令填 `echo task > result.txt`，验证填 `grep -qx task result.txt`。审阅并批准后用 `git worktree list` 确认还没有创建工作树。启动后核对 **Verified** 和 **Changes** 中的新增文件。在任务目录修改该文件，刷新差异，应提示与验证时不同。还原任务文件后，点 **Validate**，确认只重跑检查。核对 **Changes**，阅读至末尾后勾选并点 **Complete**。用 **Hide → Hidden tasks → Restore** 恢复，再次打开差异核对审阅记录。关闭后重新打开队列，用 **Worktrees → Open terminal** 进入对应目录，确认原目录中的修改仍在。
11. 在本地文件树打开一个已跟踪的源文件，选中代码按 `a`。关闭预览，在另一个文件中再选一段按 `a`。按 `w` 检查两条链接和代码块，按 `0` 核对标题中的本机目录已省略。给第一个文件头部加入一行并保存，再按 `w` 应提示失效且保留剪贴板。若原文仍唯一，按 `n` 后按 `l` 可看到更新的行号。在预览正文按 `b` 和 `d` 核对已提交的逐行记录及磁盘改动。

12. 在 Vim 的快速打开中输入 `@函数名` 和 `#函数名`，核对当前文件和项目范围的区别。打开多个缓冲区与分屏，用 `%` 和 `~` 选择。用 `^缓存` 查找待办项，再用 `&缓存` 跳到匹配的原始 quickfix 条目。用 `[error` 或 `[warning` 选择当前文件中的诊断，按 Ctrl+Enter 预览后按 Esc，检查光标和列表位置。用 `[symbol`、`[test` 筛选符号，再用 `*test` 找关联文件。可运行 `xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/vim_inspect.py build/temper` 验证未保存缓冲区和过期诊断。
13. 运行会输出 `文件名:行号:列号: error: 消息` 的构建。结束后确认原 quickfix 列表未变，点击 **Send to quickfix**，用 `&error` 选择报错，核对 F8 与 Shift+F8 的位置。执行 `:colder` 恢复之前的列表。

14. 在 Block 或 Chat 中先运行两条输出相同单词的命令，之后再运行一条不匹配的命令。在 Ctrl+Shift+F 的 **Preview** 中只搜输出。切换 Alt+I 和 Alt+N，检查块内行序。给第二条加书签，再跳回第一张卡片。清屏后在 Unified 重试，确认没有把旧结果定位到新内容。

文件树每层最多列出 1024 项。多选最多 128 项，批量操作按顺序执行，失败时不撤销之前已完成的项目。复制单项最多 256 MiB、4096 个条目和 16 层嵌套目录。无法使用回收站时会报告失败，不会改为永久删除。

另可在安装了 x11-utils 的 Debian 环境运行右键菜单的窗口测试。测试先用键盘选中第二条，再右键回填第一条，确认执行前还可在提示符中编辑。另有一组测试检查长按 Delete 批量移除、一次撤销、右键定位、提示符编辑和标签快捷键改绑。私密测试覆盖两种取消私密的时机、历史与导出，以及命令面板打开期间原 Shell 退出。测试使用独立的 Xvfb 显示器和临时用户目录。

```sh
xvfb-run -a python3 tests/live/private_history.py build/temper
# 多行粘贴与跨进程剪贴板需要 python3-tk 和 xdotool
xvfb-run -a python3 tests/live/paste.py build/temper
xvfb-run -a python3 tests/live/paste.py build/temper --order
# 翻页测试还需要 ImageMagick，双击改名测试覆盖侧栏和顶栏
xvfb-run -a python3 -B tests/live/history_pages.py build/temper
xvfb-run -a python3 -B tests/live/tab_rename.py build/temper
xvfb-run -a python3 tests/live/card_drag.py build/temper
make build/test-clipboard_text
xvfb-run -a python3 tests/live/clipboard_transfer.py build/test-clipboard_text
# 设置测试使用 Debian 13 默认字体、Python 3.11+、xdotool 与 ImageMagick
xvfb-run -a -s '-screen 0 1280x720x24' python3 tests/live/settings.py build/temper
# 分屏浮窗和补全的像素检查需要 Vim 9.1、ImageMagick、xdotool 和中文字体
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/vim_popups.py build/temper --screenshots build/vim-shots
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/file_paths.py build/temper
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/ancestor_paths.py build/temper
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/preview_outline.py build/temper
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/markdown_preview.py build/temper
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/terminal_reference.py build/temper
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/image_preview.py build/temper
# 多页文档与原始位置，PDF 另需 poppler-utils
for demo in document_pages notebook_preview office_preview pdf_preview; do
  xvfb-run -a -s '-screen 0 1420x850x24' python3 -B "tests/live/$demo.py" build/temper
done
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/saved_windows.py build/temper
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/private_duplicate.py build/temper
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/palette.py build/temper
# 搜索预览需要 python3-tk、xdotool 和 Bash
for mode in block chat unified shell; do
    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/search_preview.py build/temper --mode "$mode" || exit 1
done
# Git、Vim 9.1、make、xdotool、python3-tk
for name in git_changes project_search vim_navigation vim_picker vim_git vim_inspect build_quickfix task_workspace task_ui; do
    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/"$name".py build/temper || exit 1
done
# Workspace 本地只读窗口，使用模拟 v2 服务和临时任务，需要 python3-tk
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/workspace_materials.py build/temper
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/workspace_search.py build/temper
# 可选，模拟 Workspace 任务来源和独立的真实离线协调器，核对回执与失效拦截
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/workspace_eva.py build/temper --daemon /path/to/jcompaniond
# Codex 文件导航和审阅。需 python3-tk，测试使用临时项目、合成会话与独立用户目录
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/codex_files.py build/temper
# 可选，调用已安装的 Codex CLI 的 app-server，验证真实协议。无需登录或发起模型请求
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/codex_files.py build/temper --real
# 可选，用空白离线配置核对任务材料导入和本地审阅，无需模型或密钥
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/task_ui.py build/temper --daemon /path/to/jcompaniond
for mode in block chat unified; do
    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/menu.py build/temper "$mode" || exit 1
done
for mode in block chat; do
    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/card_edit.py build/temper "$mode" || exit 1
done
```

用样例命令 `echo API_KEY=example` 验收导出。在审阅中勾选该条记录，点击 **Preview export…**，确认默认预览遮盖样例值，**Commands** 省略输出，**Original** 能看到原文。脱敏仅按常见模式识别，分享前仍需核对。命令历史默认只记录元数据，手动导出的文件可以包含完整的已保留输出。
