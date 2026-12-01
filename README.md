# Luminol-S5D-Genuine-UI — 松下 LUMIX DC-S5D / DC-S5 原厂观感菜单与纯内存多语言解锁固件

> 本仓库是 [`LumiMod/Luminol`](https://github.com/LumiMod/Luminol)（MIT 协议）的衍生定制分支，重点面向 **欧版 / 美版松下 LUMIX DC-S5D / DC-S5（官方固件 V2.90，`S5D__V29.bin` / `S5___V29.bin` SHA-256 逐字节一致）**，在完整保留 Luminol 热插拔底座与全部插件生态的基础上，围绕两条解耦主线深度打磨：
>
> 1. **1:1 原厂松下观感 UI（`S5_DK.BIN`）**：基于 `pvc03v` 实机 `20_osdover.bin` FDL 矢量字库与 GDB 逆向逐像素校准的原生菜单体系。
> 2. **纯 RAM 零 EEPROM 多语言解锁（独立插件 `cn_lang.s5p`）**：不触碰机身 EEPROM / NAND，一键为欧版/美版机身解锁原生简体中文、繁体中文与日语菜单，拔卡即 100% 恢复原厂。

你只需刷入一次轻量级防变砖底座，之后核心 UI 与所有功能都运行在 **SD 卡上的独立模块与 `.s5p` 插件** 中——日常升级或增删功能无需再次刷机，**拔掉 SD 卡立即 100% 回到原厂系统**。

---

## 本分支核心定制亮点

### 1. 1:1 松下原厂观感菜单（`S5 Sub-Page` & `S5 Main`）
通过本地 `pvc03v` 全启动链仿真与 GDB 实测松下 `05_postboot1` 官方 OSD 文本管线（`720×480` 逻辑坐标系 × `4/3` OpenVG 矩阵缩放），完成与真机 `S5D__V29.bin` **0–1 px 误差级对齐**：
- **原厂子页面体系（`S5 Sub-Page`，默认主题）**：1:1 复刻官方 `Power Save Mode` 视觉规范——纯黑底、6 行斑马纹列表、`#468CFF` Setup 蓝标题、`#FFB316` 琥珀高亮条、开放式顶部 `↩` U 形触摸返回角标，首页 6 大模块零分页溢出（`Real-Time LUT`、`Date Stamp & Perf`、`Video Unlock`、`Language Unlock`、`Plugin List`、`System Setup`）。
- **原厂三区主菜单主题（`S5 Main`）**：内置可切换的官方红/蓝/紫/绿 4 色分类侧栏与 L 形焦点框（可在 `System Setup -> UI Style` 中实时切换 `S5 Sub-Page` / `S5 Main` / `Minimal`）。
- **右侧选项抽屉 & 15 段竖直琥珀量条**：复刻官方 `Sleep Mode` 右侧抽屉（80% 左侧压暗遮罩 + `5px #323232` 竖线 + 实时预览与取消回滚），以及官方 `Headphone Volume` 15 段竖直琥珀量条（大号数字、`%` / `LEVEL` 紧贴基线对齐、刻度标签与锐角 V 形折线箭头，供 `LUT Strength` 与 `Opacity` 共用）。
- **原厂级 `DISP.` 锚定说明气泡 & 确认弹窗**：按机身 `DISP.` 键弹出无全屏遮罩的 `603×284` 锚定说明框（`3px #BEBEBE` 边框 + 右下 `[DISP. ×]` 徽标，底部行自动向上翻转，上下键自动关闭并移动焦点）；确认操作采用官方 `Reset` 风格纯黑 `3px #DCDCDC` 弹窗。
- **欧版原厂英文零缺字**：全套核心菜单与插件均采用官方松下英文术语，100% 覆盖欧版 S5D 常驻 `05_postboot1` FDL 矢量字库（零外部 TTF 依赖）。

### 2. 纯 RAM 零 EEPROM 多语言解锁插件（`cn_lang.s5p`）
- **原理解耦，严格零写盘**：松下 `20_osdover.bin` 固件包内本身已完整内置全部 29 国语言字符串（每语种 13,622 条 UTF-16LE）及 21,107 个简体中文 FDL 矢量字形。`cn_lang.s5p` 仅在纯 RAM 中通过自愈 Hook 拦截 `05_postboot1` 的语言读取与切换入口（`0x0727B8F4` / `0x073635D8` -> `0x0736368A`），**全程 Zero-EEPROM、Zero-NAND**。
- **即开即用，拔卡秒还原**：默认 `Stock (EU)` 100% 透明直通；在 `Luminol -> Language Unlock` 中可实时切换 **Simplified CN (`ID 6`) / Traditional CN (`ID 7`) / Japanese (`ID 0`) / English (`ID 1`)**（后续计划扩展至机内全部 29 国语言）。拔掉 SD 卡或从 `MODS\LIST.TXT` 移除 `cn_lang.s5p` 后，机身立即恢复 100% 原厂状态。

---

## 完整内置功能模块总览

| 功能模块 | 带来的机身体验 | 默认状态 |
| :--- | :--- | :---: |
| **1:1 原厂观感菜单 (`Luminol`)** | 在机身 **「MENU → Setup（扳手）→ Others → `Luminol`」** 打开原生矢量字库控制面板，支持 `S5 Sub-Page` / `S5 Main` / `Minimal` 主题、右侧抽屉、15 段竖直量条与 `DISP.` 帮助气泡 | 内置 |
| **纯 RAM 多语言解锁 (`cn_lang`)** | 欧版/美版 S5D / S5 纯内存解锁原生 **简体中文 / 繁体中文 / 日语 / 英语** 菜单，Zero-EEPROM / Zero-NAND，默认 `Stock (EU)` 直通，拔卡即还原 | 默认启用 |
| **实时 3D LUT 直出与监看 (`lut17`)** | 支持直接读取 SD 卡 `.S5L` / `.VLT` / `.CUB`（或用 [`tools/bake_s5l.py`](tools/bake_s5l.py) 预烘焙），提供 **17³ / 33³ 机内直出 JPEG**（3 核 SMP + 16 行批量 Cache 刷新优化）、实时取景 ISP 同步预览、强度调节与复古日期水印 | 默认启用 |
| **视频规格与时长解锁 (`v_patch`)** | 原地内存补丁（0 视频函数 Hook，机内实时开关，关机/卸载自动还原）：解除录制时长限制，开放 **6K Open Gate (`5952×3968 23.98p`) / 5.9K (`5888×3312 23.98p`)** 与 **6 组 4K/C4K/4K-A 400M 4:2:2 10-bit ALL-I** | 默认启用 |
| **自定义机身提示音与对焦静音 (`sfx`)** | 管理全部 28 个机身提示音槽位：一键安全关闭对焦音，或放入自定义 48 kHz `.WAV` 替换开关机/菜单提示音（接入 16 MiB 官方动态 DRAM 堆，设置断电持久保存） | 可选开启 |
| **闪光灯四合一优化 (`flash`)** | 缩短外接闪光灯 TTL 快门时滞、解除挂灯 60fps 锁频（支持 120Hz）、修复 M 档机械高速连拍锁速、支持 Fn2 环境光实时预览与机内曝光参数调校（详见 [`FLASH_PLUGIN_GUIDE.md`](docs/FLASH_PLUGIN_GUIDE.md)） | 可选开启 |
| **官方菜单自定义壁纸 (`menu_bg`)** | 为官方松下深色菜单注入 `960×640` 自定义壁纸（[`tools/make_bg.py`](tools/make_bg.py) 转换 `.S5B` 放入 `BG\`），支持半透明磨砂斑马纹条目、竖直量条调透明度与 LiveView 零功耗自动停用 | 可选开启 |
| **LidarEye (`lidareye`) [不稳定测试版]** | 绕过 `09_postboot5` 中 S5D 专属 USB-C PTP 对焦门禁（`0x03010031/32`），并可选在零修改 `eep_fix` 前提下将 USB/PTP 型号伪装为 `DC-S5D`，让老 S5 支持 DJI LiDAR 激光对焦并实时显示指令遥测（当前仅通过 QEMU 仿真验证，尚未完成实机联调） | 可选开启（不稳定测试版） |
| **安全可逆的热插拔体验** | 底座仅刷一次；更换或更新 SD 卡核心与插件后**正常开关机即热生效（免拔电池）**；内置异常重启自动熔断与离线救砖兜底 | 内置 |

---

## 相机用户快速上手

### 1. 适用机型与准备
- **适用设备**：Panasonic LUMIX **DC-S5D / DC-S5**（官方 V2.90 固件，`S5D__V29.bin` 与 `S5___V29.bin` 二进制完全一致）。
- **必备物品**：满电原厂电池（电量 `>= 80%`）、SD 卡（FAT32 或 exFAT）、USB-C 数据线（仅首次解锁底座需要一次）。

### 2. 新机首次安装（仅需一次）
首次从官方 V2.90 安装底座固件前，工具会强制先备份你的 **机身唯一出厂校准数据（EEPROM）**，并通过 Safe-Updater 安全校验与纯内存解锁引导你从相机官方菜单完成刷入。

👉 **完整图文步骤、备份命令与应急救砖请直接阅读：[`新机部署与应急救砖指南`](docs/NEW_CAMERA_DEPLOY_GUIDE.md)**

### 3. 日常使用、开关语言/插件与热更新
- **打开菜单**：插好配完的 SD 卡开机，进入 **MENU → Setup（扳手图标）→ Others → `Luminol`**。
- **解锁机身中文/日语菜单**：在 `Luminol` 首页进入 **`Language Unlock`** -> `Menu Language` 选择目标语言（`Simplified CN` / `Traditional CN` / `Japanese` / `English`），或点击 `Apply Language Now` 立即在纯 RAM 中生效。
- **切换 UI 风格与查看帮助**：在 `System Setup -> UI Style` 可切换 `S5 Sub-Page` / `S5 Main` / `Minimal`；在任意条目上按机身 **`DISP.`** 键即可查看说明气泡。
- **导入自定义 LUT / 提示音**：
  - 将 `.cube` / `.vlt` 滤镜放入 SD 卡 `LUT\` 目录（或用 [`tools/bake_s5l.py`](tools/bake_s5l.py) 预烘焙为短文件名 `.S5L`，如 `001.S5L`）即可在机内选用；
  - 开启 `sfx` 后可将 16-bit `.WAV` 命名为 `00.WAV`～`27.WAV` 放入 SD 卡 `SFX\` 目录自定义对应提示音。
- **开关或排序插件**：编辑 SD 卡中的 `MODS\LIST.TXT`（默认启用 `lut17.s5p`、`v_patch.s5p`、`cn_lang.s5p`），每行一个插件文件名，加 `#` 注释即可停用，调换顺序即改变菜单顺序。
- **一键热更新 SD 卡**：后续升级核心 UI 或插件无需重刷机身固件，同步 SD 卡后正常开关机即可热生效（保留照片、LUT 与 KV 配置）：
  ```bash
  # 默认同步 S5_DK.BIN 与全部插件并保留现有 LIST.TXT（如需启用提示音可追加 --enable-sfx）
  python3 tools/deploy_sd.py sync-mods --target /path/to/sd_card
  ```
- **一键恢复原厂**：
  - 临时恢复：直接拔掉含插件的 SD 卡（或重命名 `S5_DK.BIN`），重启即 100% 回到原厂欧版系统；
  - 彻底刷回官方 V2.90：底座刷完后机身显示 `Ver.2.0`，直接把官方 `S5D__V29.bin` / `S5___V29.bin` 放入 SD 卡按常规菜单更新即可一键刷回。

---

## 安全保护与两条使用须知

Luminol 在 PC 端与相机机内均内置了 **Safe-Updater v2.1 防变砖硬门禁**，严格锁定引导链、外部充电芯片与全部出厂校准分区，同时完整保留相机底层的离线救砖通道（详见 [`safe-updater/README.md`](safe-updater/README.md)）。

使用前请牢记两条铁律：
1. **保持 SD 卡短文件名**：相机对 `<= 32 GB` 的 FAT32 存储卡仅支持传统 8.3 短文件名（主名 `<= 8` 字符、后缀 `<= 3` 字符、仅英文数字与下划线，如 `S5_DK.BIN`、`CN_LANG.S5P`、`MY_LUT.S5L`）。
2. **严禁放入 `MC801e.upd`**：切勿在任何 SD 卡根目录放置名为 `MC801e.upd` 的文件；通道 4 离线救砖仅使用 `MC801.upd` 且必须使用满电原厂电池。

---

## 面向开发者与 AI Agent

如果你想参与原生 UI 校准、扩展多语言插件、编写自定义 `.s5p` 插件、运行本地 QEMU / `pvc03v` 虚拟相机测试，或查阅 DC-S5 硬件/固件底层逆向资料，请按需阅读对应文档：

- **🚀 开发者与 AI Agent 统一入口（推荐先读）**：[`AGENTS.md`](AGENTS.md) — 仓库目录、三层架构、内存简表、8 条红线、构建与测试门禁命令
- **🤝 贡献者指南与 PR 规范**：[`CONTRIBUTING.md`](CONTRIBUTING.md) — 硬件安全准则、代码与 PR 规范、UI 美观度与易用性、内存防泄漏与 L0–L3 自测清单
- **🔌 写一个新插件（新手实战）**：[`docs/PLUGIN_LIFECYCLE_GUIDE.md`](docs/PLUGIN_LIFECYCLE_GUIDE.md) — 零字体依赖编译环境、插件完整模板、UI/弹窗/KV API、SD 目录与错误码
- **⚡ USB-C PTP 零拔卡热加载与实时调试（DevLink）**：[`docs/DEVLINK_USB_PTP.md`](docs/DEVLINK_USB_PTP.md) — `PC (Tether)` 联机配置、Linux udev 免 `sudo` 规则、`s5_dev.py` 命令速查与 `0x9D01..0x9D0B` 协议规范
- **🛠️ 核心工程、铁律与领域剧本**：[`docs/DEVKIT_ENGINEERING_GUIDE.md`](docs/DEVKIT_ENGINEERING_GUIDE.md) — 权威内存地图、15 条硬件铁律、Hook/OpenVG/FDL/休眠与关机生命周期、视频/LUT/CDU/NEON 实战与 16 条历史踩坑录
- **📸 照片处理管线与公共 SDK 指南**：[`docs/PHOTO_PIPELINE_GUIDE.md`](docs/PHOTO_PIPELINE_GUIDE.md) — Still DAG 串行化、CDU 8 槽 LRU 精确一次切片、Live View/回放 AVIO 状态机与 3 核 SMP 零开销 SDK 规范
- **🎬 6K Open Gate 与 400M ALL-I 视频解锁踩坑总录**：[`docs/VPATCH_OPENGATE_PITFALLS.md`](docs/VPATCH_OPENGATE_PITFALLS.md) — 原地直接写内存架构、6 大实机踩坑根因、4K ALL-I vs 6K HEVC 编码器/VCL 池对比与开发红线
- **📐 ABI 线格式与系统接口参考**：[`FIRMWARE_FEATURES.md`](FIRMWARE_FEATURES.md) — `S5DK`/`S5P1` 二进制头、`S5CoreApi` 全量 vtable、状态/错误码与内置插件规格
- **🧪 自动化测试与双层 QEMU 仿真**：[`docs/TESTING_AND_QEMU_GUIDE.md`](docs/TESTING_AND_QEMU_GUIDE.md) · [`qemu/README.md`](qemu/README.md) — L0–L3 验证金字塔、9 大 QEMU 套件与 `pvc03v` 全启动链模型
- **🔬 硬件架构与原生固件符号字典**：[`docs/S5_HARDWARE_AND_FIRMWARE_ARCH.md`](docs/S5_HARDWARE_AND_FIRMWARE_ARCH.md) — SoC、MMU、MMIO、UPD-v2 48 分区、启动链与已核验固件地址
- **🛡️ 防变砖安全规范（Safe-Updater v2.1）**：[`safe-updater/docs/SPEC.md`](safe-updater/docs/SPEC.md) — 23 硬锁分区、48 核心保护区与机内硬门禁实现细节

---

> **致谢与免责声明**：本仓库基于 [`LumiMod/Luminol`](https://github.com/LumiMod/Luminol)（MIT 协议）进行定制开发。本项目仅供个人学习、硬件研究与合法设备定制。尽管内置多层静态审计、机内硬门禁与离线救砖通道，刷写固件仍存在固有风险，请务必使用满电原厂电池并在操作前完成 EEPROM 备份。
