# Claude Code 本机 Token 统计

只记录你主动连接的 Claude Code 终端产生的指标。使用猫肥 AI 等中转时，计数依赖中转实际返回的用量。助手把输入、输出、缓存读和缓存写相加，按指标结束时间所在的本地日期汇总近 7 天。不同终端和账号共用这一份本机汇总。它无法给出中转账户余额或准确账单，也不会读取会话文件、补算过去记录。

## 仅对一个新终端启用

1. 在助手设置中开启「本机 Token 统计」。若提示启动失败，先检查本机端口 49318 是否被占用。只在开关成功开启期间运行下面的终端。
2. 打开新的 PowerShell 窗口。若你已使用公司管理的遥测或其他 OpenTelemetry 接收器，请保留原配置并跳过本功能，避免覆盖现有输出或向不同的地址发送认证头。
3. 在新窗口中执行以下命令。它们只修改本窗口及其子进程的环境，不改 Claude Code 设置文件。请不要把本地校验码发给任何人。

```powershell
& {
if ($env:OTEL_EXPORTER_OTLP_HEADERS -or $env:OTEL_EXPORTER_OTLP_METRICS_HEADERS -or $env:OTEL_METRICS_EXPORTER) {
    throw '检测到已有遥测配置，请保留原设置并跳过本功能'
}
$keyFile = Join-Path $env:LOCALAPPDATA 'QuotaMonitor\usage-key.txt'
$localKey = (Get-Content -LiteralPath $keyFile -Raw -ErrorAction Stop).Trim()
if ($localKey -notmatch '^[a-f0-9]{64}$') { throw '本机校验码无效' }
$env:NO_PROXY = (@($env:NO_PROXY, '127.0.0.1', 'localhost') -ne '') -join ','
$env:CLAUDE_CODE_ENABLE_TELEMETRY = '1'
$env:OTEL_METRICS_EXPORTER = 'otlp'
$env:OTEL_LOGS_EXPORTER = 'none'
$env:OTEL_TRACES_EXPORTER = 'none'
$env:OTEL_EXPORTER_OTLP_METRICS_PROTOCOL = 'http/json'
$env:OTEL_EXPORTER_OTLP_METRICS_ENDPOINT = 'http://127.0.0.1:49318/v1/metrics'
$env:OTEL_EXPORTER_OTLP_METRICS_HEADERS = "x-quota-key=$localKey"
$env:OTEL_EXPORTER_OTLP_METRICS_TEMPORALITY_PREFERENCE = 'delta'
$env:OTEL_METRIC_EXPORT_INTERVAL = '60000'
claude
}
```

正常使用 Claude Code，等一次指标导出后再查看助手。无需专门发送测试请求。缺少指标时保持空白。旧版客户端、代理或企业策略可能阻止导出。该接收器依照[官方监测文档](https://code.claude.com/docs/en/monitoring-usage)实现，只接收未压缩的 OTLP HTTP JSON 增量指标，不能与累计模式混用。

## 停止与清理

先退出 Claude Code 并关闭上面的 PowerShell 窗口，再关闭助手里的统计开关。仅关闭助手无法撤回已经启动的终端环境。需要清除记录时使用助手的清除功能。彻底移除时可在助手退出后删除 `%LOCALAPPDATA%\QuotaMonitor` 下的 `usage-v1.json` 和 `usage-key.txt`。下次开启会生成新校验码。

接收器只绑定 `127.0.0.1:49318`，校验本机随机码和来源服务。收到的指标可能包含会话标识等元数据，仅在内存中解析。持久化内容限于每日总量、去重摘要和对应时间。单次请求上限 1 MiB，接收时限 3 秒。仅接受最近一小时的数据，每小时最多保留 8192 条去重摘要。关闭期间、缺报、超限或延迟过久会使本机汇总偏低。
