# 航线启动就绪判断：使用与验收

本阶段将电池、定位、Home 点、任务航线、PX4 任务模式许可和飞控健康结果汇总为“航线启动条件”。检查在本地运行，不依赖模型或 API Key。

## 启动与正常流程

使用现有的 PowerShell 启动方式：

```powershell
$env:PATH = "D:\Qt\6.8.3\msvc2022_64\bin;" + $env:PATH
cd C:\Users\amov_pometheus\Desktop\qgc-ai\build\Debug
.\QGroundControl.exe
```

1. 连接地面上未解锁的 PX4 SITL，等待首次连接及参数加载完成。
2. 在 QGC 规划页面准备普通任务航线，并上传到飞控。验收航线包含起飞、航点和降落或返航动作。
3. 打开“分析工具 → AI 飞行诊断”，查看“本地飞前检查”。连接完成、航线上传完成会触发自动检查；也可点击“重新检查”。
4. 数据收集最长等待 10 秒。展开“查看结果”和各项“证据”，查看原始数值、数据来源及接收时间。
5. 所有项目通过且结果仍有效时，应显示“当前检查项已通过，可以进入航线执行确认”。任何阻塞、未完成、警告或过期结果都会列出原因，且不会进入可确认状态。

默认最低电量为 40%，可以在面板调整。位置及 GPS 定位依据最长有效时间为 5 秒。Home 点使用当前连接内飞控上报的 `HOME_POSITION`，其有效性随连接和内容变化判断，不要求周期性重发。PX4 许可按有效事件报告判断；未知模式组、缺失的事件元数据和失效缓存均保持未完成。

这些是试用规则，尚未覆盖全部飞前项目；整包电压只核查有效正数，尚未设置最低电压门槛。本阶段不会发送解锁、起飞或启动任务命令。聊天中的“执行飞行航线”、人工确认及任务启动将在下一阶段接入。

## 需要验证的变化

- 缺少航线、航线同步中或失败：任务航线未完成。
- GPS 无有效三维定位：定位阻塞；GPS 或飞行器位置缺失、无效或过期：未完成。
- 未收到本次连接的飞控 Home 点：Home 点未完成；Home 改变：旧结果失效。
- 电量低于配置门槛，或飞控明确拒绝任务模式解锁：阻塞。
- 缺少明确起飞或结束动作：警告，暂不能确认执行。
- 重新上传航线（包括相同航线）、修改任务命令参数、改变电量门槛、切换模式、解锁、切换飞机或断线：旧结果失效，原报告保留为历史记录。
- 恢复遥测或修复故障后，需要重新检查，生成新的检查编号。

## 自动化回归

关闭运行中的 QGC 后编译：

```powershell
cmd.exe /d /s /c '""D:\VS\BuildTools\VC\Auxiliary\Build\vcvars64.bat" && cmake --build build --config Debug --parallel 4"'
```

在仓库根目录运行：

```powershell
$env:PATH = "D:\Qt\6.8.3\msvc2022_64\bin;" + $env:PATH
$env:QGC_UNITTEST_OUTPUT = "C:\Users\amov_pometheus\Desktop\qgc-ai\build\test-results-mission-readiness"
ctest --test-dir build/test -C Debug -R '^PreflightCheckTest$' --timeout 180 --output-on-failure
```

QtTest 详情保存在 `build/test-results-mission-readiness/qgc-unittest-PreflightCheckTest.txt`。测试使用 MockLink 和本地事件解析验证判断逻辑；真实 PX4 SITL 的完整界面流程仍需按上面的步骤验收。
