# 《剑网3无界》Sandboxie-Plus 多开实践指南

本文档系统整理了《剑网3无界》使用 Sandboxie-Plus 实现稳定多开的核心原理、资源目录共享与隔离策略、排错复盘以及自动清理启动器的实现机制，供开源用户参考和按需定制规则。

---

## 1. 为什么选择 Sandboxie-Plus

实现 PC 端多开通常有两类思路：修改游戏客户端（内存/互斥体补丁）或系统层隔离。选择 **Sandboxie-Plus** 的核心原因在于：

1. **零侵入、不修改游戏文件**：不注入业务代码、不修改游戏内存，不破坏客户端完整性校验。
2. **原生命名空间隔离**：每个沙盒拥有独立的注册表视图、对象命名空间与 IPC 通道，游戏客户端的单实例互斥体（Mutex）被自然隔离在各自沙盒内，不同沙盒可并行启动多个 `JX3ClientX3DX64.exe`。
3. **细粒度文件系统策略**：支持对不同目录分别配置“只读直通”“禁止迁移”“强制独立写”和“默认写时复制（Copy-on-Write）”，在多开的同时把单盒磁盘占用压到最低（实测单盒约 500 MB 左右，而不是每盒复制上百 GB 游戏文件）。

---

## 2. Sandboxie-Plus 五种文件规则语义

理解以下 5 个官方配置项的区别，是正确配置多开的前提：

| 配置项 | 行为语义 | 适用场景 |
|---|---|---|
| `ReadFilePath` | 不沙盒化该路径，直接读取宿主文件，**禁止写入**（只读直通，零复制） | 永不写入的静态程序与游戏资源包 |
| `DontCopy` | 阻止大文件迁移进沙盒；当进程以“写方式”打开宿主文件时，按默认策略降级为只读打开（零复制） | 会被游戏以写方式映射/加锁、但实际不需要每盒独立写入的超大缓存 |
| `CopyAlways` | 强制将命中路径复制到沙盒内独立写入，且不弹 `SBIE2102` 迁移提示 | 体积很小、但运行期必须每盒独立写回的临时/渲染缓存 |
| `CopyLimitKb` | 超过指定阈值（KB）的宿主文件默认禁止迁移，作为全局兜底防止意外复制大文件 | 设为 `1024`（1 MB）兜底拦截未知大文件 |
| `WriteFilePath` | 对沙盒**隐藏宿主真实文件**，仅允许在沙盒内新建 | **慎用**：对配置文件使用会导致游戏读不到宿主原有配置而初始化失败 |

> **关键认知**：未配置上述规则的普通小文件（如 `config.ini` 等配置文件），Sandboxie 默认走 **Copy-on-Write（写时复制）**——读取时直接透传宿主文件，写入时自动复制一份进沙盒独立保存，天然满足“读共享、写隔离”。

---

## 3. 路径策略详解：排除哪些、放行哪些

以下路径均以 `{GAME_ROOT}` 表示游戏安装根目录（例如 `D:\SeasunGame`）：

### 3.1 只读直通（`ReadFilePath` — 共享、零复制）

```ini
ReadFilePath = {GAME_ROOT}\Game\JX3_WJ\bin\vk_mb\bin64_m\*
ReadFilePath = {GAME_ROOT}\Game\JX3_WJ\Pakv4\*
ReadFilePath = {GAME_ROOT}\Game\JX3_WJ\GameInfo.dat
```

- `bin64_m\*`：客户端可执行文件（含 `JX3ClientX3DX64.exe`）与 50+ 个依赖 DLL，运行期只读不写。
- `Pakv4\*`、`GameInfo.dat`：核心游戏资源包与版本索引文件，体积极大且纯只读。
- 设为 `ReadFilePath` 后，多个沙盒直接共享宿主磁盘上的静态资源，DLL/EXE 复制量为 0。

### 3.2 禁止迁移（`DontCopy` — 175 GB 大缓存共享、零复制）

```ini
DontCopy = {GAME_ROOT}\Game\JX3_WJ\bin\vk_mb\zsCache\*
```

- `zsCache` 目录下包含多个超大 `.dat` 缓存文件（总计约 175 GB）。
- **排错实录（重要）**：
  - 游戏启动时会以“写方式”（内存映射/文件锁）打开 `zsCache` 中的 `.dat` 文件。
  - 若不加任何规则，Sandboxie 会触发默认 Copy-on-Write，将每个 `.dat` 全量复制到沙盒（单盒磁盘暴涨至数十甚至上百 GB）。
  - 若误将 `zsCache` 设为 `WriteFilePath`，沙盒会隐藏真实缓存，导致游戏卡在“游戏初始化失败，请重启尝试（资源更新 0.0%）”。
  - **正确解法**：使用 `DontCopy` 阻止迁移并允许降级只读打开，配合 `CopyLimitKb=1024` 兜底，实测沙盒内 `zsCache` 占用接近 0 MB，且多个客户端均可顺利进入登录界面。

### 3.3 强制独立写（`CopyAlways` — 小体积热写缓存放行）

```ini
CopyAlways = {GAME_ROOT}\Game\JX3_WJ\bin\vk_mb\cache\mb_engine\*
CopyAlways = {GAME_ROOT}\Game\JX3_WJ\bin\vk_mb\temp\*
CopyAlways = {GAME_ROOT}\SeasunGame_*\Cache\WebCacheEx\*
```

