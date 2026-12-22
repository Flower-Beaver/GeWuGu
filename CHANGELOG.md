# 更新日志 (Changelog)

## v1.1.1

### Bug 修复
- **修复新沙盒打开启动器一直转圈加载的问题**：启动器每次启动会向 `Temp\update\autoupdateentry.txt.mt<hash>` 写入约 81 KB 的版本校验清单；将默认只读直通规则从 `{GAME_ROOT}\Game\JX3_WJ\Temp\update\*` 精准收窄为 `{GAME_ROOT}\Game\JX3_WJ\Temp\update\*.patch*`，在放行正常版本校验的同时继续阻止误点更新下载 `.patch` 补丁包。

### 发布流程改进
- **Release 压缩包带上版本号与完整文档**：GitHub Actions 打包产物更名为 `GeWuGu-<版本号>-win64.zip`，压缩包内同时附带 `鸽屋咕.exe`、`README.md`、`LICENSE` 与当前版本的 `RELEASE_NOTES.md`，并自动同步为 GitHub Release 发布说明。

### 升级提示
- 若从 `v1.1.0` 升级且本地已生成旧 `config.json`，请前往「模板管理」将 `Temp\update\*` 修改为 `Temp\update\*.patch*`（或删除旧 `config.json` 后重启程序重新生成），并对已受影响的沙盒点击「修改沙盒」保存应用。

---

## v1.1.0

### 性能与空间优化（100% 基于 Sandboxie-Plus 免费规则与原生 Win32 API）
- **共享宿主机显卡着色器缓存（`OpenFilePath`）**：默认模板新增 `%Local AppData%\NVIDIA\DXCache\*`、`GLCache\*`、`AMD\DxCache\*`、`VkCache\*`、`D3DSCache\*`，消除新沙盒首次切图重复编译着色器的卡顿，每盒省去约 370 MB 冗余缓存。
- **禁止复制 Windows 签名校验库（`DontCopy`）**：默认模板新增 `C:\Windows\System32\CatRoot2\*`，避免每盒重复复制约 142 MB 的 `catdb` 数据库并消除启动期 I/O 停顿。
- **防沙盒内误点更新（`ReadFilePath`）**：拦截补丁包写入沙盒，实测单盒常驻空间可由 ~530 MB 压降至 ~15–20 MB。
- **新增「副号调度优化」开关**：可在新建/修改沙盒 →「限制与权限」按盒开启，运行期自动将对应沙盒的 `JX3ClientX3DX64.exe` 设为 `BelowNormal` 优先级并绑定到系统后半有效 CPU 核心，优先保障主号流畅度。

### 交互与稳定性改进
- 移除「启动工具时自动带起沙盒」，日常多开直接依托 `SbieSvc` / `SbieDrv` 运行，无需开启 `SandMan.exe`。
- 「关闭工具时自动关闭沙盒」增加 3 秒延时，退出时先释放 WebView2 再清理全部残留沙盒进程。
- 模板可视化编辑器、模板文本编辑器、单盒 INI 预览与配置摘要全面支持 `OpenFilePath`。

### 许可协议与文档
- 许可协议变更为 **MIT-NC（MIT 非商业许可协议）**。
- `README.md` 新增程序主界面预览图，同步完善 `docs/multi-instance-guide.md`。

---

## v1.0.0

- 首个正式发布版本：采用 C++17 + Win32 + 系统 WebView2 构建单文件原生多开控制台 `鸽屋咕.exe`。
- 支持免开沙盒客户端完成 Sandboxie 全局/单盒路径配置、模板管理、批量建盒、一键启动、自动关闭启动器、自适应实时资源监控、原生窗口置顶与新手引导。
