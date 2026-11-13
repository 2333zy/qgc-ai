# M6：飞行关注点、事件跟进与飞后报告

日期：2026-11-13。M6 复用 M1～M5 的人工确认、任务上传核实与飞行记录，不增加模型飞行控制权限。

## 使用流程

1. 运行更新后的 `build/Debug/QGroundControl.exe`，连接 PX4，准备并核实航线。
2. 在 AI 侧栏的“飞行跟进”中查看默认关注点：电池、GPS、航线/航向、姿态。
   可展开“调整关注点”勾选，也可对 AI 说：“这次只关注 GPS 和电池，请帮我飞当前航线，先说明任务。”
   自然语言设置使用 `set_flight_monitoring` 工具；当前在线工具集合提供该工具。
3. 核对 AI 说明、实际任务卡和本次关注点，再点击原生“起飞”。聊天中的“确认”不是起飞授权。
4. 起飞、模式、任务项、着陆状态、飞控告警等实际事件显示在“飞行跟进”中。
   “实时 AI 事件解释”可以暂停/恢复；暂停只影响模型请求，本地记录继续。
5. 在“飞后日志与 AI 报告”勾选“自动生成飞后报告”。
   QGC 确认稳定落地并上锁后，沿用日志匹配、下载、本地 Flight Review 数值解析和 AI 报告链路。
   匹配不唯一时仍需人工选择日志；连接中断不能当作已落地。
6. 核对任务卡、跟进卡、飞后报告中的同一 `flightId`，点击报告文件夹查看数值证据和报告。

开始飞行前，修改关注点会同步到仍可确认的任务提案；飞行开始后，本次关注点固定。
飞行中的关注点调整只用于下一次任务。关注点既不是飞前检查项，也不影响飞控原生许可。

本机仍可使用原来的启动方式：

```powershell
$env:PATH = "D:\Qt\6.8.3\msvc2022_64\bin;" + $env:PATH
cd C:\Users\amov_pometheus\Desktop\qgc-ai\build\Debug
.\QGroundControl.exe
```

## 实时解释的范围

- 使用本次连接收到的 `HEARTBEAT`、`EXTENDED_SYS_STATE`、`MISSION_CURRENT`、
  `MISSION_ITEM_REACHED`，以及 `STATUSTEXT` 中 WARNING 或更严重的原始消息。
- 电池关注点跟进 `BATTERY_STATUS.charge_state` 的首次观测与变化，附当时可用的电压（V）、电量（%）。
  不根据整包电压猜电芯数量，也不自行制造电压故障门槛。
- GPS 关注点跟进 `GPS_RAW_INT.fix_type` 的首次观测与变化，保留未知卫星数；
  fix 类型或卫星数不能单独证明定位精度。此版不计算 GPS 漂移告警。
- 航线/航向、姿态关注点用于飞后分析。实时跟进不计算精确偏差，也不连续向模型发送位置或姿态样本。
- 原始事件携带 `eventId`、来源、QGC 接收 UTC 和单调时钟偏移；模型解释关联该批事件 ID。
  模式和任务进度由飞控消息提供，起飞和结束判定来自现有本地会话状态机。
- `STATUSTEXT` 分片保留消息 ID 和分片序号，不把截取片段冒充完整告警。
- 模型请求最短间隔 15 秒，每次飞行最多 12 批，每批最多 8 条事件。
  待解释队列最多 24 条，本地跟进摘要保留最近 160 条；省略数量明确记录。
  侧栏显示最近 3 条原始事件及最新完成的解释，完整已保留摘要写入本地文件。
- 无模型配置、请求失败、预算耗尽或暂停时，本地事件继续记录。
  观察结束时取消未完成请求；迟到回复不能写入结束快照或下一次飞行。
- 实时解释使用独立对话实例，不打断用户聊天；该请求不提供任何工具，也没有当前车辆工具预算。
  模型擅自返回工具调用时会被拒绝。

没有告警、没有解释、没有数据，都不能据此判断飞机健康或安全。
实时事件时间是 QGC 接收时间；ULog 指标时间是日志时钟，两者不假定已经精确对齐。

## 飞后证据与保存

- `FlightRecords/<flightId>.json`：保留本次关注点、跟进摘要、已完成的 AI 解释及已有遥测、任务证据。
  仍沿用观察结束后保存的策略，不增加终端恢复。
- `FlightReports/<flightId>/context.json`：最终会话、实际核实航线版本、返航参数核实结果和关注点。
- `analysis.json`：ULog 数值分析结果；不会把先前 AI 说法当成日志测量值。
- `ai_input.json`：本次实际发给报告模型的证据；在 ULog 结果之外，明确标识并附上 QGC 冻结任务上下文。
  长任务和事件有截取数量；完整上下文仍在 `context.json`。
- `report.md`：要求回应本次每个关注点，以数值、单位、来源和数据缺失为依据。
  报告不生成质量评分、不自动调参。

几何路径指标沿用现有“到最近计划线段的二维距离”，没有匹配当前执行航段；
交叉航线可能低估距离，不把它叫作精确航段跟踪误差。
姿态 yaw 跟踪误差不等于飞行方向相对航线的偏角；缺少指标时必须写明无法判断。
返航参数上下文是起飞前的核实快照，飞行中是否修改应另查 ULog 参数变化。
手动导入的日志不会继承当前或上一趟任务的关注点和航线。

