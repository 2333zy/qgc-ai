# Windows 飞后 ULog 分析闭环

## 本版范围

使用现有已上传航线，通过 AI 助手的本地确认流程执行。QGC 观察到起飞，之后观察到稳定落地并上锁时，自动进入以下流程：

1. 等待日志关闭，刷新两次日志列表，核对本次飞机、飞行时间窗口、飞行前日志列表变化及文件大小是否稳定。
2. 唯一匹配时下载对应 ULog；无法唯一匹配时显示候选编号，由用户选择。不会直接取最大编号。
3. QGC 启动 Windows 本地 Flight Review 后台进程，将 ULog 和冻结的任务信息交给本地接口。
4. 本地通过 pyulog 解析数值，导出 `analysis.json` 和辅助 PNG，同时提供官方 Flight Review 交互图表页面。
5. 数值证据和单独标明的同次任务上下文提交给 QGC 已配置的 AI 服务，生成中文 Markdown 报告。
   任务上下文包含 M6 关注点、核实航线版本、返航参数快照与被动事件；该请求不携带当前飞机状态，
   也不启用飞行控制或实时诊断工具。此前 AI 的解释不会作为新的测量证据传入。
6. ULog、任务上下文、数值、图片与报告保存在同一飞行目录。

本版还提供手动导入 `.ulg`，便于不重新飞行就验证解析与 AI 报告。导入的日志不会自动绑定上一条任务航线。

## 开发环境准备

在仓库根目录的 PowerShell 中运行一次（本版验证环境为 Windows x64、CPython 3.13）：

```powershell
git submodule update --init --recursive -- flight_review
powershell -ExecutionPolicy Bypass -File .\services\flight_review\setup-windows.ps1
```

Python 安装在其他路径时可传 `-Python 'C:/路径/python.exe'`。依赖安装在独立 `.venv` 中，不依赖 WSL。依赖版本见 `services/flight_review/requirements-windows.txt`。

之后照常编译并运行 QGC。QGC 会自动查找本仓库的虚拟环境，在需要分析日志时启动后台服务，无需手动打开终端运行服务。服务仅监听 `127.0.0.1`，动态选择空闲端口；正常退出 QGC 时关闭子进程。

## 建议的测试顺序

先配置 AI 助手的模型地址、名称和密钥。在 AI 侧栏找到“飞后日志与 AI 报告”，点击“导入 .ulg”，选择已下载的真实 PX4 日志。依次观察启动服务、解析和生成 AI 报告。打开报告文件夹，确认 `analysis.json`、PNG 和 `report.md` 存在，并在“查看 Flight Review”中核对曲线。

然后在 PX4 SITL 上使用普通起飞、航点、返航任务，经 AI 助手确认执行。飞行结束后保持 QGC 与同一架飞机连接且上锁，观察自动匹配、下载和报告流程。任务未确认起飞、连接中断且无法确认落地时，不自动认定飞行完成。

自动匹配不明确时，请根据编号和时间选择日志，或点击重新匹配。下载/解析失败可重试；AI 服务未配置或调用失败时，已下载日志和已经生成的数值、图表会保留，配置完成后点击“重试 AI 报告”。

## 本地输出

默认路径为 QGC 日志保存目录中的 `FlightReports/<flightId>/`：

- `context.json`：QGC 飞行任务 ID、飞机身份、冻结航线、确认时的飞控任务许可、关注点、跟进摘要及日志关联依据；手动导入时不含任务航线。
- `log_*.ulg` 或导入的原文件名：原始 ULog。
- `analysis.json`：完整数值分析、参数、事件、数据限制和来源字段。
- `ai_input.json`：实际提供给模型的数值证据与单独标注的 `taskContext`；省略完整参数表，
  任务项最多附前 40 项、QGC 事件和跟进事件各最多附最近 60 条，并明确记录截取数量。
  QGC 事件时间与 ULog 日志时间不假定精确同步；完整任务仍保存在 `context.json`。
- `battery.png`、`roll.png`、`route.png`：有对应数据时生成的辅助曲线。
- `report.md`：模型生成的中文报告。
- `pipeline.json`：本次处理状态、文件位置及错误信息。

