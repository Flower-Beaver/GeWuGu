# 更新日志 (Changelog)

## v1.1.0

### 性能与空间优化（基于 Sandboxie-Plus 免费核心规则与原生 Win32 API）
- **共享宿主机显卡着色器缓存（`OpenFilePath`）**：默认模板新增 `%Local AppData%\NVIDIA\DXCache\*`、`GLCache\*`、`AMD\DxCache\*`、`VkCache\*`、`D3DSCache\*` 直通共享，消除新沙盒首次切图重复编译着色器的卡顿，并减少每盒约 370 MB 冗余空间。
- **禁止复制 Windows 签名校验库（`DontCopy`）**：默认模板新增 `C:\Windows\System32\CatRoot2\*`，避免每盒重复复制约 142 MB 的 `catdb` 数据库并消除启动期 I/O 停顿。
- **防沙盒内误点更新（`ReadFilePath`）**：默认模板新增 `{GAME_ROOT}\Game\JX3_WJ\Temp\update\*.patch*` 只读直通，在保留启动器正常版本校验的同时拦截 `.patch` 补丁包写入沙盒；配合以上策略，实测单盒常驻空间可由 ~530 MB 压降至 ~15–20 MB。
- **新增「副号调度优化」开关**：可在新建/修改沙盒 →「限制与权限」中按盒开启，运行期自动将对应沙盒的 `JX3ClientX3DX64.exe` 设为 `BelowNormal` 优先级并绑定到系统后半有效 CPU 核心（如双 CCD 架构的第二 CCD），优先保障主号流畅度；关闭开关后自动恢复。

### 交互与发布体验改进
- **移除「启动工具时自动带起沙盒」**：日常多开直接依托 `SbieSvc` 服务与 `SbieDrv` 驱动运行，无需开启 `SandMan.exe` 界面，减少额外轮询与内存占用。
- **「关闭工具时自动关闭沙盒」增加 3 秒延时**：窗口关闭时先立即释放 WebView2，再于 3 秒后执行 `Start.exe /terminate_all` 清理残留沙盒进程。
- **模板编辑器与配置摘要补全**：可视化配置、模板文本编辑器、单盒 INI 预览与配置摘要均已完整支持 `OpenFilePath`。
- **Release 打包升级**：压缩包命名带上版本号（`GeWuGu-v1.1.0-win64.zip`），内置 `鸽屋咕.exe`、`README.md`、`LICENSE` 与当版 `RELEASE_NOTES.md`。

### 许可协议与文档
- **许可协议变更为 MIT-NC（MIT 非商业许可协议）**：允许个人学习、研究、修改与非商业分发，禁止未经授权的商业使用、倒卖或收费打包。
- `README.md` 新增程序主界面预览图，同步完善 `docs/multi-instance-guide.md`。

### 升级提示（从 v1.0.0 升级）
- 若希望旧版 `config.json` 应用新增规则，删除程序同目录的旧 `config.json` 后重启程序即可自动重新生成完整默认模板（或前往「模板管理」手动补充后保存）。
- 遇到游戏版本更新时，请先关闭全部沙盒游戏，在宿主机完成本体更新后再进入沙盒多开。

---

## v1.0.0

- 首个正式发布版本：采用 C++17 + Win32 + 系统 WebView2 构建单文件原生多开控制台 `鸽屋咕.exe`。
- 支持免开沙盒客户端完成 Sandboxie 全局/单盒路径配置、模板管理、批量建盒、一键启动、自动关闭启动器、自适应实时资源监控、原生窗口置顶与新手引导。