- 这三类目录体积极小（数 MB 级），但运行期会被引擎或启动器 CEF 内核频繁写回，每个沙盒必须独立持有；通过 `CopyAlways` 显式放行，避免运行期反复弹出 `SBIE2102` 文件迁移确认框。
- **不要对整个 `cache\*` 设 `CopyAlways`**：`cache` 目录下还包含约 500 MB 的静态资源缓存（如 `item_m` / `mui_m` / `npc_m` 等），只需针对真正会写入的 `cache\mb_engine\*`。
- **启动器版本号通配**：启动器更新时目录名（如 `SeasunGame_2.0.0.567`）会变化，使用 `SeasunGame_*` 通配符即可自动兼容后续版本。

### 3.4 走默认 Copy-on-Write（不写死规则）

- 游戏配置类文件（如 `config.ini`、`user_settings.ini` 等）保持默认策略：初次读取复用宿主配置，各沙盒改动只保存在对应沙盒内部，互不干扰。

---

## 4. 多开辨识与窗口管理

### 4.1 窗口标题嵌入沙盒名

```ini
BoxNameTitle = y
BorderColor  = #FF8C00,ttl
```

- `BoxNameTitle=y` 会将游戏窗口标题自动标记为 `[#] [JX3_1] 剑网3无界 - 区服名 [#]`，多开切窗时一眼可区分账号。
- 配合不同沙盒的 `BorderColor`（支持仅标题栏 `,ttl` / 完整边框 / 隐藏 `,off`），视觉辨识度更高。

### 4.2 自动关闭启动器原理

启动器 `SeasunGame.exe` 原生仅支持启动后最小化，没有“进入游戏后自动退出”选项。经实测验证：

1. **进程独立性**：游戏进入登录界面后关闭 `SeasunGame.exe`，`JX3ClientX3DX64.exe` 仍正常存活。
2. **精准父子匹配**：每个 `JX3ClientX3DX64.exe` 的 `ParentProcessId` 均精确对应拉起它的那个 `SeasunGame.exe`，据此可做到精准关闭对应沙盒的启动器，绝不误杀其他沙盒。
3. **标题状态信号**：相较固定延时，监测窗口标题变化更可靠：
   - 加载中：`[#] [JX3_1] 剑网3无界 [#]`
   - 登录就绪：`[#] [JX3_1] 剑网3无界 - <服务器> @ <区服> [#]`
   - 共同特征为标题中出现 `"剑网3无界 -"`；检测到该特征后再缓冲 3 秒（避开过渡态），随后结束其父进程 `SeasunGame.exe`。

---

## 5. 命令行手动复现参考

如果不使用图形界面，也可以通过 Sandboxie-Plus 自带的 `SbieIni.exe` / `Start.exe` 手动配置：

```bat
set SBIE=D:\Sandboxie-Plus\SbieIni.exe

:: 可选：将全局沙盒数据目录迁移到非 C 盘
%SBIE% set GlobalSettings FileRootPath "D:\Sandboxie-Plus\sandbox\%%SANDBOX%%"

:: 创建沙盒并写入基础项
%SBIE% set JX3_1 Enabled y
%SBIE% set JX3_1 ConfigLevel 10
%SBIE% set JX3_1 BoxNameTitle y
%SBIE% set JX3_1 BorderColor "#FF8C00,ttl"
%SBIE% set JX3_1 CopyLimitKb 1024

:: 静态资源只读直通
%SBIE% append JX3_1 ReadFilePath "D:\SeasunGame\Game\JX3_WJ\bin\vk_mb\bin64_m\*"
%SBIE% append JX3_1 ReadFilePath "D:\SeasunGame\Game\JX3_WJ\Pakv4\*"
%SBIE% append JX3_1 ReadFilePath "D:\SeasunGame\Game\JX3_WJ\GameInfo.dat"

:: 大缓存禁止迁移
%SBIE% append JX3_1 DontCopy "D:\SeasunGame\Game\JX3_WJ\bin\vk_mb\zsCache\*"

:: 独立小缓存强制复制
%SBIE% append JX3_1 CopyAlways "D:\SeasunGame\Game\JX3_WJ\bin\vk_mb\cache\mb_engine\*"
%SBIE% append JX3_1 CopyAlways "D:\SeasunGame\Game\JX3_WJ\bin\vk_mb\temp\*"
%SBIE% append JX3_1 CopyAlways "D:\SeasunGame\SeasunGame_*\Cache\WebCacheEx\*"

:: 在沙盒内启动启动器
D:\Sandboxie-Plus\Start.exe /box:JX3_1 "D:\SeasunGame\SeasunGame.exe"
```

---

## 6. 常见排错速查

- **提示“游戏已在运行” / 单实例冲突**：确认两个客户端分别通过 `/box:JX3_1`、`/box:JX3_2` 启动，不要在宿主机直接双击运行游戏本体。
- **游戏卡在“初始化失败”**：检查是否误将 `zsCache` 或配置文件目录加入了 `WriteFilePath`；`zsCache` 应使用 `DontCopy`，配置文件留空走默认 Copy-on-Write。
- **沙盒目录占用异常增大**：检查 `ReadFilePath` 与 `DontCopy` 路径是否与实际游戏安装目录一致；开启 `CopyLimitKb=1024` 可有效拦截大文件意外迁移。
- **修改 `Sandboxie.ini` 后未生效**：在「鸽屋咕」中保存时已自动触发 `Start.exe /reload`；如手动编辑了文件，请在 Sandboxie-Plus 中执行重新加载配置。