QGC 实时遥测摘要仍保留，用于实时监控和关联任务；详细飞后报告以 ULog 为数据源。本版不实现退出/崩溃后的任务自动恢复。

Flight Review 交互页面由本次运行的本地后台提供，需要 QGC 保持运行。退出后仍可查看保存的原始日志、JSON、PNG 和 Markdown；本版尚未提供历史报告列表与交互页面恢复入口。

## 已实现的指标与边界

- 电池：每个实例的电压、电流、剩余量、温度及飞控电池 warning；缺失或无效值不当作零。没有配置电池标准时不凭整包电压判故障。
- GPS：定位类型、卫星数、水平/垂直精度，以及空中连续超出本版参考门槛的时间段。
- 姿态：roll/pitch/yaw 实际值与目标值的误差，角度差归一化，目标值匹配限制在 0.5 秒内，缺口不外推。
- 路径：在支持的普通航点、起降、返航任务中，将有效全球位置与保存的计划折线作二维对比。报告注明这是“到最近计划线段的距离”，未匹配当前执行航段，交叉航线可能低估偏离。它不等于精确的当前航段横向误差，也没有实现飞行方向相对航段的偏角。
- 消息与参数：保留消息级别、日志起点后的秒数、参数初值及飞行中变化。未加载可靠默认值时不推断非默认参数是否异常。
- 数据质量：记录缺失项目、采样间隔、ULog dropout 和事件解码限制。事件定义优先使用日志内嵌内容；离线缺少定义时保留未知事件，不猜测含义。

参考规则的数值和版本写入 JSON。门槛超限是待复查证据，不自动等同于故障。本版不生成飞行质量分数，不自动修改飞控参数，也不实现自主生成航线、落地等待装货或再次起飞。

## 与 QGC 一起发布

`flight_review` 现在是固定版本 Git 子模块，QGC 仓库会提交其版本指针；我们自己的接口、Windows 适配、安装和打包脚本直接由 QGC 仓库管理。克隆项目需加 `--recursive`，或执行上述 submodule 命令。

构建独立后台程序：

```powershell
powershell -ExecutionPolicy Bypass -File .\services\flight_review\package-windows.ps1
```

产物位于 `services/flight_review/dist/FlightReviewBackend/`。将这个**完整目录**复制到 QGC 发布目录，命名为 `FlightReview`，与 `QGroundControl.exe` 并列。也可用 `-OutputDirectory 'C:/发布目录/FlightReview'` 输出到一个尚不存在的目标目录。

脚本在输出发布目录前自动启动生成的后台 EXE，清除 Python 搜索路径、切换到临时目录，验证健康接口、ULog 上传、数值与图片导出。自检失败会停止，不把构建完成直接当成可用。

后台目录包含 Python 运行时、Python 依赖、Flight Review 资源和固定版本记录，试用用户无需安装 Python、Qt 或 WSL；QGC 自身仍需按现有发布流程带齐 Qt 和 MSVC 的 Release 运行依赖。该脚本负责后台组件，未生成整个 QGC 的安装程序。

最终产品可以是一个安装包，内部由 QGC 与隐藏的本地分析进程组成。服务与日志数据分离，安装目录不需要写权限。

## 本次验证（2026-11-10）

Windows x64、Qt 6.8.3 / MSVC Debug 构建通过。日志下载、飞后分析、AI 请求、飞行会话、航线执行、侧栏及原有遥测报告共 7 组 Qt 测试，合计 181 项通过。侧栏报告在 360 和 640 像素宽度下生成截图检查。

后端 6 项测试通过，覆盖真实 ULog 二进制格式解析、地面数据过滤、数据缺口、无效数值、角度归一化和已知路线偏离距离，以及本地上传、JSON 与 PNG 导出。开发环境可重复运行：

```powershell
.\services\flight_review\.venv\Scripts\python.exe -m unittest discover -s services/flight_review/tests -v
```

独立后台 EXE 的自动自检通过；另用 pyulog 官方样例验证数值导出及 Flight Review 页面。AI 流程使用本机模拟端点验证任务 ID、无实时工具请求及报告落盘，没有使用真实模型 API 做质量验收。

尚需按上述步骤完成一轮 PX4 SITL 飞行与实际配置模型的联合验收。本次验证不等于实机飞行验证，也没有生成完整 QGC Release 安装包。
