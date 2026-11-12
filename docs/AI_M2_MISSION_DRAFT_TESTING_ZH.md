# M2 航线草稿：使用与验收

更新：2026-11-12。已实现并通过 Debug 构建、本地服务测试、显示窗口的界面测试及相关回归。
本阶段尚未完成 PX4 SITL 上传/飞行与真实飞机验收。

本阶段建立独立的本地航线草稿，并将有效草稿交给 QGC 原有规划编辑器。
自然语言创建、修改草稿属于 M3；本阶段先用确定的坐标输入验证任务生成过程。

## 支持范围

- 普通 PX4 多旋翼任务：实际调速指令、明确起飞、1～50 个普通航点、返航或在最后一个航点处降落。
- 坐标为 WGS84，经纬度分别填写。起飞高度和航点高度相对 Home，单位米；速度单位米/秒。
- 本功能输入范围：起飞及航点高度 1～500 米；任务速度 0.5～20 米/秒。
  这些是本功能的输入边界，不表示对地形、障碍物或整条航线安全的评估。
- 起点可以明确填写经纬度及海拔，也可以在已连接 PX4 多旋翼且 Home 数据有效时读取。
  Home 在生成时记录为固定的草稿起点，遥测浮动不会持续改写草稿。
- 降落动作使用最后一个航点的经纬度，降落目标高度也必须明确填写，仍为相对 Home 高度。
- 指定返航高度会保留为“尚未应用”的要求。本阶段不写入飞控参数，带此要求的草稿不能应用。
  如决定使用当前飞控返航设置，应明确移除该要求后重新生成草稿。返航设置写入与核实安排在 M5。

## 草稿契约

应用级 `MissionPlanningService` 保存最后一份有效草稿；包含 `draftId`、`revision`、
`contentHash`、归一化 `mission`、`pendingRequirements` 及校验结果。
同样内容的重复生成保持当前编号和版本；对已有草稿的完整替换需要匹配编号和版本。
旧版本请求、无效输入不会替换有效草稿。

示例输入：

```json
{
  "coordinate_frame": "WGS84",
  "altitude_reference": "relative_home",
  "origin": "explicit",
  "origin_coordinate": {
    "latitude": 47.397742,
    "longitude": 8.545594,
    "altitude_amsl_m": 488
  },
  "takeoff_altitude_m": 30,
  "default_altitude_m": 30,
  "mission_speed_m_s": 5,
  "waypoints": [
    {"name": "A", "latitude": 47.3978, "longitude": 8.5461},
    {"name": "B", "latitude": 47.3980, "longitude": 8.5465},
    {"name": "C", "latitude": 47.3976, "longitude": 8.5468}
  ],
  "end_action": "return_to_launch"
}
```

单个航点可提供 `altitude_m` 覆盖统一高度；归一化结果补齐每个航点的稳定 `id` 和实际高度。
`origin: "vehicle_home"` 会在生成时读取飞机 Home，此时不应再传 `origin_coordinate`。
不支持的字段会报错，不会静默忽略。

## 界面操作步骤

1. 使用原来的方式启动 `build/Debug/QGroundControl.exe`，进入“规划”页。
2. 点击右侧“航线草稿 / 坐标规划”。选择“读取规划起点”或“读取飞机 Home”，也可手动填写
   起点纬度、经度和海拔。读取到的无效数据会提示补齐。
3. 填写起飞高度、统一高度和速度，按顺序增加 A/B/C 航点，输入各自经纬度。
   单个航点的高度留空时使用统一高度；填入数值时覆盖该航点高度。
4. 选择“最后返航”或“在最后一个航点处降落”。返航高度要求可留空，表示使用当前飞控返航设置；
   填写后会标为尚未应用并限制为预览。选择降落时填写相对 Home 的降落目标高度。
5. 点击“生成 / 更新草稿预览”。地图上的青色线与“草稿”标记表示隔离草稿，原计划仍保留。
   任务详情列出实际高度、速度、顺序和结束动作。输入再次变化后，必须重新生成预览才能应用。
6. 点击“应用到规划”，阅读替换提示并明确确认。如果需要保留原航线，取消此确认并先保存原航线。
   取消确认仍保留草稿；点击“取消草稿”则删除预览并保留原计划，点击“返回航点编辑”继续编辑原航线。
7. 确认应用后回到 QGC 原有航点编辑器。可继续拖动航点、修改高度、另存为 `.plan`，
   也可使用原有人工上传入口。应用不会自动上传，起飞仍使用 M1 的人工授权流程。

