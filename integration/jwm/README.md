# 用 JWM 在手机上查看 Temper

这是可选的本地适配器。Temper 默认不向任何设备共享终端。只有用户在本机明确选择共享的一个窗格会出现在 JWM 的目录里。请先用无敏感内容的测试窗格验收。

## 兼容性

[JWM e1337b8](https://github.com/beamiter/jwm/tree/e1337b8539216ffac8b6874d07557c1ca593c3c4) 的 v1 协议只接受五个应用名。随附的 [temper.patch](temper.patch) 为代理、终端协议和手机页面增加 `temper` 名称。补丁没有改动配对、加密、输入许可或网络监听方式。已在该版本的临时副本中编译打过补丁的 `jwm-remote` 测试程序，14 项终端协议测试均通过。这里只需要构建独立的 `jwm-remote`。完整桌面集成和实体手机配对仍需单独验证。

用单独的 JWM 工作副本测试。以下示例假定两个仓库同级，已按 JWM 构建文档安装 Rust 和系统依赖。

```sh
cd jwm
git apply --check ../temper/integration/jwm/temper.patch
git apply ../temper/integration/jwm/temper.patch
cargo test --locked --no-default-features --features remote-x11 --bin jwm-remote phone::terminal::
cargo build --locked --release --no-default-features --features remote-x11 --bin jwm-remote
```

如需回退，在该副本中执行 `git apply -R ../temper/integration/jwm/temper.patch` 并重新构建。Temper 的 C++ 构建本身不依赖 JWM 或 Rust。

## 用真实本地代理验证

在已应用补丁的 JWM 目录执行下面的命令。最后一行会输出 `Executable unittests tools/jwm_remote.rs (...)`。将括号内的可执行文件绝对路径作为参数传给 Temper 的测试脚本。

```sh
cargo test --locked --no-default-features --features remote-x11 --bin jwm-remote --no-run
cd ../temper
make
bash tests/live/phone.sh /path/to/jwm_remote-test-binary
```

该测试仅在显式调用脚本时运行。它在 Xvfb 内启动独立配置的 Temper，通过 JWM 的本机 Unix 套接字核对窗格标识、只读权限、48 行历史、实时输出和重复读取时的修订号。测试不启动手机网页、对外监听或发送终端输入。也可将要测试的 Temper 可执行文件路径作为第二个参数。

## 只读试用

1. 在同一个 Linux 图形会话里用 `JTERM_REMOTE=read temper` 打开窗口。选择普通的本地 Shell，保持 `terminal_media = true`。私密标签、外部命令、SSH 和安全模式不可共享。
2. 用同一用户启动支持 Temper 的代理。只在可信局域网里使用 `./target/release/jwm-remote terminal serve --apps temper --allow-lan`。扫码与配对码由 JWM 提供，具体操作见 [JWM 手机说明](https://github.com/beamiter/jwm/blob/e1337b8539216ffac8b6874d07557c1ca593c3c4/docs/terminal-remote.zh-CN.md)。
3. 在 Temper 顶部点 **Phone**，再点 **Share**。检查手机上的画面。已显示的文件名、命令、输出都可能含有隐私内容。
4. 点标题栏的 **Stop** 立即停止此窗格的共享。切换到其他窗格、设为私密或已建立的连接断开也会结束共享。要停掉整个代理，在代理端按 Ctrl+C。

## 共享历史

每次共享时，**Include history** 都默认关闭。勾选后，先前离开画面的内容也可能出现在手机上。历史授权与输入授权相互独立。

- Shell 和 Unified 在屏幕底部附带最多 48 行回滚文字。VTE 的绝对行号与可见文字无法核对时，跳过附加历史。
- Block 和 Chat 最多附带 48 行、32 KiB 的卡片输出。仅选取本次连接建立后开始、现已完成且仍展开、未应用行筛选的命令。附加内容不读取磁盘命令记录，也不另附命令名和目录。终端画面和程序输出本身仍可能包含这些信息。
- 全屏程序使用备用屏幕时不附加历史。断开、切换窗格或停止共享后，重新共享需要重新选择。

## 可选输入

只有在信任设备且确实需要远程操作时才使用 `JTERM_REMOTE=on temper`。在代理启动参数中加上 `--allow-input`，在 Temper 确认框中勾选 **Allow input**，最后在手机上核对目标并开启输入。按键和文本可能以当前用户身份运行程序。每次重新共享都要重新确认。

## 范围与测试

- 适配器只主动连接同一用户的私有 Unix 套接字 `$XDG_RUNTIME_DIR/jterm-remote-v1/temper.sock`。它不监听网络，手机配对由独立的 JWM 代理管理。
- 传输当前 VTE 画面的文字与可提取的样式，最多 512 列、160 行、128 KiB 文本。上述行数和文本上限包含可选的历史。历史只传纯文本，不传内联媒体。复杂换行、光标和字体样式可能有偏差。
- VTE 文本接口可以返回 SGR 8 隐藏字符。Temper 检测到此类样式会停止共享，并拒绝再次共享该窗格。保守检测可能将一些带数字 8 的配色序列也视为隐藏标记。共享不提供通用敏感信息脱敏。
- `python3 tests/phone_host.py` 使用独立的 Xvfb、临时用户目录和模拟代理。检查拒绝连接、启动与停止共享、旧窗格标识失效、只读限制、帧修订号、历史授权、卡片折叠与重连隔离，以及未提交的测试文字。它不会启动 JWM 或发布真实终端。
