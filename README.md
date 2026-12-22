# AutoHub

## 1. 简介

**AutoHub** 用于集成管理 **MAA 生态体系软件**（目前已兼容 **MAA**、**MaaEnd**），基于 C++17 与原生 Win32 GUI 构建，单文件 `AutoHub.exe` 即可运行。

- **生态集成**：统一管理 MAA、MaaEnd 等 MAA 生态软件，集中配置、连接与执行任务。
- **统一模拟器管理**：集中探测与管理模拟器实例，无需在各软件间重复配置。
- **一键使用免模拟器安装**：开箱即用，省去繁琐的模拟器安装与环境配置流程。
- **多账号管理**：支持多账号切换、日常状态跟踪与账号参数自动注入。

## 2. 快速开始

### 直接运行

1. 将 `config.example.json` 复制为 `config.json`，按需填写 MAA / MaaEnd 路径及相关配置。
2. 直接运行 `AutoHub.exe`（默认构建产物位于 `build\AutoHub.exe`）。
3. 在界面中完成模拟器/窗口连接与账号选择后，即可一键启动或执行任务。

### 从源码构建（可选）

需要 Windows + MSVC（Visual Studio 2022 或 VS Build Tools），在项目根目录运行：

```bat
build.bat
```

默认生成 Release 版 `build\AutoHub.exe`；如需调试版可运行 `build.bat debug`。
