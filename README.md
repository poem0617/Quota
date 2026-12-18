# 额度助手 · Windows 11 x64

解压后运行 Quota.exe。保留同目录的 Guide.md、Usage.md 和许可文件。程序依赖 Microsoft Edge WebView2 运行时及 Microsoft Visual C++ x64 运行库。所有界面资源都在本机。初次默认在右侧，后续恢复上次停靠位置。

## 日常操作

- 拖动任意图标，松手后停靠最近一条屏幕边缘。悬停看摘要，单击查看详情。再点、按 Esc 或单击外部可收起。
- 右键胶囊或托盘图标打开菜单。设置中可启用常显数值、切换剩余与已用、调整排序、隐藏服务和管理提醒。
- 程序每 5 分钟查询一轮，也可单独刷新。百分比圆环优先显示选中组里剩余比例最低的有效窗口。过期数据等待刷新。货币独立显示。
- 按日 Token 展示最多 7 条实际记录及其合计，日期可能不连续。24 小时趋势每小时保留末次观测。没有可靠身份标识的来源跳过历史和提醒。

## 材质和动效

默认使用 Windows 系统背景材质、动态边缘高光和弹簧过渡，支持系统减少动画。右键打开「设置」，最上面的「真实桌面折射」可按需启用。开启后通过 DXGI 持续访问当前显示器，裁切出控件区域，在本机完成模糊和边缘折射。桌面画面不写入文件或发送到网络。折射采样上限 12.5 帧每秒，界面动画由浏览器独立合成。此模式会增加 GPU 和 CPU 用量，录屏、截图或屏幕共享可能看不到助手。

每次启动默认关闭折射。锁屏、隐藏、退出或采集失败会停止。某些显卡、远程桌面或屏幕保护机制可能不支持采集。在纹理丰富的背景上更容易观察到折射。系统高对比度优先。

## 连接

- Codex 使用本机登录的官方客户端读取可用限额与日记录。不同于普通 ChatGPT 对话限额。
- Claude Code 经猫肥 AI 中转。账户余额需查看猫肥 AI 控制台。可按 Usage.md 为单个终端启用可选的本机 Token 统计。仅反映已接入会话，无法换算成中转余额。
- Antigravity 需要已登录的官方 agy 工具支持 usage --json。请核对与桌面版账号一致。程序不安装工具。
- DeepSeek 在服务详情中输入官方 API 密钥，保存于 Windows 凭据管理器。仅查询官方 API 余额。
- 仅 Codex、Claude Code 支持通过 Guide.md 手动接入单次命令审批。已有客户端配置不会自动修改。未接入时继续在原应用操作。

本地设置、用量摘要和 WebView2 用户目录位于 %LOCALAPPDATA%\QuotaMonitor。退出可使用托盘菜单。卸载前先移除自行添加的审批钩子、关闭用量终端，并在设置中删除已保存的 DeepSeek 密钥。

## 开发和来源

源码根目录使用 PowerShell 7 执行 ./build.ps1，需 Visual Studio C++ 桌面工具、CMake 和 Ninja。首次构建下载固定版本 WebView2 SDK 并核对摘要。产物位于 build/bin。使用 npm install --prefix build --no-save playwright-core 后运行 node tests/ui.cjs 检查界面。各模块可独立配置和运行测试。

[Motion](https://github.com/motiondivision/motion) 15.0.2 的弹簧曲线由 ui/motion.cjs 离线采样，运行时不依赖 Node。图标来自 [Lobe Icons](https://github.com/lobehub/lobe-icons)。材质设计参考 [LiquidGlass.WinUI3](https://github.com/JamesLinYJ/LiquidGlassWinUI3)，另行实现适配 Win32 和 WebView2 的 DXGI 裁切、折射及共享缓冲区。
