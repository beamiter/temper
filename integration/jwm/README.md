# 用 JWM 在手机上查看 Temper

这是可选的本地适配器。Temper 默认不向任何设备共享终端。只有用户在本机明确选择共享的一个窗格会出现在 JWM 的目录里。请先用无敏感内容的测试窗格验收。

## 兼容性

[JWM e1337b8](https://github.com/beamiter/jwm/tree/e1337b8539216ffac8b6874d07557c1ca593c3c4) 的 v1 协议只接受五个应用名。随附的 [temper.patch](temper.patch) 为代理、终端协议和手机页面增加 `temper` 名称。补丁没有改动配对、加密、输入许可或网络监听方式。已对该版本检查补丁可应用性和页面脚本语法。尚未构建完整 JWM，尚未用实体手机联调。

用单独的 JWM 工作副本测试。以下示例假定两个仓库同级，已按 JWM 构建文档安装 Rust 和系统依赖。

```sh
cd jwm
git apply --check ../temper/integration/jwm/temper.patch
git apply ../temper/integration/jwm/temper.patch
cargo test --locked --bin jwm-remote --features remote-x11 strict_app_selection_and_invitation_versions
cargo build --locked --release --bin jwm-remote --features remote-x11
```

如需回退，在该副本中执行 `git apply -R ../temper/integration/jwm/temper.patch` 并重新构建。Temper 的 C++ 构建本身不依赖 JWM 或 Rust。

## 只读试用

1. 在同一个 Linux 图形会话里用 `JTERM_REMOTE=read temper` 打开窗口。选择普通的本地 Shell，保持 `terminal_media = true`。私密标签、外部命令、SSH 和安全模式不可共享。
2. 用同一用户启动支持 Temper 的代理。只在可信局域网里使用 `./target/release/jwm-remote terminal serve --apps temper --allow-lan`。扫码与配对码由 JWM 提供，具体操作见 [JWM 手机说明](https://github.com/beamiter/jwm/blob/e1337b8539216ffac8b6874d07557c1ca593c3c4/docs/terminal-remote.zh-CN.md)。
3. 在 Temper 顶部点 **Phone**，再点 **Share**。检查手机上的画面。已显示的文件名、命令、输出都可能含有隐私内容。
4. 点标题栏的 **Stop** 立即停止此窗格的共享。切换到其他窗格、设为私密或已建立的连接断开也会结束共享。要停掉整个代理，在代理端按 Ctrl+C。

## 可选输入

只有在信任设备且确实需要远程操作时才使用 `JTERM_REMOTE=on temper`。在代理启动参数中加上 `--allow-input`，在 Temper 确认框中勾选 **Allow input**，最后在手机上核对目标并开启输入。按键和文本可能以当前用户身份运行程序。每次重新共享都要重新确认。

## 范围与测试

- 适配器只主动连接同一用户的私有 Unix 套接字 `$XDG_RUNTIME_DIR/jterm-remote-v1/temper.sock`。它不监听网络，手机配对由独立的 JWM 代理管理。
- 传输当前 VTE 画面的文字与可提取的样式，最多 512 列、160 行、128 KiB 文本。不附加滚屏历史、命令卡片或内联媒体。复杂换行、光标和字体样式可能有偏差。
- VTE 文本接口可以返回 SGR 8 隐藏字符。Temper 检测到此类样式会停止共享，并拒绝再次共享该窗格。保守检测可能将一些带数字 8 的配色序列也视为隐藏标记。共享不提供通用敏感信息脱敏。
- `python3 tests/phone_host.py` 使用独立的 Xvfb、临时用户目录和模拟代理。检查拒绝连接、启动与停止共享、旧窗格标识失效、只读限制、帧修订号和未提交的测试文字。它不会启动 JWM 或发布真实终端。
