<div align="center">

![鸽屋咕 Logo](docs/logo.png)

# 鸽屋咕 (GeWuGu)

面向《剑网3无界》的 **Sandboxie-Plus** 轻量级原生多开沙盒控制台

![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D4?style=flat-square)
![Core](https://img.shields.io/badge/Core-C%2B%2B17%20%2B%20Win32%20%2B%20WebView2-cfa43a?style=flat-square)
![Dependency](https://img.shields.io/badge/Dependency-Sandboxie--Plus-34b884?style=flat-square)
![License](https://img.shields.io/badge/License-MIT-blue?style=flat-square)

</div>

采用 **C++17 + Win32 + 系统 WebView2** 构建，单文件绿色运行（约 850 KB，无 Python / Node.js 运行时依赖），无需手动打开 Sandboxie-Plus 客户端即可完成沙盒目录规划、模板配置、多开启动与实时资源监控。

---

## 核心特性

- **单文件开箱即用**
  - 前端界面以 Win32 资源形式内嵌于 `鸽屋咕.exe`，运行期无需携带外部网页目录。
  - 首次启动自动生成内置的默认多开模板 `config.json`（含 `{GAME_ROOT}` 目录占位符与 `SeasunGame_*` 启动器版本通配）。
- **静态资源与大缓存零复制**
  - 内置经过实测的《剑网3无界》多开共享策略：核心程序/资源目录只读直通、约 175 GB 的 `zsCache` 禁止迁移、必须独立写入的小缓存强制复制，显著降低多开磁盘占用并避免频繁迁移弹窗。
- **免开沙盒客户端完成全流程配置**
  - 直接读写 `C:\Windows\Sandboxie.ini` 的 `[GlobalSettings] FileRootPath`，自由指定全局沙盒数据存放目录（避免占用 C 盘），修改后自动重载配置生效。
  - 支持配置「启动工具时自动带起 Sandboxie-Plus」与「关闭工具时自动终止沙盒并退出 Sandboxie-Plus」。
- **高度自定义的沙盒管理**
  - 支持单建或批量创建（1～10 个自动递增命名并分配区分边框色）。
  - 3 标签独立配置面板：**基础设置**（边框颜色与样式、窗口标题标识 `BoxNameTitle`、自定义启动程序）、**限制与权限**（迁移超限静默拦截、降权/伪装管理员、断网、禁局域网共享、防截屏、自动清空、防误删保护）、**存储与路径**（单盒独立 `FileRootPath`、独立 `CopyLimitKb`、额外 `Open/Read/ClosedFilePath` 以及单盒 INI 配置节直编）。
- **实时监控与启动器自动清理**
  - 每 3 秒统计各沙盒的运行状态、登录状态、CPU、内存、显存、GPU、磁盘占用与线程数，自动过滤 Sandboxie 内部常驻服务进程，状态判断准确。
  - 内置「自动关闭启动器」守护线程：按父子进程精确匹配，检测到游戏窗口进入登录界面后自动关闭对应沙盒的 `SeasunGame.exe`，不影响游戏客户端运行。

---

## 前置依赖与下载

使用本工具前，请确保系统已安装以下运行环境：

1. **Sandboxie-Plus**（必需，推荐 `v1.19.1` 及以上版本）
   - GitHub 官方发布页（推荐）：https://github.com/sandboxie-plus/Sandboxie/releases
   - Sandboxie-Plus 官网下载：https://sandboxie-plus.com/downloads/
2. **Microsoft Edge WebView2 Runtime**（Windows 11 默认内置；Windows 10 若缺失请安装）
   - 微软官方下载（常青版独立安装程序）：https://developer.microsoft.com/microsoft-edge/webview2/

---

## 快速上手

1. 从本仓库 **Releases** 页面下载 `GeWuGu-win64.zip` 并解压出 `鸽屋咕.exe`，放到任意常规目录（如 `D:\Tools\GeWuGu\`，建议不要放在只读目录或系统临时目录）。
2. 双击运行 `鸽屋咕.exe`，程序将在同级目录自动生成默认 `config.json`。
3. 进入 **配置与日志 → 安装与路径**：
   - 确认或浏览选择 **Sandboxie 目录**（如 `D:\Sandboxie-Plus`）、**游戏安装目录**（如 `D:\SeasunGame`）以及 **沙盒数据目录**（推荐设为非 C 盘路径，如 `D:\Sandboxie-Plus\sandbox`）。
   - 路径选择后自动保存，沙盒数据目录会自动同步写入 `Sandboxie.ini` 并重载。
   - 确认下方环境检测标签（`SbieIni.exe` / `Start.exe` / `SandMan.exe` / `SeasunGame.exe`）均为绿色 `✓`。
4. 回到 **沙盒管理**，点击右侧 **新建沙盒**（可一次批量创建多个，如 `JX3_1`、`JX3_2`）。
5. 点击右侧 **一键启动** 即可同时拉起多个游戏实例；如需登录后自动关掉启动器窗口，打开 **自动关闭启动器** 开关即可。

---

## 默认多开路径策略说明

程序内置的默认规则针对《剑网3无界》实测整理，可在 **模板管理** 中自由可视化增删或编辑文本模板：

| Sandboxie 规则 | 默认路径 / 值 | 作用说明 |
|---|---|---|
| `ReadFilePath` | `{GAME_ROOT}\Game\JX3_WJ\bin\vk_mb\bin64_m\*`<br>`{GAME_ROOT}\Game\JX3_WJ\Pakv4\*`<br>`{GAME_ROOT}\Game\JX3_WJ\GameInfo.dat` | 静态资源只读直通，不复制到沙盒、禁止写入 |
| `DontCopy` | `{GAME_ROOT}\Game\JX3_WJ\bin\vk_mb\zsCache\*` | 阻止约 175 GB 大缓存迁移进沙盒，实现多盒共享 |
| `CopyAlways` | `{GAME_ROOT}\Game\JX3_WJ\bin\vk_mb\cache\mb_engine\*`<br>`{GAME_ROOT}\Game\JX3_WJ\bin\vk_mb\temp\*`<br>`{GAME_ROOT}\SeasunGame_*\Cache\WebCacheEx\*` | 强制复制每盒独立写入的小缓存，消除迁移弹窗；通配符自动适配启动器版本更新 |
| `CopyLimitKb` | `1024` | 超过 1 MB 的宿主文件禁止迁移，兜底防止大文件被意外复制 |
| `BoxNameTitle` | `y` | 窗口标题嵌入沙盒名称（如 `[JX3_1] 剑网3无界 - ...`），便于多开辨识 |

> 说明：游戏本地配置（如 `config.ini`）走 Sandboxie 默认的 Copy-on-Write 机制（读时透传宿主、写时复制到沙盒），请勿对其配置 `WriteFilePath`，否则会导致沙盒内隐藏真实配置文件而初始化失败。
>
> 更多原理解析、排错实录、目录取舍依据与命令行手动复现方法，请参阅完整实践文档：[docs/multi-instance-guide.md](docs/multi-instance-guide.md)。

---

## 从源码构建

### 构建环境
- Windows 10 / 11 (x64)
- Visual Studio 2022 / 2026（含「使用 C++ 的桌面开发」工作负载与 Windows SDK）
- WebView2 Native SDK（首次执行 `cpp\build.bat` 时自动从微软官方 NuGet 拉取，需联网）

### 编译与测试

构建脚本会自动通过 `vswhere.exe` 检测本机 Visual Studio（或直接复用已打开的 VS Developer Command Prompt）：

1. 运行 C++ 单元测试与集成测试：
   ```bat
   cpp\test.bat
   ```
2. 编译单文件可执行程序（自动将 `web/index.html` 与 `cpp/src/app.ico` 打包进 `鸽屋咕.exe`）：
   ```bat
   cpp\build.bat
   ```

---

## 项目结构

```text
.
├── cpp/
│   ├── src/
│   │   ├── main.cpp        # Win32 窗口宿主、WebView2 初始化、异步 RPC 调度
│   │   ├── engine.h / .cpp # Sandboxie 控制引擎、资源监控、启动器守护线程
│   │   ├── json.h          # 轻量 UTF-8 JSON 解析与序列化
│   │   ├── app.rc          # Win32 资源脚本（嵌入前端 HTML 与应用图标）
│   │   └── app.ico         # 多分辨率应用图标
│   ├── tests/
│   │   └── test_engine.cpp # C++ 单元测试与集成测试
│   ├── build.bat           # 一键构建脚本（自动拉取 WebView2 SDK）
│   └── test.bat            # 一键测试脚本
├── docs/
│   ├── logo.png            # 项目图标（README 展示用）
│   └── multi-instance-guide.md # 多开原理、路径策略与排错实践指南
├── web/
│   └── index.html          # 前端单页界面源码（编译时内嵌进 exe）
├── .gitignore
├── LICENSE
└── README.md
```

---

## 常见问题

**Q：修改整份 `Sandboxie.ini` 时提示权限不足？**  
A：`C:\Windows\Sandboxie.ini` 位于系统目录，整文件覆写需要管理员权限；若仅调整单个沙盒，请在 **沙盒管理 → 修改沙盒 → 存储与路径 → 配置文件 (INI)** 中保存，程序会通过 `SbieIni.exe` 经由 `SbieSvc` 服务写入，普通用户权限即可生效。

**Q：为什么不要把 `鸽屋咕.exe` 放在受限/低完整性目录里运行？**  
A：若可执行文件继承了 NTFS `Low Mandatory Level` 标签，Windows 会以低完整性级别启动进程，导致无法调用系统资源管理器打开文件夹。将 `鸽屋咕.exe` 放到普通用户目录（如桌面或 D 盘工具目录）即可正常运行。

**Q：如何恢复之前的 Sandboxie 配置？**  
A：修改全局配置前建议自行备份 `C:\Windows\Sandboxie.ini`；如需还原，将备份文件覆盖回 `C:\Windows\Sandboxie.ini` 后在 Sandboxie-Plus 中重新加载配置即可。

---

## 开源许可与免责声明

本项目基于 [MIT License](LICENSE) 开源。

本工具仅为 Sandboxie-Plus 的图形化配置与多开辅助管理工具，不修改游戏客户端内存或文件，不提供任何自动化脚本或外挂功能。请使用者自觉遵守《剑网3无界》用户协议及 Sandboxie-Plus 许可协议，因不当使用产生的后果由使用者自行承担。