草稿在当前 QGC 进程中保留，收起面板或切换页面不会上传或执行；本阶段不保存未应用草稿的退出恢复文件。
应用后会清除原文件路径，保存新航线时请另存文件；围栏和集结点继续属于当前规划。

## 验收目标

1. 在已有未保存航线的情况下生成 A/B/C 草稿；地图和任务详情与输入一致，原航线保持不变。
2. 取消草稿后继续编辑原航线；原航线内容和未保存状态保持不变。
3. 生成带不同航点高度的任务；任务实际包含一次初始调速、起飞、按顺序排列的航点和正确结束动作。
4. 应用草稿时明确确认替换已有航线；确认期间规划内容变化时拒绝使用旧确认。
5. 应用后继续用原有航点编辑器拖动、修改高度，并保存为 `.plan`。重新加载后逐项核对命令、
   参数、高度参考和起点。原有围栏及集结点不因替换航线而丢失。
6. 输入无效经纬度、空值、非有限数、错误坐标系、错误高度参考、重复标识及不支持命令；
   确认原计划与上一份有效草稿不变。
7. 输入返航高度 50 米；确认显示待完成要求且不能应用，不出现“已设置返航高度”的说明。
8. 创建、预览、修改和取消草稿都不上传、不解锁、不启动任务。原有人工上传及 M1 起飞流程独立使用。

## 开发验证记录

2026-11-12，Windows / MSVC 2022 / Qt 6.8.3，Debug 构建通过。
本次自动化共 80 项检查通过、0 失败（QtTest 统计包含初始化和清理项）：

- `MissionPlanningServiceTest`：37 项。覆盖输入边界、草稿版本、无效修改保留原内容、实际任务速度与高度、
  降落动作、`.plan` 保存重载、原文件保护、围栏和集结点保留、确认失效与取消。
  MockLink 验证使用有效飞机 Home 创建并应用草稿后，没有任务上传、解锁、模式切换或起飞请求。
- `MissionDraftUiTest`：6 项。实际显示 Qt Quick 窗口，验证坐标输入、更新与错误反馈、待完成返航要求、
  地图线段与标记、主窗口中鼠标点击应用及确认、应用后原生航点显示、草稿标记清理。
  隔离组件使用无网络瓦片的地图插件验证几何，主窗口用例使用实际 QGC 地图。
- `AIAssistantDockTest`：5 项；`MissionPlanSummaryTest`：10 项；`MissionControllerTest`：8 项；
  `PlanMasterControllerTest`：5 项；`SpeedSectionTest`：9 项。用于验证原 AI 侧栏、任务说明、
  航线编辑、规划控制器与速度设置未发生相关回归。
- 本次新增及修改代码通过 UTF-8 无 BOM、修改行宽、`git diff --check` 和适用 L1/L2 自查。

最终报告保存在本机 `build` 目录下（不提交生成文件）：

- 服务测试：`build/test-results-m2-application-recheck/qgc-unittest-MissionPlanningServiceTest.txt`。
- 界面测试：`build/test-results-m2-ui-verified/qgc-unittest-MissionDraftUiTest.txt`。
- 相关回归：`build/test-results-m2-regression/qgc-unittest-*.txt`。
- 已人工检查界面截图：`build/test-results-m2-ui-verified/m2-draft-map.png`、
  `m2-application-confirmation.png`、`m2-applied-plan.png`。

重新运行本阶段及相关测试，可在仓库根目录执行：

```powershell
$env:PATH = "D:\Qt\6.8.3\msvc2022_64\bin;" + $env:PATH
$env:QGC_UNITTEST_OUTPUT = "$PWD\build\test-results-m2-local"
$m2Suites = '^(MissionPlanningServiceTest|MissionDraftUiTest|AIAssistantDockTest|' +
    'MissionPlanSummaryTest|MissionControllerTest|PlanMasterControllerTest|SpeedSectionTest)$'
ctest --test-dir build/test -C Debug -R $m2Suites --timeout 1200 --output-on-failure
```

界面测试需要可显示的桌面。首次使用请按前文步骤先验收本地草稿，之后再连接 PX4 SITL 使用原有上传入口；
自然语言创建/修改、上传回读核实、返航参数写入分别属于 M3、M4、M5，尚未作为本阶段成果交付。

## 阶段提交

- `f991a6881`：`feat(mission): 增加独立航线草稿模型与输入校验`。
- `57dce4504`：`feat(mission): 使用原生任务项生成可保存的隔离航线草稿`。
- `cbb8bc2f5`：`feat(mission): 增加草稿地图预览与人工应用到规划`。
