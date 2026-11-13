# AI 配置与 Windows 分发检查

## 默认行为

- 没有已有用户配置时，服务商为 Custom，API URL、模型和 API Key 均为空。
- 用户主动选择服务商预设后，自动填写该服务商的 URL 和模型；不会自动填写 Key。
- 用户自行填写的配置保存在本机用户目录，重启和升级后继续保留。
- 编译、打包不会主动读取开发者的 AI 配置，也不会为了分发清空开发者配置。

## 清空已有配置

打开「应用设置 → AI 助手 → 清空 AI 配置」，点击「清空」并确认。
此操作只清空本机的 AI URL、模型、Key，并将服务商改为 Custom，
不改动连接、飞控参数、航线及飞后分析开关。
如果设置文件无法保存，界面会提示失败；请解决目录权限后重试。

## 打包检查

CMake 配置阶段检查 AI 元数据：连接默认值必须为空，服务商必须为 Custom。
使用 `cmake --install build-release --config Release` 生成 Windows 安装包时，
NSIS 启动前检查 staging 目录，拒绝混入以下文件：

- `QGroundControl*.ini` 及其备份。
- 其他包含 `[AIConsole]` 节的 INI 文件及其备份。

检查失败会停止打包，错误只显示文件位置或字段名，不输出 Key。
`qt.conf` 等正常运行文件可以保留。不要直接把整个开发目录压缩给同事；
手工制作 ZIP 不会执行此检查，应只使用经过检查的部署目录。

检查命令：

```powershell
cmake -DTEST_DIRECTORY=build/ai-configuration-guard -P test/cmake/AIConfigurationGuardTest.cmake
```

## 开发者验证

1. 运行 `AIDiagnosticControllerTest`，验证空默认值、设置页加载、
   清空后的内存与持久化状态，以及重新填写配置后仍可使用。
2. 运行 `AIConfigurationGuardTest`，验证拒绝非空默认值和用户配置，允许正常 Qt 配置。
3. 在没有用过 QGC 的 Windows 用户账户或测试机上安装新包，
   首次打开 AI 设置，核对 URL、模型和 Key 为空。
4. 填写测试配置，退出并重新打开，核对配置保留。
5. 清空 AI 配置，退出并重新打开，核对仍为空，其他设置保持原值。

自动测试使用独立的 QGC 单元测试配置；不代表已在同事电脑上完成验收。

## 本次排查记录

本机 Debug、Release 编译与安装包生成均成功。
AI 控制器测试 91 项通过，侧栏测试和打包检查测试通过。
新安装包解包后，EXE 与本次 Release、staging 文件哈希一致，
实际编译的 URL、模型、Key 默认值为空，服务商为 Custom，包内没有 QGC 用户 INI。
尚未在同事电脑或新的 Windows 用户账户中完成首次安装验收。

2026-11-13 核对了此前生成的 `build-release/QGroundControl-installer.exe`：
包内未发现 QGC 用户 INI 配置，安装包内 EXE 的 AI 连接默认值也为空。
因此，另一台电脑首次使用却出现已有 Key 的来源尚未确定；
本次增加清空入口与分发检查，不将未确定的来源描述为已修复的根因。
