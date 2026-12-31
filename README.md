# Temper · 淬火

Temper 是用 C++20、GTK 4 和 VTE 写的 Linux 桌面终端，参考 [Anvil](https://github.com/beamiter/anvil) 和 [Forge](https://github.com/beamiter/forge)。在同一个窗口内，你可以并排运行多个 Shell，按命令审阅结果，比较两次构建的输出，再把选中的记录导出为 Markdown 或 JSON。

![Temper 中的命令卡片、Git 状态与 Winter 壁纸](docs/temper.png)

当前版本为 0.34.0。[欢迎页与壁纸选择](docs/welcome.png)可在设置中关闭。默认使用 Unified 视图，命令记录建议使用 Bash。Temper 使用自己的状态目录。与上游的差距包括任务的持久化与修复、JWM 手机代理兼容性、复杂 Vim9 视图、跨应用任务协议和部分终端媒体协议。参见[逐项对照和验收步骤](docs/parity.zh-CN.md)。

## 构建与安装

在 Debian 13 上安装依赖，然后从仓库根目录构建。构建不需要 Rust 工具链或相邻仓库。

```sh
sudo apt install build-essential pkg-config libgtk-4-dev libgtksourceview-5-dev libvte-2.91-gtk4-dev \
  libtomlplusplus-dev libjson-glib-dev libyaml-dev libcurl4-openssl-dev \
  libgit2-dev libpcre2-dev adwaita-icon-theme
make -j4
./build/temper --mode block --no-restore
```

在 Debian 13 上执行 `make deb` 可在 `build/` 下生成安装包。也可以从 [GitHub Actions](https://github.com/beamiter/temper/actions/workflows/ci.yml) 中下载构建成功的 `temper-debian-13-amd64` 压缩包，解压后执行 `sudo apt install ./temper_*.deb`。

用 `make install PREFIX="$HOME/.local"` 安装到用户目录。桌面入口、图标、AppStream 元数据和三个示例工作流会一起安装。使用 SSH、托管会话和终端 Vim 时分别需要 `openssh-client`、`tmux`、`vim`。SFTP 浏览和传输依赖 `gvfs-backends`，远程桌面需要带 `session` 子命令的 `jwm-remote`。

## 第一次使用

打开窗口后直接输入命令。欢迎页上可以用方向键或鼠标悬停预览壁纸，按 Enter 或点击保存，按 Esc 取消预览。顶栏的 Shell、Unified、Block 和 Chat 按钮会在当前目录新开标签。Shell 提供普通终端，Unified 在连续滚屏中显示命令导航，Block 使用命令卡片，Chat 把命令与结果分开排列。

在顶栏或侧栏双击标签名可以直接改名。按 Enter 保存，Esc 取消。私密标签改名时不预填旧名称。

在空闲的本地命令行按 Ctrl+Shift+V 或 Shift+Insert 粘贴。两者都读系统剪贴板，重新绑定或禁用 `paste` 会取消默认的 Shift+Insert 绑定。启用括号粘贴时，多行文本会进入同一份草稿。关闭时只插入第一行并提示，首行为空则不写入。剪贴板响应较慢时，可连续粘贴，也可在两次粘贴之间输入普通英文、数字、空格和标点。内容按操作顺序进入草稿。普通回车可等完整粘贴后提交一次。截断、超时、失焦、读取失败或等待回车时继续编辑都会取消尚未送出的输入。已经插入的部分会保留。使用输入法时，请先等粘贴完成。粘贴后想先检查内容，请等草稿显示后再按回车。前台交互程序、显式外部命令和其他原生粘贴入口仍由 VTE 和目标程序处理。

| 操作 | 快捷键 |
| --- | --- |
| 新标签、关闭当前窗格 | Ctrl+Shift+T、Ctrl+Shift+W |
| 左右、上下分屏 | Ctrl+Shift+E、Ctrl+Shift+D |
| 切换窗格、调整分屏 | Ctrl+Alt+方向键、Ctrl+Alt+Shift+方向键 |
| 放大窗格、移到新标签 | Ctrl+Shift+Z、Ctrl+Shift+! |
| 切换标签、上次访问的标签 | Ctrl+Tab、Ctrl+Alt+P |
| 命令面板、历史、筛选标签 | Ctrl+Shift+P、Ctrl+Shift+H、Ctrl+Shift+L |
| 查找、跨块审阅和导出、下一个失败命令 | Ctrl+Shift+F、Ctrl+Shift+G、Ctrl+Shift+X |
| 在 Block 或 Chat 向前、向后翻页 | PageUp、PageDown |
| 选择上一张、下一张卡片 | Ctrl+Up、Ctrl+Down |
| 在选中卡片后移动或扩选 | ↑、↓ 移动，Shift+↑、Shift+↓ 扩选或缩回 |
| 复制选中文字或卡片、只复制卡片输出 | Ctrl+Shift+C、Ctrl+Alt+Shift+C |
| 将选中的单条命令放入提示符、返回实时输入 | Enter、Esc |
| 从空闲窗格删除高亮的卡片、撤销最近一次删除 | Delete、命令面板中的 Undo clear |
| 筛选输出行、折叠或展开卡片 | Alt+Shift+F、Alt+Shift+O |
| 切换书签、跳到上一个或下一个书签 | Ctrl+Shift+B、Ctrl+,、Ctrl+. |
| 在跨块审阅中设置对比基准、比较运行结果 | Alt+B、Alt+R |
| 快速提取路径和网址 | Ctrl+Shift+Space |
| Vim 工具栏、打开文件或目录 | Ctrl+Alt+I、`temper --ide PATH` |
| SSH、工作流 | Ctrl+Shift+S、Ctrl+Shift+M |
| Shell Agent、本地任务队列 | Ctrl+Alt+G、Ctrl+Alt+Shift+G |
| 设置、重新加载、诊断 | Ctrl+Shift+O、Ctrl+Shift+R、F12 |

在 Block 或 Chat 的空闲本地提示符上，PageUp 和 PageDown 滚动当前窗格的历史，翻页时保留约两行重叠。光标、输入草稿和卡片选区保持原位。按键仍可交给前台程序或自定义快捷键。

可以从标题或输出正文拖到另一张卡片，按显示顺序复制或审阅整段记录。只在一张卡片内拖动正文时，可以按字符选择。按 Alt+Shift+F 筛选当前卡片的输出行。未选中时使用最新卡片，Esc 返回提示符。按 Ctrl+Shift+G 打开审阅，单选一条记录后按 Alt+R，对比同目录下同一命令的上一次运行。也可用 Alt+B 固定基准，调整筛选后再选择另一条命令比较。

在 Block 和 Chat 中右键点击卡片，可以复制命令或输出、切换书签、审阅、与上一次运行比较，或选择 **Insert at prompt** 回填。Unified 在可以确认命令位置的行上提供同样的操作。

卡片选中后，按 Enter 会把单条命令插入空闲 Shell。长按回车只回填一次。核对编辑后，松开再按 Enter 才运行。多选时请先打开审阅。命令文本来自 Shell 历史，可能与实际输入有差异，Ctrl+Enter 不直接运行。复制时，当前高亮的文字优先于整张卡片。

按 Ctrl+Shift+F 并选择 **Preview** 可查找打开窗口时已完成的命令和输出。可以只搜命令或只搜输出。按 Enter 或 F3 前进，按 Shift+Enter 或 Shift+F3 后退。预览保留终端原有选区。

| 预览操作 | 默认按键 |
| --- | --- |
| 每条命令只显示首个匹配 | Alt+I |
| 先看最近的命令，保持每条命令内部的行序 | Alt+N |
| 给命中的命令添加或取消书签 | Ctrl+Shift+B |
| 关闭预览并跳到命中的记录 | Alt+J |

**Jump** 会核对记录的编号和原文。Block 和 Chat 定位到命令卡片，在能对应的输出上短暂标出双下划线。折叠或过滤状态保持不变。Unified 和 Shell 优先跳到已核对的输出行，无法确认时尝试命令行。终端列数变动后，旧命令的行号可能因换行而改变。Unified 和 Shell 只允许跳转到最近一次列数改变后执行的命令。如果记录已清理或位置无法确认，预览会留在原处。私密记录不能在预览中加书签或复制。自定义快捷键优先，冲突时可点击按钮。

在搜索框没有选中文字时，按 Ctrl+Shift+C 复制当前匹配所在的整行。按 Alt+M 复制所有命中行，同一行的多处匹配只复制一次。按 Alt+K 查看同一段命令或输出中前后各两行，Alt+C 复制上下文，Esc 返回。私密标签禁用这些复制操作。

按 Ctrl+Shift+H 打开历史，或在命令面板里输入 `@`。当前窗格的命令优先，随后是后台读入的本地历史。同一命令只显示一次。每页最多 120 条，按 Alt+Page Down 查看更早的记录，Alt+Page Up 返回较新的记录。

按住 Ctrl 滚动鼠标滚轮可以独立调整顶部栏与侧栏、终端内容的字号。

在空闲的 Block 和 Chat 窗格中，按 Delete 或从右键菜单删除高亮卡片。多选后可一次删除和撤销。该操作仅移除窗格中的卡片，本地历史文件仍然保留。**Undo clear** 只保留本窗格最近一次清除或删除，完成下一条命令、切换私密状态或关闭窗格时失效。审阅面板保留非私密窗格中的勾选，选中两条可直接比较。支持导出所选记录或当前窗格的全部保留记录，单个文件上限 8 MiB。

**分享前先预览。** 在 Ctrl+Shift+G 的审阅窗口中勾选 1 至 64 条记录，点击 **Preview export…**，选择 Markdown 或 JSON。默认 **Redacted** 会遮盖工作目录和常见敏感信息。**Commands** 只保留经过脱敏的命令和退出码。**Original** 显示原文，允许保存，禁用报告复制。脱敏可能有遗漏，分享前请逐页核对。直接点击 **Export Markdown**、**Export JSON** 或导出整个窗格都会写入原文。

**本地文件。** 点击侧栏 **Files**，或在命令面板搜索 `Browse files`。焦点在文件树内时，Ctrl+L 定位到地址栏，可输入相对路径、绝对路径或 `~/` 下的路径。Alt+左、Alt+右、Alt+上依次为后退、前进、上一级。Alt+下或点击地址栏的下拉箭头，从当前目录的上级列表中选择目标。重复的目录名旁会显示路径。可用上下键选中后按回车，Esc 取消。目录被替换时按 F5 刷新后重选。Alt+Home 回到主目录，F5 刷新，Esc 返回终端。工具栏的文件夹按钮可回到当前终端目录。

右键打开文件菜单。用 Ctrl+Shift+N 新建目录，选中文件行后可用 F2 重命名、Delete 移到回收站、Ctrl+C/X/V 在本窗口内复制、剪切和粘贴。打开 **Select** 可同时操作最多 128 项。从桌面文件管理器拖入本地文件或目录时，确认后才复制。文件树不会覆盖同名目标。批量复制或剪切时，已有的目标会被跳过，结果窗口列出这些路径。其余错误会停止批处理，已完成的操作保留。复制后可再次粘贴整组选项，剪切后可把没移动成功的项粘贴到其他目录。剪切不支持跨文件系统，复制遇到符号链接或特殊文件时会停止。安全模式下文件树只读。

**复制或插入路径。** 用 **Copy path** 把绝对路径放到系统剪贴板。多选时按文件树的显示顺序每行复制一个路径，文件操作使用的剪贴板不变。在普通本地 Bash、Zsh 或 Fish 的空闲命令行中，可以先输入 `cat -- `，再从文件菜单选择 **Insert path in terminal**。Temper 会为每个路径加引号并留出尾部空格，不发送回车。按 Esc 回到终端，检查整条命令后再执行。插入最多 128 项，包含引号的总长度上限为 64 KiB。原终端切换、开始其他命令或选中项发生变化时，操作可能被取消。

**阅读源码。** 打开文本预览后，按 Alt+O 或点击 **Outline**。用上下键选中函数、类型或 Markdown 标题，按回车跳转，也可以直接点击列表项。Ctrl+G 输入行号或 `行:列`，Ctrl+F 搜索，Alt+C 复制位置，Alt+L 复制目标行。源码默认不折行。点击 **Wrap** 可以自动折行，同时隐藏行号。状态栏显示文件类型、显示文本的大小和逻辑行数。

按 Ctrl+F 在当前文件中查找。每次可查一行、最多 256 个字符，标出前 4096 处匹配。F3 和 Shift+F3 前后跳转，当前命中使用另一种颜色。Alt+A 切换大小写敏感，Alt+W 切换整词匹配，Esc 关闭查找并移除标记。高亮不改变复制和摘录的内容。

按 Ctrl+R 重新读取。源码未变时保留选区，内容变化时尽量保留阅读位置，打开的查找栏会重新计算匹配。若重读失败，窗口上方会提示仍显示旧内容。

![在左侧大纲选择 next_train，右侧定位到 Python 源码的第 21 行](docs/preview-outline.png)

大纲按文件中的顺序列出最多 160 项，重名项可按行号区分。识别结果来自预览文本，复杂声明可能遗漏。文件没有可识别的条目时隐藏入口。GTKSourceView 根据文件名为常见源码着色。显示文本超过 256 KiB 或任一行超过 4096 字节时只显示行号和文本。复制和摘录不带行号或颜色。

**阅读 Markdown。** 打开 `.md`、`.markdown` 或 `.mdx` 文件，点击 **Rendered** 或按 Ctrl+Shift+M，查看分级标题、表格、列表、任务、引用和围栏代码。再次切换可回到源码。按 Ctrl+F 查找、Ctrl+G 定位或在大纲中选择标题，也会回到源码。这里的 Ctrl+Shift+M 仅在文件预览窗口中切换阅读模式。

![Markdown 阅读模式中的双语渡轮时刻表和 Python 代码](docs/markdown-preview.png)

**Copy text** 复制整篇源码，代码块右上角的 **Copy** 只复制围栏内的代码。两者均保留预览中可见的控制字符转义。链接、图片引用、HTML 和 MDX 按普通文字显示，不加载外部资源。任务勾选只用于展示。

**查看 PNG 或 JPEG。** 图片默认按窗口适配，双击切换到 100%，在固定倍率下双击回到 **Fit**。按加减键或按住 Ctrl 滚动可分档缩放，按 0 复位。放大后拖动平移。**Grid** 切换透明区域的棋盘底纹。图片上限为 4 MiB，单边最多 4096 像素，总计最多 4194304 像素。

**源码摘录。** 从本地文件树打开文本文件，或在终端中确认读取一个文件链接。点击 **Excerpts**，也可在预览正文获得焦点时使用下列小写单键。选区按整行处理，没有选区时取光标行。搜索框和行号框仍然可以正常输入。所有摘录仅保存在当前窗格的内存中。切换为私密标签后会清空相关合集。私密标签和安全模式不提供此菜单。

| 按键 | 操作 |
| --- | --- |
| `y`、`x`、`r` | 分别复制 Markdown 文件链接、带链接的代码块、代码原文。链接含绝对路径和可确定的行号。 |
| `a`、`i` | 收集选区，或重新检查整个合集。重复收集相同行范围会更新原位置。 |
| `l`、`w` | 按收集顺序复制所有链接，或复制所有带链接的代码块。 |
| `0`、`1`–`8` | 复制按文件分组、合并相邻和重叠范围的合集，或单独复制第几段。标题省略目录，代码原文仍可能含本机路径或敏感信息。 |
| `9`、`n` | 在合集内合并相邻和重叠范围，或按原文的唯一匹配重新定位行号。只有全部成功后才会改变合集。 |
| `g`、`u`、`z` | 清除失效段、移除最后一段、清空整个合集。 |
| `b`、`d` | 在已跟踪文件中查看 HEAD 版本的逐行来源，或比较 HEAD 与磁盘文件。F5 可刷新。 |

例如，选中一段实现按 `a`，关闭预览，再打开测试文件选中相关断言按 `a`。按 `0` 得到两段省略目录名的 Markdown，或按 `w` 保留可在本机打开的链接。

摘录从不超过 1 MiB 的本地 UTF-8 普通文件读取，拒绝符号链接。单段最多 256 行、64 KiB，合集最多 8 段，带链接和围栏后合计最多 64 KiB。复制前会重新读取文件，选区内容已变或无法读取时保留原剪贴板。单独复制一段只检查这一段。摘录把 CRLF 统一为 LF，Git 差异按磁盘原文比较，未保存的编辑不会显示。逐行来源只包含已提交内容。

**Git 差异。** 在非私密本地终端的命令面板搜索 `Git changes`，或点击 Vim 工具栏的 **Git**。输入路径片段，按回车预览。F7 和 Shift+F7 跳到下一处或上一处修改，F5 刷新。**Staged** 比较 HEAD 与暂存区，**Unstaged** 比较暂存区与磁盘原文，未保存的 Vim 编辑不会显示。点击差异块或用 F7 选中后，点 **Stage hunk** 暂存，或在 **Staged** 中点 **Unstage hunk** 取消暂存。**Stage file** 和 **Unstage file** 操作整个文件。确认窗口列出路径、行数与实际差异。操作只调整选中路径的暂存内容，工作文件保持不变。

分块操作适用于普通文本文件的内容修改。新增、删除和未跟踪文件需整项操作。存在索引冲突、Git 环境变量重定向索引或仓库、文件模式变化、内容过滤改变原文、差异预览不完整等情况时，相关操作不可用。预览后内容或索引有变化时请刷新再核对。Block 和 Chat 卡片会按命令的工作目录异步读取分支，切换分支后旧卡片保留之前读到的名称。

**Git 历史。** 在命令面板选择 **Git history and blame**，或从 **Git changes → History…** 进入。按 Ctrl+F 输入提交摘要、作者或提交 ID 片段，Ctrl+L 填写从仓库根目录开始的单个文件路径，按回车筛选。选中提交后，**Patch** 显示它相对首个父提交的补丁。填写文件路径后，可直接点 **Blame** 查看该提交中文件每一行的来源。查看历史不会切换分支或写入索引。

历史窗口从当前 HEAD 最多检查 2048 个可达提交，列出最多 250 个匹配项。路径按原名匹配，跨重命名的历史可能不连续。逐行溯源沿第一个父提交最多回溯 128 版，文件限 256 KiB、4096 行。达到边界时，较早的行可能归到边界提交。补丁过大时窗口会提示截断。

用 `temper --ide PATH` 或 Ctrl+Alt+I 打开 Vim 9 时，GTK/Pango 会绘制普通缓冲区的文本、语法颜色和光标。输入和保存仍交给 Vim。普通模式下，工具栏显示文件行号和 UTF-8 字节列，行号栏与折叠标记不算入列号。可绘制水平和垂直分屏、折叠行、水平滚动及可视模式选区。在分屏中输入补全前缀时，补全菜单跟随 Vim 过滤、选中和翻页。长列表显示滚动条，可以查看候选类型和说明。遇到带边框的浮窗、无法区分的重复页或不支持的窗口设置时，编辑区暂时切回 VTE。在 Shell 手动运行 `vim` 不会启用这层绘制。

![Vim 分屏内显示气象站示例的补全菜单](docs/vim-completion.png)

上图的补全候选由示例 Vim 配置提供。使用自己的项目时，需要在 Vim 中配置相应的补全来源。

在 Vim **普通模式**下使用下列快捷键。焦点要在 Vim 编辑区。手动配置的全局快捷键优先，Vim 专用绑定见 [config.toml.example](config.toml.example)。

| 操作 | 快捷键 |
| --- | --- |
| 快速打开文件、跳转或查找命令 | Ctrl+Shift+P |
| 用文件选择器打开本地文件 | Ctrl+Shift+O |
| 搜索项目内容 | Ctrl+Shift+F |
| 跳转到行或行列 | Ctrl+Shift+G |
| 沿 Vim 跳转历史后退、前进 | Alt+←、Alt+→ |
| 上一个、下一个缓冲区 | Ctrl+Shift+PageUp、Ctrl+Shift+PageDown |
| 保存当前缓冲区、全部保存 | Ctrl+S、Ctrl+Shift+S |
| 关闭当前缓冲区，有未保存的修改时拒绝关闭 | Ctrl+Shift+W |
| 上一条、下一条 quickfix 诊断 | Shift+F8、F8 |
| 打开构建窗口 | Ctrl+Shift+B |

**快速打开**支持 `src/main.cpp:42:5` 和当前文件内的 `:42:5`。行号和 UTF-8 字节列从 1 开始，列可省略。输入 `>simplegit`、`>Git history`、`>search` 或 `>build` 查找内置操作。输入 `$` 打开 Git 历史，或用 `$fix` 直接搜索提交。用 ↑、↓ 选择结果，Page Up、Page Down 翻页，回车执行或打开所选项。文件名以快捷前缀开头时加上 `./`，例如 `./$notes`、`./&error`。工具栏可切换 netrw 文件树、分屏和打开 quickfix。打开文件遵循 Vim 对未保存修改的保护，保存不会强制覆盖只读文件。

输入下列前缀可切换查找范围。点击输入框旁的信息按钮可查看简表。

| 输入示例 | 查找范围 |
| --- | --- |
| `]main` | 将本地分支、标签、远程跟踪引用或完整提交 ID 与磁盘上的工作文件比较 |
| `+retry` | 在相对 HEAD 有改动的文件中搜索文本，可重新搜索或打开搜索选项 |
| `[git`、`[git retry` | 当前文件相对 HEAD 的差异块，可按摘要筛选。Ctrl+D 看补丁，Esc 返回，回车跳转 |
| `?save` | 查看 Vim 快捷键、自定义绑定和冲突，回车显示配置项名 |
| `&error`、`[needle` | Vim quickfix 全部条目、当前文件的 quickfix 和 location list 诊断 |
| `[error`、`[warning` | 当前文件中类型为 E 或 W 的诊断，可在空格后输入关键字 |
| `[symbol parse`、`[test login` | 当前文件中的符号、按名称识别的测试符号 |
| `*test`、`*header` | 与当前文件相关的测试或头文件 |
| `=unused` | 当前 Vim 窗口的 location list |
| `%lib`、`~main` | 已列出的缓冲区、已打开的窗口 |
| `'main`、`,return` | 最近文件、当前缓冲区的修改位置 |
| `@parse`、`#parse` | 已保存的当前文档、项目的符号 |
| `!load.config`、`^cache` | 字面文本、TODO / FIXME / HACK / XXX / BUG 标记后包含指定文本的行 |

**文件索引。** 在同一非私密 Vim 窗格中重新打开面板时，Temper 会复用项目文件名索引。新建、移动或删除文件后，点 **Refresh** 更新。切换私密状态时清除缓存。索引包括未被忽略的点文件，排除 `.git`、符号链接和常用构建目录。最多检查 40,000 项并保留 20,000 个文件，显示前 100 个匹配项，优先匹配文件名。`*` 按命名和相对目录查找关联文件，例如从 `src/foo.py` 找到 `tests/test_foo.py`，或从 `net.cpp` 找到 `net.hpp`。用 `./*notes` 搜索字面文件名。

**检查当前文件。** 在 `[` 或 `@` 的结果上按 Ctrl+Enter 查看目标行及上下各四行。预览从当前 Vim 缓冲区读取。诊断可预览尚未保存的文本，符号、关联文件和 Git 查询需先保存。按 Esc 返回原列表，按回车跳转。仅诊断列表变化时可点 **Refresh** 重读。若编辑了缓冲区或移动了光标，请重新打开快速面板。单行超过 4 KiB 或含不支持的控制字符时不显示源码。`[test` 依据 `test_login`、`testLogin`、`LoginTest` 等名称筛选本地 tags，回车只定位符号。`[error` 和 `[warning` 使用诊断类型，若需按文本匹配可用 `[关键字`。

**Git 比较。** 在非私密 Vim 标签中输入 `]main` 并按回车，在左侧选文件，右侧查看差异。`]` 默认比较 HEAD。对比窗口固定首次解析的提交，按 **Compare** 重新解析并刷新文件列表。重名时输入完整引用，如 `refs/heads/main`。支持常用的分支名和标签名，不解析 `HEAD~1` 等修订表达式，也不会拉取远程数据。首次提交前以空树为基准。

三个 Git 入口都以当前项目目录中的磁盘内容为准。请先保存修改。比较使用原始文件字节，不运行 Git 外部过滤器。每轮最多显示 6000 个变更，单个工作文件正文最多 4 MiB，单个补丁最多 2 MiB、512 个差异块。`[git` 要求 UTF-8 缓冲区的内容与磁盘一致，在跳转前会复核提交和补丁。`+` 搜索整个改动文件，包含未被忽略的未跟踪文件，也可匹配已跟踪的点文件。跳过已删除、冲突和超过搜索上限的文件。暂存后又在磁盘上还原成 HEAD 的文件没有净变化，不参与搜索。三个入口都不会写入仓库或索引。

**列表跳转。** 例如输入 `&main.cpp error`，可同时匹配路径和诊断内容。快捷面板显示前 8 个匹配项，可以继续输入缩小范围。按回车跳到 Vim 列表的原始位置，F8 和 Shift+F8 从该位置继续。若列表在选择期间变动，先点 **Refresh** 或重新打开面板。每次最多取 500 项、256 KiB，只显示项目内未经过符号链接的普通文件。按模式定位的诊断不参与筛选。私密标签隐藏最近文件，Vim 自身的历史仍由 Vim 配置管理。

**符号查询。** `@` 和 `#` 读取项目根目录的 `tags` 文件，支持数字行号、`line:` 字段和常见的锚定字面地址。Temper 对照磁盘文件检查符号位置，跳过无法定位的条目。索引最大 8 MiB，单个源文件最大 2 MiB，合计最多读取 64 MiB 源码，最多返回 6000 个符号。请在外部更新过时的索引。

**项目搜索**默认仅在查询含大写字母时区分大小写。可选正则表达式、整词和大小写模式，也可用一条路径规则筛选，例如 `*.rs`、`src/**` 或 `!*.lock`。修改选项后按回车搜索，可中途停止。每行列出首个命中位置，点击跳转到对应字节列。搜索成功且有结果时，Temper 会将匹配项加入新的 Vim quickfix 列表，可用 F8、Shift+F8 依次跳转，或用 `:colder` 回到之前的列表。搜索失败、取消或没有命中时保留原 quickfix。搜索跳过隐藏项、常见构建目录、Git 忽略项、符号链接及超过 256 KiB 的文件。一次最多检查 12,000 个目录项、读取 64 MiB、显示 500 行匹配，扫描限时 15 秒。正则搜索跳过超过 32 KiB 的行。

**构建**窗口会显示项目目录与命令。核对后点 **Run build** 或在构建窗口内按 F5 启动本地构建。构建时可取消，结束后可从编译消息跳到项目内的文件位置。点击 **Send to quickfix** 可将有效诊断导入新的 Vim 列表，标题为 `Temper build`。导入前不会替换当前列表，之后可用 `:colder` 返回。导入范围为日志末尾 128 KiB 内的完整消息，最多 48 条、合计 48 KiB。

在 Vim 普通模式下打开 **Code**。查找定义优先使用 `LspGotoDefinition`，也可使用 Vim 的 tags 文件。悬停文档、引用、格式化和重命名需要 Vim 中已有的 `LspHover`、`LspShowReferences`、`LspFormat` 和 `LspRename` 命令。缺少命令时相应操作不可用。格式化和重命名需再次确认，重命名可能影响多个文件，请在 Vim 中检查插件的修改。

在普通本地标签按 Ctrl+Shift+P 输入关键词，依次查看操作、工作流和已启用的历史。用 `>`、`:`、`@` 分别限定到操作、工作流或历史。工作流可以按名称、标签、描述和命令内容搜索。选中无参数工作流会把命令填入当前空闲的命令行。有参数时先打开表单，预览保留尚未填写的占位符，并列出缺少的参数。

在命令面板中试试 `@within:24h exit:1`、`壁纸：极光`、`Open notebook` 和 `Review and compare command output`。历史与工作流会回填命令，按回车后才执行。若原窗格已关闭、切换或忙碌，工作流会保留已填参数并显示原因。标签筛选支持 `panes:2+ -is:active`、`状态：标记` 等条件。按住 Ctrl 点击终端输出中的本地路径，确认后可按行列预览文件。

在本地 Shell 中从文件树点击 `.jtnb.md` 文件（后缀不区分大小写），也可用 `Open notebook` 打开[示例笔记本](examples/welcome.jtnb.md)。Shell 代码块可用至少三个反引号或波浪号包围，结尾要使用同种符号且长度不少于开头。每个单元都在笔记本所在目录单独运行。可以逐单元运行，也可以点击 **Run All** 核对目录和脚本后按顺序执行。默认遇到错误继续运行，勾选 **Stop on first failure** 可在第一次失败时停止。标准输出与错误输出分别拼接分批到达的 UTF-8 字符。即使在查看或选中先前的输出，新内容也会追加到末尾。

在命令面板搜索 **Saved windows**。选择窗口编号，点击 **Inspect** 查看每个标签的嵌套分屏和原来的选中项。预览隐藏目录、标题和命令。用 **Start on** 指定起始标签，再点 **Open in New Window**。原窗口会保留，新窗口按布局启动独立的本地 Shell。列表只显示未被占用的快照。若原编号已被其他窗口使用或内容发生变化，点 **Refresh** 重新检查。仅查看布局不会启动 Shell。

要导入已有窗口，按 Ctrl+Shift+P 搜索 `Import Anvil` 或 `导入窗口布局`，选择快照后点击 **Preview**。核对标签、分屏和目录，点 **Open local tabs** 追加到当前窗口。原始快照保持不变。导入只启动新的本地 Shell，远程会话和正在运行的程序不会一同迁移。

点击 **Eva** 可选择伙伴形象。窗口启动时如指定了 `EVA_COMPANION_SOCKET` 或检测到当前用户的 `jcompanion/eva.sock`，会使用 Shared Eva。也可通过 `TEMPER_EVA=shared` 等待本机协调器，或用 `TEMPER_EVA=local` 选择独立角色。默认未找到协调器时使用独立角色。设置 `eva_companion_enabled = false` 并重启窗口可关闭。

共享模式需要图形会话的 `XDG_SESSION_ID`，只连接本机同一用户的私有套接字。交互通过 **Follow me**、**Stay here**、**Hide** 和 **Recall** 控制。**Follow mouse in this window** 让角色在当前窗口跟随鼠标。输入、选择文本或阅读历史期间会让出终端区域。窗口关闭时会等协调器确认撤回，有过授权时还需窗口系统提供已显示清空帧的时间戳。协调器离线或桌面不提供时间戳时，关闭可能一直等待。

启用共享工作区后，在 **Eva → Project** 中手动设置项目 ID。在 **Ask Eva** 中发送问题。默认不带入之前的问答，在 **Conversation** 页可启用连续问答、查看本轮引用的对话或将会话移交给同项目的另一窗口。要附带文件片段，在 **Materials** 页核对快照，点 **Prepare locally** 后再点 **Send once**。可在 **Memory** 管理项目、任务或全局记忆，在 **Plans** 创建依赖计划、移交控制权或签发恢复码。审阅计划后，用 **Prepare task draft** 准备就绪节点，在 **Review draft…** 中检查目标后批准交接。也可以点 **Bind suggestion…**，把 **Needs you** 中的普通任务提案关联到就绪节点，再单独审阅和批准交接。任务执行需单独授权。收到失败验证记录后，可申请修复提案。要保留已完成计划的报告，依次点 **Seal report…**、**Preview retention** 和 **Retire and keep report…**，再从 **Saved reports** 查阅。运行命令时可单独授权共享该条命令的结果。**Needs you** 可查看通知和审阅任务提案。详见[共享工作区与隐私说明](docs/shared-eva.zh-CN.md)。

**搜索 Anvil 和 Forge 的会话。** 在非私密本地 Shell 中按 Ctrl+Shift+P，选择 **Workspace history**，输入 `body:"库存复核"` 并按回车。单击命中项，或按 ↓ 选择后按回车，查看该版本的索引正文。需要同一用户已启动的本机 Workspace v2 服务。此窗口只查本机索引，不启动或恢复会话，不把搜索结果送给模型。可以在 `[keybindings]` 中给 `search_workspace_history` 分配快捷键。

![用中文短语、提供方和项目路径在一段示例会话中查找库存记录](docs/workspace-history.png)

| 在历史搜索窗口中 | 操作 |
| --- | --- |
| Ctrl+F、F5 | 定位搜索框，或重新执行当前查询。普通词搜索标题、元数据和正文，`body:` 只查索引正文。 |
| Ctrl+Shift+F、Ctrl+Shift+R | 展开提供方、项目、类型、待处理、运行中和置顶筛选，或只清除这组筛选。 |
| Ctrl+L、Ctrl+I | 限定到已选会话或返回全部会话，切换是否含归档。修改条件后按回车或 F5。 |
| Ctrl+N、Ctrl+O | 加载下一页，或核对并打开选中项的正文。空页也可能有下一页。 |
| Ctrl+D、Ctrl+Shift+K | 聚焦正文以选择和复制，或清空正文并保留列表。 |
| Ctrl+.、Esc | 取消当前请求，或关闭窗口。 |

例如，输入 `kind:task is:pinned` 可查置顶任务，`is:archived` 可专查归档记录。每页 30 条，窗口最多保留 240 条。底部显示整个索引的覆盖情况。**Truncated** 表示仅收录了部分原文。打开时若版本已变化，窗口会清空正文，按 F5 重新搜索。私密标签、外部命令窗格和安全模式无法打开历史搜索。

**从 Anvil 或 Forge 查看已保存的任务材料。** 在普通本地终端按 Ctrl+Shift+P，搜索 **Workspace materials**。按 Ctrl+L 或点击 **Missions…**，按标题、项目 ID、目标、仓库名或路径搜索。回车载入首个匹配项目，Esc 取消并保留原预览。也可输入 Mission ID 后点 **Load tasks**。需要同一用户正在运行的本机 Workspace v2 服务。

![从已保存的项目中选择任务来源](docs/workspace-missions.png)

按 Ctrl+F 筛选仓库、任务或运行编号，回车查看首个匹配项。Ctrl+R 重新核对来源，F5 重载任务列表。此入口独立于 Eva，不需要模型或账号。

**用这份材料提问。** 在 Shared Eva 设置相同的项目 ID，打开 **Ask Eva → Materials → Workspace…**。选中任务，核对内容和截断标记后输入问题。点 **Review question** 检查全文，再点 **Prepare locally**。取得回执后可在 60 秒内点 **Send once**。准备和发送前都会重新核对，材料变动会中止操作。本地材料草稿仍保留。详见[来源、权限和验证步骤](docs/shared-eva.zh-CN.md#从-anvil-或-forge-读取任务材料)。

![合成任务的补丁、日志来源和提问预览](docs/workspace-materials.png)

在空闲的本地 Block 窗格中按 Ctrl+Alt+G 打开 **Shell Agent**。发送前可审阅整段提示。服务返回的命令可编辑、拒绝、复制或只回填。执行时先点 **Approve & Run**，再核对命令与目录，点 **Run once**。每条命令使用当前目录中的独立 `/bin/sh`，有当前用户的文件与网络权限。它不会继承交互 Shell 的临时变量或修改当前输入行。输出上限 64 KiB，运行时限 60 秒，每项任务最多 16 轮。不会自动把结果交给模型。

原先的本地队列入口移至 Ctrl+Alt+Shift+G。自定义绑定中 `open_agent` 对应 Shell Agent，`toggle_tasks_panel` 对应本地任务队列。

在本地任务队列中填写命令及可选的验证步骤。点 **Add draft → Review** 核对命令和目录，逐条批准。空闲队列要点 **Start queue** 才会运行。命令由本机 `/bin/sh` 执行，成功后才运行验证步骤。**Save list** 按工作目录把命令、验证步骤及工作树选项以明文保存到本机。重新载入后需要再次批准。隐藏的任务也会写入列表。任务列表不包含运行日志、批准、隐藏状态、验证或验收结果。

**独立工作树。** 勾选 **Use a separate Git worktree**，审阅基准提交、分支名及目录。启动时从获批的 HEAD 创建 `temper/task-…` 分支与工作树，在对应子目录执行。原目录尚未提交的改动和未跟踪文件不会复制过去。若基准已变或目录无法创建，任务将停止。工作树之间共享 Git 对象和引用，命令仍有当前用户的系统权限。请只运行可信命令。

工作树和记录基准提交的同名 `.base` 文件保留在 `$XDG_STATE_HOME/temper/worktrees/`，默认位于 `~/.local/state/temper/worktrees/`。在原仓库重新打开队列，点 **Worktrees** 可找回最近的工作树，查看差异或打开终端。停止任务或关闭窗口会保留分支和已创建的工作树，创建失败也可能留下部分文件。确认改动已保存后，可自行用 `git worktree remove` 清理不再使用的工作树。

**检查结果。** 在 Git 仓库运行后，点 **Changes** 可分别查看从基准提交到当前提交、暂存区和工作目录的改动，含未被忽略的新文件。直接在原目录执行时，之前已有的修改也会显示。只有验证成功且验证前后两次完整快照一致时才标记 **Verified**。点 **Refresh** 可核对后续改动是否与验证时一致。已识别的 Git 仓库缺少基准提交、超出大小限制、冲突或无法完整读取的内容会使验证结果无法确认。快照不涵盖被忽略的新文件。仓库外的任务只报告命令退出结果。

**只重跑验证。** 主命令成功且配置了验证命令时，等队列空闲后点 **Validate**，核对目录、本次序号和完整命令，再点 **Run verification**。复验只执行该验证命令。结束后队列仍暂停，即使开启了失败后继续的选项。要继续其他已批准任务，点 **Start queue**。验证失败、停止或输入变化后可以重试。从打开审阅窗口开始，若任务目录被替换，或隔离工作树不再对应原分支，Temper 会拒绝运行。验证步骤也有系统访问权限，请核对后再执行。

**确认审阅结果。** 在 Git 任务的 **Changes** 中阅读完整补丁，勾选 **I reviewed the entire snapshot**。验证通过且改动与验证时一致时，点 **Complete**。主命令成功但未配置验证命令时，可以点 **Accept reviewed work**。Temper 会重新读取仓库，核对基准提交、当前提交和变更指纹。快照缺失、超限或已变更时无法确认。再次打开 **Changes** 可查看当前状态与已确认快照是否一致。确认后可另行保存审阅结果。确认和保存都不会提交或合并改动。复验和确认不会重新向 Eva 发送已结束任务的回执。

**整理任务材料。** 队列空闲时，点任务下方的 **Context** 整理目标、进度、待办与约束。在 **Changes** 中点 **Add captured diff to context** 可加入当前显示的补丁。点 **Add captured validation log to context** 可加入最近一次验证的输出，验证失败时也可以用。复验会替换按钮对应的日志，已经加入草稿的内容保持原样。每个任务有独立的草稿，不会自动发送、写入任务列表或保存到磁盘。

若打开队列时已有可用的 Shared Eva 项目，点 **Copy to Eva materials** 把草稿复制到该项目的新材料窗口。复制前先检查内容，删除密钥、路径和其他私人信息。仍需手动审阅、准备并单独发送。容量、截断和保存规则见[材料说明](docs/shared-eva.zh-CN.md#为一个问题附带材料)。

**保存结果并在重启后查看。** 队列空闲时，选一条已结束的任务，点 **Save result…**。核对名称、目录、分支、验证次数、状态和已有的快照指纹，再点 **Save result**。再次保存同一任务会更新这条记录。复验或确认审阅不会自动改写已保存的结果。记录没有命令、输出、补丁、上下文草稿和执行授权。

回到原工作目录，在任务队列点 **History** 查看已保存结果。若仍能确认仓库或保留工作树，点 **Changes** 可从原始基准重新生成当前差异，核对当时的验证和审阅指纹。文件变化后，当前差异可能与当时不同。历史窗口只能查看或删除记录，删除不会改动分支和工作树。要重新运行任务，载入已保存的任务列表后重新审批。

每个工作目录最多保存 128 项，记录以明文保存在 `$XDG_STATE_HOME/temper/task-results/`，默认位于 `~/.local/state/temper/task-results/`。目录和文件权限分别为 `0700` 和 `0600`。任务名称和路径可能包含敏感信息，确认前请仔细核对。目录被替换、状态路径含符号链接或记录文件损坏时，旧结果可能无法读取。

**隐藏和恢复。** 队列空闲时，可点 **Hide** 收起已结束或跳过的任务。点 **Hidden tasks** 查看，点 **Restore** 恢复。隐藏不删除工作树，也不改变任务结果。关闭窗口或载入另一份列表会丢弃本次队列未保存的结果和草稿，保留单独保存的历史记录。

按 Ctrl+Shift+S 选择主机，可连接交互终端或通过 **Browse files via SFTP** 浏览目录和预览最多 256 KiB 的 UTF-8 文本。可以单独勾选 OpenSSH 连接复用，再按需开启自动重连。远程主机配置中相应字段为 `multiplex` 和 `reconnect`，默认关闭。重连仅在已观察到的主连接套接字消失且 SSH 异常退出时触发，最多尝试三次，可在倒计时期间取消。重连不会重放输入。可为 `connect_remote_1` 到 `connect_remote_9` 绑定快捷键，直接连接配置中的对应主机。编号按 `[[remote_hosts]]` 原始顺序计算。

**SFTP 传输。** 在远程目录点击 **Upload…** 选择本地文件，或点击远程文件旁的下载按钮选择本地目录。核对主机和两端路径后确认。一次可传输一个最多 16 MiB 的普通文件，保留原文件名，拒绝覆盖已有文件。中途取消或连接断开可能留下不完整的新文件，重试前请检查目标目录。

新建本地 Shell 默认显示 SIXEL、Kitty 直接传输的图片，以及 OSC 1337 内联 PNG、JPEG、GIF 和短视频。Kitty 图片可分块传输、使用 zlib 压缩、按图像和放置标识定位、裁剪和删除。Kitty 图片能力查询和带图像编号的直接显示请求（`a=T`）只向独立前台进程组回复，且要求终端关闭回显和规范输入。分块传输在最后一块才回复，`q=1` 仅报告错误，`q=2` 不回复。切回 Shell 后不会补发。指定尺寸超出终端范围或超过 256 列、24 行时会拒绝显示。MP4 与 WebM 静音预览需要 `/usr/bin/ffmpeg`。按 F12 可查看媒体支持情况。在设置里关闭内联媒体或设置 `terminal_media = false` 后，新建窗格直接使用 VTE。

打开命令面板搜索 `Remote desktop` 可启动 JWM 独立查看器。默认只读，剪贴板共享关闭。X11 可选嵌入面板，也可单独选择剪贴板内容类型和方向。发送模式会向获准的主机共享本地剪贴板。关闭控制面板会断开查看器。

按 Ctrl+Shift+P 搜索 **Open Codex CLI** 或 **Open agy CLI**，在新标签里从当前本地目录启动已安装的命令行工具。用 **Resume Codex CLI** 或 **Resume agy CLI** 恢复最近一次对话。程序只从桌面 PATH 中的绝对目录查找。侧栏的 **CLI sessions** 可筛选和接回由 Temper 托管的已分离会话。

手机共享默认关闭，需要支持 `temper` 应用名的 JWM 代理。每次共享时可单独选择是否允许输入、是否附加最多 48 行历史。[兼容补丁和配对说明](integration/jwm/)列出了只读试用、输入授权和停止共享的步骤。

### 从 Codex 会话追溯文件

在普通本地终端按 Ctrl+Shift+P，搜索 **Codex files**，核对项目的绝对路径后点 **Load sessions**。从列表选择本地会话。此功能需要在项目外的绝对 PATH 目录安装支持 `app-server` 的 Codex CLI。安全模式、私密标签和远程终端不提供此入口。

1. 在 **Files** 中按 Ctrl+F 搜索相对路径。用 Alt+← 和 Alt+→ 在提到该文件的消息间切换。手动切换会固定当前引用，点 **Follow latest** 恢复跟随。按 F5 刷新会话。
2. 按 Ctrl+J 查看原消息，点 **Referenced files** 可回到其中某个文件。Ctrl+1 和 Ctrl+2 切换文件与消息，Ctrl+L 复制相对路径及会话报告的行列。Ctrl+D 打开预览，核对绝对路径后点 **Read local file**。预览读取当前磁盘内容，行号可能已经变化。
3. **Changes only** 筛选含文件操作的记录。请核对操作状态，失败或被拒绝的修改也会列出。**Last turn** 限定最后一个可见轮次。文件视图的 **Pending** 只看有变更且未阅的文件。
4. 用 Ctrl+G 切换最近变更和原引用，用 Ctrl+R 切换单个文件的已阅标记。Ctrl+N 跳到全列表下一个未阅文件，Ctrl+Shift+N 同时将当前文件标为已阅。Ctrl+K 复制整份 Markdown 清单，只含进度、相对路径及勾选状态。

![在合成会话中查看最近变更，保留原先固定的行号](docs/codex-files.png)

**范围与隐私。** Temper 仅向本机 Codex 请求当前账号和项目可见的未归档会话与所选记录。它不恢复会话、不提交提示词、不回复审批，也不另存对话。Codex 自身仍使用它的本地配置与状态。仅为可信项目加载历史。索引依据可显示的消息和结构化文件变更生成，不扫描工作树。预览拒绝符号链接和已被替换的项目目录。

标记仅保留在当前打开的会话中。刷新时，只有能核实最新完整变更仍一致的标记才会保留。返回会话列表或关闭窗口会清空标记。每次连接限时 10 秒，最多接收 16 MiB，超限时停止。会话内保留最近至多 1,000 条可显示记录，单条至多 64 KiB，合计至多 2 MiB，最多索引 256 个文件。看到 **Partial view** 时，请将清单视为已载入内容的子集。

## 配置和诊断

在设置的 **Terminal** 页面开启 **Compact block layout**，可缩小 Block 和 Chat 的卡片间距。**Terminal color overrides** 可分别指定前景色、背景色、光标色和光标下的文字颜色。可使用取色器或输入 CSS 颜色值，留空的颜色继续使用当前主题。**Use theme colors** 会清空这四个覆盖值。相应 TOML 字段是顶层的 `block_compact` 和 `[colors]` 表下的 `foreground`、`background`、`cursor`、`cursor_foreground`。

默认配置为 `~/.config/temper/config.toml`。启动参数 `-c PATH` 优先于 `TEMPER_CONFIG`。可参考[配置示例](config.toml.example)。保存设置会重排 TOML 并移除注释，原文件最多保留三份轮换备份。

```sh
temper --init-config
temper --check-config --json
temper --doctor --json
temper --safe-mode
temper --restore-config-backup
temper --generate-completion bash
temper --list-windows --ids
temper --inspect-window 1 --json --layouts
temper --restore-window 1 --restore-tab 1
```

Bash 和 Fish 会自动加载命令钩子。Zsh 用户可在 `~/.zshrc` 中添加下面一行。PowerShell 脚本仅提供 OSC 133 标记。

```zsh
if [[ $TERM_PROGRAM == Temper && ${TEMPER_HOOK_FD-} == 9 ]]; then source /proc/self/fd/8; fi
```

窗口快照恢复目录、分屏和选中的标签。它会新建 Shell，跳过私密标签和外部命令。想在窗口关闭后保留任务，可显式启动一个由 Temper 管理的本地 tmux 会话，按 Ctrl+] 分离。以下命令只管理当前用户在 Temper 中创建的会话。

```sh
temper --manage --title demo bash
temper --jterm-live-sessions --table
temper --jterm-reattach --pick --filter demo
```

## 数据与隐私

- 默认在 `$XDG_STATE_HOME/temper` 或 `~/.local/state/temper` 下保存命令元数据与窗口布局。历史索引不保存终端输出。以空格开头或包含常见凭据标记的命令会跳过。规则可能漏掉敏感信息，需要时请设置 `command_history_enabled = false`。
- 右键单击标签，选择 **Duplicate tab**，可复制该标签中活动窗格的模式和可用的本地目录，保留自定义标题与私密状态。新标签启动独立的本地 Shell，不重放原命令。0.24.0 之前的版本复制私密标签时可能生成普通标签，并在窗口快照中保存目录。升级不会改写旧副本或清理已保存的记录。
- 命令面板中的 **Toggle private title** 隐藏标签标题和页脚路径。执行期间处于私密状态的命令不写入 Temper 历史，取消私密后仍从 `@` 历史排除。审阅中标有 **Private** 的记录不能导出。整个窗格含有私密记录时，可仅勾选普通记录导出。Shell 自身的历史文件和终端滚屏仍由 Shell 和终端管理，显式复制文本也会进入系统剪贴板。
- 输出快照有大小限制。快速连续命令、全屏程序、终端重新排版或自定义提示符都可能影响捕获。导出文件可包含原始输出，分享前请检查内容。
- AI 对话支持 OpenAI、Anthropic 与 Ollama。默认服务分别读取 `OPENAI_API_KEY` 或 `ANTHROPIC_API_KEY`，自定义地址可用 `TEMPER_AI_API_KEY`。点击 Send 后才会发送草稿和最近最多八轮对话。默认不附加命令上下文，开启 `ai_share_command_context` 后可手动加入并审阅。**Save locally** 会在本机以明文保存已完成的对话，便于搜索、归档和恢复。手动附加了命令块的对话仅保留在内存中。
- Shared Eva 的普通发送不会附带材料。材料编辑页和问题框共用提问草稿。只有点击 **Save locally** 后，材料才以明文保存到本机 `$XDG_DATA_HOME/temper/materials` 或 `~/.local/share/temper/materials`，保存的材料不会自动载入。
- SSH 使用系统 OpenSSH，遵循用户已有的主机配置。文件预览、笔记本和任务队列都在本机运行。

## 测试

```sh
sudo apt install xvfb xauth xdotool dbus-x11 fonts-dejavu-core fonts-noto-cjk python3 vim ffmpeg
xvfb-run -a make -j4 check
make check-gui
python3 tests/eva_host.py
python3 tests/phone_host.py
python3 tests/shell_agent_host.py
```

测试包含真实交互式 Bash、命令历史、配置与恢复、四种 Shell 补全入口、查找与提取、输出比较和导出、笔记本、工作流、壁纸、嵌套分屏、对话库和任务列表。Vim 测试检查语法着色、编辑、保存、中文选区、折叠、浮窗遮挡、补全菜单与多窗口绘制。媒体测试检查图像像素、帧更新、放置和删除。文件树测试覆盖导航、批量操作、拖入确认与取消。源码预览测试覆盖多文件摘录、合并、重定位、内容变化与隐私状态切换时的剪贴板保护。Git 测试在临时仓库检查工作树的创建和重开、任务验证前后的变化、提交搜索、补丁、逐行溯源、分支、差异、分块暂存与取消暂存、工作文件不变，以及索引锁定和预览过期时拒绝写入。常规 Vim 测试使用真实 tags 和模拟插件命令。另用 Vim 9.1、[yegappan/lsp](https://github.com/yegappan/lsp) 和 clangd 19 从 Code 菜单验证过定义跳转、重命名与格式化。常规 SSH 测试使用模拟客户端，SFTP 使用本地文件样例。另在本机回环地址使用 OpenSSH 和 GVfs 验证过连接复用及 SFTP 二进制文件往返。JWM 桌面使用模拟查看器，手机协议可用[真实本地代理](integration/jwm/#用真实本地代理验证)验证。Shared Eva 测试通过私有模拟协调器检查输入隐私、项目绑定、对话、命令状态、撤回和画面像素。使用真实协调器的独立验证命令见[联调说明](docs/shared-eva.zh-CN.md#兼容范围和验证)。Shell Agent 使用只监听本机的模拟接口，检查逐条批准、取消与请求内容。图形测试使用独立的用户目录。

## 许可证

沿用上游的 [MIT](LICENSE-MIT) 或 [Apache-2.0](LICENSE-APACHE) 双许可。配色、壁纸、补全、工作流示例和交互约定参考两个上游项目及其共享模块。具体版本见[功能对照](docs/parity.zh-CN.md)。
