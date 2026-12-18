# 在 Windows 上启用一次性命令审批

默认不修改任何客户端配置。**只有主动配置过钩子、原本需要人工批准且能把请求交给钩子的会话**，才会在助手里出现。助手不主动运行命令，不启用自动批准，也不会对所有正在运行的会话生效。

## 准备

1. 将程序放在自己有写权限、其他用户不能替换的固定目录，先运行主程序。以下示例假设路径为 `C:\Tools\Quota\Quota.exe`。请替换为实际绝对路径，注意 JSON 中反斜杠写两次。Codex 示例使用正斜杠，尽量选不含空格和特殊符号的路径。
2. 备份要修改的配置文件。**已有配置只合并对应数组项**，保留其他规则和插件，避免重复添加相同钩子。也可以只在一个可信的测试项目里试用。
3. 两个客户端可以单独配置。普通用户权限即可。钩子进程和桌面主程序必须使用同一份可执行文件、同一 Windows 用户和同一登录会话。

## Codex

在 Windows 用户配置 `%USERPROFILE%\.codex\hooks.json` 添加以下内容。设置了 `CODEX_HOME` 时使用该目录的 `hooks.json`。若只供一个可信项目使用，可改用项目内的 `.codex/hooks.json`，不要同时配置两处。

```json
{
  "hooks": {
    "PermissionRequest": [
      {
        "matcher": "^Bash$",
        "hooks": [
          {
            "type": "command",
            "command": "C:/Tools/Quota/Quota.exe --hook codex",
            "timeout": 60
          }
        ]
      }
    ]
  }
}
```

新开本机 Codex 会话，在支持的 CLI 里通过 `/hooks` 核对来源、绝对路径和参数，确认无误后信任这一项。修改定义后需要重新审阅。桌面端是否加载取决于其版本和策略。Codex 将受支持的命令工具标为 `Bash`。没有审批事件的会话不会出现角标，查额度的连接也不能代替审批钩子。见 [Codex 官方钩子说明](https://learn.chatgpt.com/docs/hooks)。

## Claude Code

使用 Windows 原生 Claude Code。在 `%USERPROFILE%\.claude\settings.json` 中合并以下内容。单项目可用该项目下的 `.claude/settings.local.json`。这些设置仅连接客户端审批，与猫肥 AI 的账号或余额无关。

```json
{
  "hooks": {
    "PermissionRequest": [
      {
        "matcher": "^(Bash|PowerShell)$",
        "hooks": [
          {
            "type": "command",
            "command": "C:\\Tools\\Quota\\Quota.exe",
            "args": ["--hook", "claude"],
            "timeout": 60
          }
        ]
      }
    ]
  }
}
```

此例使用支持 `args` 的 Claude Code，直接启动程序。若当前版本无法识别该字段，请勿只删除参数，否则会打开主窗口。重新打开交互式会话并在 `/hooks` 中核对。原客户端可能同时展示权限询问，以实际生效的决定为准。见 [Claude Code 命令钩子](https://code.claude.com/docs/en/hooks#command-hook-fields) 和 [PermissionRequest](https://code.claude.com/docs/en/hooks#permissionrequest)。

## 当场处理审批

收到有效请求时，助手会在悬浮条旁展示来源、工作目录与完整命令，不抢当前窗口焦点。看清后点击「仅允许一次」或「拒绝」。可以用「下一条」切换请求；已关闭的请求仍可从服务图标角标或托盘菜单「处理待审批」打开。

设置里的「有审批请求时弹出」可关闭自动弹出。拖动时先等松手；锁屏、隐藏到托盘、全屏或正在编辑设置时不打断。关闭窗口、按 Esc、客户端先处理或超时都不会代替用户批准。

## 如何验证和退出

- 在原客户端正常工作，下次遇到本来就需要审批的无害命令时，检查来源、完整路径、命令及参数。先验证「拒绝」能送回原客户端，再对另一条确认过的请求使用「仅允许一次」。无需为测试降低任何权限限制。「已发送」只代表助手已写入原请求的通道，执行结果以客户端为准。
- 每个请求有独立编号和独立回传连接。同名命令再次出现需要重新审批。仅在客户端提供了支持的命令字段时处理。文件修改、网络范围、外部工具、信息不全、有歧义的附加权限、过大或含特殊方向控制符的输入交回原客户端。权限范围未能从描述中核实时，请回原应用处理。
- 关闭面板不会批准。助手未运行、锁屏、连接断开、队列已满或约 45 秒未操作时，助手不发送决定，原客户端按原策略继续询问或拒绝。客户端自身也可能提前取消。若原应用已经决定，请勿再次点击。命令可能包含敏感信息，助手仅在本机内存中处理，不写入历史，不上传。
- **撤销**时从所配置的文件中删除上述 `PermissionRequest` 数组里指向 `Quota.exe --hook` 的对象，保留其他对象。若专门为此新建了空白配置且没有后续修改，可恢复为原先状态。重启客户端会话并在 `/hooks` 中确认已移除，再移动或删除程序。
- 本机测试覆盖模拟的独立钩子进程。未替用户启用真实客户端，实际效果还取决于客户端策略、版本、标准输入输出重定向和用户信任设置。只要没有出现来自当前客户端的有效请求，请继续在原客户端处理。

## 开发者测试

从项目根目录，在可以使用 MSVC、CMake、Ninja 和 PowerShell 7 的 x64 开发者终端执行以下命令。测试使用独立命名管道和 3.5 秒超时，不连接桌面主程序、模型或账户。

```powershell
cmake -S approvals -B approvals/out -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build approvals/out
ctest --test-dir approvals/out --output-on-failure
```

独立构建仅用于测试。发布版通过顶层工程的 `add_subdirectory(approvals)` 链接 `quota_approvals`，不定义测试宏。