## 验收步骤

先完成自动化验证，再做以下至少三趟独立 PX4 SITL 任务。每趟保留 `flightId`、
`context.json`、`analysis.json`、`ai_input.json`、`report.md` 和操作记录。

1. 正常闭环：设置关注点 → 核实上传和返航设置 → AI 说明 → 人工起飞 →
   实际事件与限频解释 → 稳定落地上锁 → 唯一日志匹配 → 数值分析和报告。
   核对报告引用的是本次核实版本，不能混入下一次草稿。
2. 模型不可用：起飞后暂停 AI，或临时使用不可用接口；确认原始事件与飞控功能正常。
   恢复接口并在飞后重试报告，不能出现错误的任务完成结论。
3. 连续任务隔离：第三趟使用与前趟不同的关注点，对照两趟飞行的 ID、日志和报告，确认分别关联。
   加测日志候选不唯一时人工选择，不允许自动猜最大编号。

此外复测上传失败、飞控拒绝、连接中断及模型返回工具调用。
上传失败或飞控拒绝时不能显示已经起飞；连接中断时不能自动认定已落地并生成成功报告。
开发者自动化检查与上述 SITL/实机验收分别记录；没有飞行记录不得标记整体联调通过。

## 复跑开发者检查

在仓库根目录、已配置好的 MSVC 2022 开发环境中编译：

```powershell
cmake --build build --config Debug --parallel 4
```

测试使用 QGC 专用单元测试设置，自动解释默认关闭；新的跟进测试会显式开启并连接本机 HTTP 模拟模型，
不会使用外部模型或向真实飞机发送飞行命令。

```powershell
$env:PATH = "D:\Qt\6.8.3\msvc2022_64\bin;" + $env:PATH
$env:QGC_UNITTEST_OUTPUT = "$PWD\build\test-results-m6-local"
$tests = "AIDiagnosticControllerTest|MissionDraftToolsTest|AIAssistantDockTest|" +
    "FlightTaskServiceTest|MissionPlanSummaryTest|FlightSessionServiceTest|FlightFollowupServiceTest|" +
    "FlightReportBuilderTest|FlightLogAnalysisServiceTest|ParameterManagerTest|MissionPlanningServiceTest|" +
    "MissionUploadServiceTest|MissionReturnSettingsTest|MissionReturnServiceTest|MissionDraftUiTest"
ctest --test-dir build/test -C Debug -R "^($tests)$" --timeout 1200 --output-on-failure
.\services\flight_review\.venv\Scripts\python.exe -m unittest discover -s services/flight_review/tests -v
```

## 本次开发者验证结果（2026-11-13）

- Windows x64、Qt 6.8.3 / MSVC 2022 Debug 构建通过，构建日志为 `build/m6-final-build.log`。
  可运行程序为 `build/Debug/QGroundControl.exe`；本轮未生成完整 Release 安装包。
- 15 组 Qt 回归全部通过，合计 400 项 QtTest 检查（含初始化与清理），无失败、跳过或黑名单项。
  覆盖 AI 对话、任务工具、侧栏、任务许可、航线说明、会话记录、事件跟进、报告、参数、草稿、
  返航设置、上传及地图界面。日志为 `build/m6-regression-tests.log`，
  每组明细在 `build/test-results-m6-regression/`。
- 最后补充了告警原文参与去重，以及 AI 上下文的飞机和连接归属标注；相关 4 组、109 项检查再次通过，
  日志为 `build/m6-final-tests.log`，明细在 `build/test-results-m6-final/`。
  这是上述回归组的复跑，不额外计为 109 项不同用例。
- 本地 Flight Review 后端 7 项 Python 测试通过，日志为 `build/m6-python-tests.log`。
  新增缺失指标回归，验证 GPS、路径或姿态数据缺失时对应指标为不可用，不能用关注点补造测量值。
- 跟进界面在 360、640 像素宽度下通过内容边界断言并完成截图目视检查，
  截图为 `build/test-results-m6-layout/flight-followup-360.png` 与 `flight-followup-640.png`。
  长文本、告警原文和解释使用纯文本显示，内容换行后位于卡片边框内。
- 检查新增及实际修改文件的 UTF-8 无 BOM、变更代码行不超过 120 字符及 `git diff --check`。
  L1/L2 自查覆盖空指针、容器边界、未知值保留、文件/网络失败处理、对象所有权、取消回调、
  跨任务隔离、Doxygen、Allman 及成员命名；没有批量整理无关历史代码。

自动化中的模型请求使用本机 HTTP 模拟端点，验证输入证据、工具隔离、限频、失败和迟到回复处理；
不代表实际模型的解释质量已经验收。至少三趟 PX4 SITL 闭环和实机飞行尚未实测，
不得据此把完整飞行联调标为通过。试用时按上面的验收步骤补充记录。

本轮功能按小步提交：

- `92973b4f7`：绑定飞行关注点与任务和本地报告。
- `0b711a23c`：增加飞行事件跟进与隔离的限频 AI 解释。
- `c648682fd`：关联冻结任务和关注点生成飞后 AI 报告。
- `809ff2960`：保留不同告警并标明跟进上下文归属。
