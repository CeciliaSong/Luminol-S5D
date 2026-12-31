# Luminol ABI 规范、系统接口与内置能力清单

> **定位**：本文档是 **ABI 线格式（`S5DK` v3 / `S5P1` v2）、`S5CoreApi` 全量 vtable、状态/错误码与内置插件规格** 的唯一权威参考。
> 内存布局与硬件铁律见 [`docs/DEVKIT_ENGINEERING_GUIDE.md`](docs/DEVKIT_ENGINEERING_GUIDE.md)；插件实战与 SD 目录见 [`docs/PLUGIN_LIFECYCLE_GUIDE.md`](docs/PLUGIN_LIFECYCLE_GUIDE.md)；新机刷机与救砖见 [`docs/NEW_CAMERA_DEPLOY_GUIDE.md`](docs/NEW_CAMERA_DEPLOY_GUIDE.md)。

---

## 1. 当前主干基线快照（V2.90 / `main`）

| 组件 | 关键量化指标（已实机 + QEMU 验证） |
| :--- | :--- |
| **SSOT 注册表** (`registry/s5_v29.json`) | `71` Thumb-2 函数符号（含官方 1.75 GiB DRAM 分配器 4 API 与 `AVIO_SetWfm`）+ `10` RAM 变量/数组 + `21` Hook 指纹（含 `ui_heartbeat_call`、`pb1_wfm_update_call` 与 `pb1_page_compose_0/1`）+ `47` 固件保护区间 |
| **底座固件** (`S5___V29_DEVKIT_BASE.bin`) | `90,238,464 B`；UPD 外壳 `0x0300` (Ver 3.0 → `S5___V30.BIN`) / 机身显示 `0x0200` (Ver 2.0 @ `0x063B0000/02`)；47/48 分区与官方 0 字节差异 |
| **机内硬门禁** (Safe-Updater v2.1) | `0x070F8000` (`5,224 B`，SHA-256 `592421bf...`)；**48 个核心保护区（`1,965,678 B`）** + 23 不可解锁硬锁分区；通道 4 与附件 UPD v2 自动直通 |
| **核心运行时** (`A:\S5_DK.BIN`) | `payload ≈ 39,168 B` + `bss ≈ 94,484 B` = `133,652 / 262,144 B`（含 `s5_heap` 与 USB-C PTP DevLink 运行时，余量 `~125 KiB`）；官方原生 FDL 矢量字库（0 TTF 依赖）；`Zero-FPU` / `Zero-ARM-BLX` / `max_stack <= 1,024 B` |
| **插件竞技场与托管动态 DRAM 堆** | 3 段 Best-Fit **可合并**插件竞技场总容量 **`1,012 KiB`** = Arena 0 `0x07205000` (`392K`) + Arena 1 `0x07140000` (`512K`) + Arena 2 `0x070DD000` (`108K`)；独立 **`256 KiB` DevLink 暂存区**（`0x071C0000`，详见 [`docs/DEVLINK_USB_PTP.md`](docs/DEVLINK_USB_PTP.md)）；**Core 托管 `16 MiB` Bank-0 Cached 动态 DRAM 堆**（按需向官方 `0x067E2E80` 批发 1 句柄，带 `0x07200000` `"S5HP"` 热重启防泄漏守卫，QEMU/早启动自动回退 `4.92 MiB` `07_postboot3` 尾洞 `0x079FC000..0x07EE6FFF`）；最多 `16` 个并发插件 |
| **运行时防火墙** (`s5_redlines.h`) | **`49` 个不可 Hook 红线区间**（47 固件红线 + `0x070F8000` 门禁 + `0x070FA000` Loader）；动态 Hook 上限 `128` 站 / `256` 节点 |
| **自动化验证矩阵** | `doctor.py` 12 项体检 + 15 大 QEMU 套件（L2: `core` 14 / `fdl_cjk` 12 / `neon` 15 / `vpatch` 12 / `lut17` 14 / `sfx` 6 / `flash` 4 / `shutoff` 6 / `menubg` 5 / `wfm` 8 / `custom` 6 / `lidareye` 5 / `devlink` 10；L3: `pvc03v` 6 实机锚点 + `deploy`） |

---

## 2. 二进制线格式规范

### 2.1 Stage-2 核心头：`S5DK`（`A:\S5_DK.BIN`，ABI v3，32 字节）

```text
Offset  Size  Field          说明
0x00    4     magic          0x4B443553 ("S5DK")
0x04    4     abi_major      3 (必须严格匹配 Stage-1 Loader)
0x08    4     load_addr      0x07100000 (固定加载基址)
0x0C    4     entry_addr     s5_devkit_main 的绝对 Thumb VA (|1)，位于 .text.s5_devkit_main
0x10    4     payload_size   紧随头部之后的有效机器码+数据字节数 (4B 对齐)
0x14    4     bss_size       加载后清零的 .bss 长度 (payload + bss <= 0x40000 槽位)
0x18    4     crc32          IEEE 802.3 CRC32(payload[0..payload_size))
0x1C    4     flags          保留 (0)
```

Stage-1 Loader (`0x070FA000`) 挂接 `0x064759C6`（软键）与 `0x06642F5C`（物理键），首次触发时执行 **卡槽优先探测（`A:` → `B:`）→ 32B 头校验 → CRC32 校验 → 连续启动崩溃熔断保护（`0x07202000`，`S5_BOOT_GUARD_MAX_FAILS = 2`，连续失败达 `2` 次自动入 `safe_mode`）→ 清 `.bss` & I/D-Cache SMP 同步 → 移交 `S5BootstrapEnv*`**。

### 2.2 可重定位插件头：`S5P1`（`A:\MODS\*.s5p`，ABI v2，32 字节）

文件布局：`[S5PluginHeader (32 B)] [payload (4B 对齐)] [reloc_offsets (reloc_count * 4 B)]`，其中 `crc32 = IEEE_CRC32(payload || reloc_offsets)`。

```text
Offset  Size  Field          说明
0x00    4     magic          0x31503553 ("S5P1")
0x04    4     abi_major      2 (S5_PLUGIN_ABI_MAJOR)
0x08    4     entry_off      相对 load_base 的 Thumb 入口偏移 (|1)
0x0C    4     payload_size   4 字节对齐的 progbits 长度（即 .bss 起点）
0x10    4     bss_size       需清零的 .bss 长度
0x14    4     reloc_count    紧随 payload 后的 R_ARM_ABS32 字节偏移条目数
0x18    4     crc32          payload + reloc 表的整段 IEEE CRC32
0x1C    4     flags          保留 (0)
```

入口签名：`int s5_plugin_init(const S5CoreApi *api);`（返回 `0` 成功，非 0 记为 `S5_PLG_ERR_INIT` 并记录到 `g_plugin_ledger`）。

---

## 3. `S5CoreApi` 全量 vtable（`sdk/include/s5_plugin_abi.h`）

所有插件零外部符号链接依赖，统一通过 `api` 函数表访问核心服务：

| 分组 | 函数指针 | 职责与约束 |
| :--- | :--- | :--- |
| **元数据** | `abi_major`, `struct_size` | 当前 `abi_major == 2`，用于前向版本校验 |
| **动态 Hook** | `hook_bl`, `hook_inline`, `hook_remove`, `hook_active_count` | 尾插式多插件链（严格按 `LIST.TXT` 顺序）；自动跨 `07_postboot3` 高地址跳板池（`0x879F7900`）；受 49 区间防火墙保护 |
| **Cache / RTOS** | `dcache_clean`, `dcache_clean_inv`, `icache_sync_smp`, `yield_ms` | 4 核 Cortex-A7 SMP 缓存一致性与让出时间片 |
| **安全文件系统** | `file_read_all`, `file_write_all` | 内部统一复用 Core 16 KiB `aligned(64)`（Cortex-A7 L1 缓存行对齐）DMA 分片缓冲、查表 CRC32 与正确打开标志（只读 `0x0001`），严禁传非 8.3 路径 |
| **跨休眠保留文件** | `keep_get`, `keep_put` | 每次启动都要读的小文件可留在内存里（共 383 KiB，用前检查 `struct_size`）。先用 `dir_list` 取得大小和修改时间作为标识；`keep_get` 返回 0 时照常读 SD |
| **Zero-FPU 图形与原生 FDL 字库** | `gfx_rect_rgba8`, `gfx_fill_rrect`, `gfx_draw_text`, `gfx_measure_text`, `gfx_draw_native`, `fw_egl_query_surface`, `fw_commit_ui` | 整数 OpenVG 封装；`gfx_draw_native` 画原厂同款返回键/左右箭头/▽/橙框与黑描边取景 OSD 字（插件不必各自仿绘）；文本直调官方 `05_postboot1` FDL 矢量字库（`2,411` 基础/ASCII/标点 + `20,902` 简体汉字，100% 覆盖 GB2312 与 Unicode CJK） |
| **声明式 UI 框架** | `ui_add_l1_tab`, `ui_add_l2_tab`, `ui_create_page`, `ui_register_item`, `ui_unregister_item`, `ui_register_hud`, `ui_set_hud_visible`, `ui_invalidate`, `ui_mark_cfg_dirty`, `ui_toast`, `ui_show_dialog`, `ui_close_dialog`, `ui_is_open`, `ui_open`, `ui_close` | 三层原生风格菜单（`Luminol`）、**6 种控件**（`TOGGLE`/`ENUM`/`INT`/`ACTION`/`SUBPAGE`/`INFO`）、3 级刷新策略（事件/轮询/每帧）、模态确认框与全屏 HUD |
| **日志与追踪** | `log_str`, `trace_push` | 写入 `0x07202040` 4 KiB 环形崩溃日志与 `g_plugin_ledger.trace_buf`（上限 64 字符） |
| **持久化 KV 服务** | `kv_open_self`, `kv_mod_name`, `kv_get/set_i32`, `kv_get/set_u32`, `kv_get/set_i64`, `kv_get/set_str`, `kv_get/set_blob`, `kv_exists`, `kv_del`, `kv_clear_self`, `kv_flush` | 按规范化插件名自动隔离命名空间；SD 卡 A/B 双槽 Ping-Pong + 校验和原子持久化，防断电丢配置 |
| **生命周期与托管 DRAM 堆** | `register_deinit`, `heap_alloc`, `heap_free`, `heap_get_stats` | `register_deinit()` 注册热卸载/关机善后回调；`heap_*` 按需从 `16 MiB` 官方 Bank-0 DRAM 批发池（或 `4.92 MiB` PB3 兜底）分配 `>= 64 B` 对齐大缓冲，按调用者 PC 自动记账并在热卸载 / `init` 失败时 100% 自动回收 |

---

## 4. 状态码与错误码速查

### 4.1 动态 Hook 引擎返回码（`sdk/include/s5_hook.h`）

| 宏 | 值 | 含义 |
| :--- | :---: | :--- |
| `S5_HOOK_OK` | `0` | 成功 |
| `S5_HOOK_ERR_INVAL` | `-1` | 空指针或非法地址/ID |
| `S5_HOOK_ERR_PROTECTED` | `-2` | 命中 49 区间运行时安全防火墙，拒绝修改 |
| `S5_HOOK_ERR_NOT_BL` | `-3` | 目标不是合法 32-bit Thumb-2 `BL` 指令 |
| `S5_HOOK_ERR_RANGE` | `-4` | 超出 `±16 MiB` 跳转范围且无可用域内跳板池 |
| `S5_HOOK_ERR_UNSAFE_PROLOGUE` | `-5` | 函数序言含 PC 相对寻址 / 分支 / `IT` 块，不可安全内联重定位 |
| `S5_HOOK_ERR_FULL` | `-6` | 站点表（128）/ 节点表（256）/ 跳板池（128）已满 |
| `S5_HOOK_ERR_CONFLICT` | `-7` | 字节区间部分重叠或 `BL` 与 `INLINE` 类型冲突 |

### 4.2 插件账本状态码（`g_plugin_ledger`，Magic `"SPLG"`）

| 宏 | 值 | 含义 |
| :--- | :---: | :--- |
| `S5_PLG_OK` | `0` | 加载、重定位并初始化成功 |
| `S5_PLG_ERR_OPEN` | `1` | 打开 `.s5p` 文件失败（优先检查 FAT32 8.3 文件名与路径） |
| `S5_PLG_ERR_HDR` | `2` | 魔数不是 `"S5P1"` 或 `abi_major != 2` |
| `S5_PLG_ERR_CRC` | `3` | CRC32 校验失败（文件损坏或未完整同步） |
| `S5_PLG_ERR_OOM` | `4` | 3 段 Best-Fit 竞技场（`1,012 KiB`）剩余连续块不足 |
| `S5_PLG_ERR_RELOC` | `5` | 重定位偏移越界或未 4 字节对齐 |
| `S5_PLG_ERR_INIT` | `6` | `s5_plugin_init()` 返回非 0（具体返回值见 `record.init_rc`） |
| `S5_PLG_UNLOADED` | `7` | 已通过 DevLink 热卸载并回收全部 Hook 与 UI |


### 4.3 UI 表容量与「插件全开」上限（`sdk/include/s5_ui_abi.h`）

`S5CoreApi` 的 UI 注册接口（`ui_add_l1_tab` / `ui_add_l2_tab` / `ui_create_page` / `ui_register_item` / `ui_register_hud`）落在核心的固定静态表里：

| 常量 | 当前值 | 说明 |
| :--- | ---: | :--- |
| `S5_UI_MAX_PAGES` | `40` | L1/L2/子页合计；每插件按自身页数占用 |
| `S5_UI_MAX_ITEMS` | `192` | 菜单条目合计 |
| `S5_UI_MAX_HUDS` | `16` | 全屏 HUD 叠加层 |

**插件数量不是唯一约束，UI 槽位才是。** `plugins/` 下全部内置插件同时启用时（`lut17 v_patch sfx menu_bg spktr flash wfm cinhud dualiso shutoff`）合计约需 `30` 页 / `126` 项；其中 `spktr.s5p` 单个就占 `10` 页 / `60` 项。若把上限退回旧值（`24 / 96`），后加载的插件会在 `s5_plugin_init()` 内因 `ui_add_l2_tab()` / `ui_register_item()` 无槽位而返回负值，被账本记为 `S5_PLG_ERR_INIT (6)`，机身菜单里对应整页静默消失。

排障要点：

- `A:\S5_DK.LOG`（仅启动异常时写卡；正常启动用 DevLink `log` 查看同一内容）的 `plg=` 是**实际加载数**，`ui=` 是已用条目数；`ui` 触顶即为该症状。
- `A:\S5_UI.LOG` 的 `plg list=` 段给出逐插件 `st`/`rc`；`st=6` + `rc=-11/-12` 指向 UI 注册失败。
- 回归由 `python3 tools/run_qemu_suite.py --only allplg`（`tools/test_all_plugins_qemu.py`）守护：一次性从单个 `LIST.TXT` 加载全部内置插件，断言 `failed=0` 且竞技场用量在预算内。

---

## 5. 内置插件规格（`plugins/` → `out/mods/`）

| 插件 | 默认启用 | 核心功能与挂载方式 |
| :--- | :---: | :--- |
| **`lut17.s5p`** | 是 | **17³ & 33³ Direct-YCbCr 3D LUT 直出机内 JPEG**（Opt-in `softfp` 交错 NEON + 黑白单通道 L1 快路径 + `pri=222` 干净退出 3 核 SMP + Core-0 16 ms 礼让 + 64B 条带 `DCCIMVAC`/`DCCMVAC` + 4×4 有序 Bayer 防断层，V-Log 格调自动加强（上游 PR #104）；**≥4 s 长曝光/Bulb 自动跳过抖动**，避免暗场近无损 JPEG 码流超过固件按隔行估算设定的 `align512(est_bytes×k+0x101FF)` 上限而截断主图）+ 9³ 硬件 ISP 监看同步 + EXIF `0x0131` 写入 + 原生 `dir_list` 发现与 `.VLT`/`.CUB`/`.CUBE` 在机烘焙缓存 + 复古石英红日期水印 + 原厂「照片格调」式快捷选择器（后拨轮/控制轮换 LUT、前拨轮调强度、返回键撤销）与取景 OSD 上的 LUT 名；`146.8 KiB` S5L 3D 表按需从 Core 动态 DRAM 堆分配（`.bss <= 64 KiB`，支持热卸载/休眠全量排空） |
| **`v_patch.s5p`** | 是 | **融合版全功能视频解锁 + 5.9K/OpenGate 码控**（**6 处 Hook + 零 Hook `0x067E6DD8` 格式表直写** + 零 Hook VBV2/实时菜单同步，KV 命名空间保持 `v_patch`，支持 `A:\VPAT.LOG` 回读）：先校验 11 处核心锚点 + 13 处格式表锚点 + 6 处 VBV2 锚点，默认保守 **`200M (原厂)`** 码控（可选手动切换 `250M` / `265M` VBV2 提速，仅作用于 `0x1054..0x1057`；5.9K 24p/23.98p `0x1058`/`0x1059` 与 6K OG `0x00ED` 永久严守 91 MiB 原厂红线）；完整保留原厂 6 道硬件/模式前置护栏（`0x06462892..0x06462960` + HDMI RAW）、12 槽启动预填不可变码控表、录制态（`0x0B3939D8`）禁改码率/VBV2 锁、按原厂「分辨率→帧率→码率递减」顺序无损插入 64 项 NTSC/PAL MOV 菜单（含 6 组 4K/C4K/4K-A 400M ALL-I 与 3 组 FHD ALL-I）与不限时录制，另有实验性「6K OG 超采输出 / 6K OG 码率」（零 Hook 指纹校验内存写入，6K Open Gate 全幅读出后机内缩小到 4.6K/4.2K/3.84K/2.88K，码率只降不升，仅 59.94Hz），以及实验性「3K OG」枚举（`关 / 48p / 60p / 全部`，默认关，仅 NTSC；PAL 50p 已禁用；2880×1920 全宽 2×2 合并 10-bit HEVC：48p 为新增 QID `0x009D`（克隆 48.00p 时序表 + 41 项 CMOS 目录放在 Core 持久区 `0x07201940`，`07_postboot3` 帧率准入 `0x078945EE`），59.94p 借用 C4K 档 `0x008B`；60 处数据 + 2 段说明文字 + 20 处 `B.W` 跳板 + `0x0679FA9A` 取景比例 `hook_inline`，`05`/`07` 分区 200 ms 自修复；改动点来自 rileydeacon/s5-unlocker（MIT），经上游 PR #110 移植后改写为 ABI v2）；支持热卸载与 `dram_sleep` 100% 原子还原（详见 [`docs/VPATCH_OPENGATE_PITFALLS.md`](docs/VPATCH_OPENGATE_PITFALLS.md)） |
| **`wfm.s5p`** | 可选 (`--enable-wfm`) | **硬件波形图与矢量示波器（`AVIO_SetWfm`）**：共 **3 处链式 BL Hook**（`05_postboot1 @ 0x0727BEC2` 每帧调度 + `03_program @ 0x0678DA14` WFM / `0x0678D9AC` VSC 硬件透明度钩子，0 裸写 SMC、`.bss` 仅 `64 B`），内置 PB1 延迟加载自愈与冷启空框门控，直驱 Venus Engine 硬件叠加层 `0x0678DA82` 并支持 **100%/75%/50% 硬件透明度调节**（仅改透明度时自动 `AVIO_SetWfm(0,0,0,0,0)` 脉冲绕过原厂 5 参数去重；`OFF` 态原厂透传），覆盖亮度波形图与矢量示波器（LCD/EVF 圆形自适应、HDMI 精确对齐实发硬件矩形）、4 角停靠、拍照/菜单/回放自动避让、可选 OpenVG 外部 1px 边框 + IRE/十字刻度、KV 持久化与纯 RAM 热卸载/关机复原 |
| **`cinhud.s5p`** | 可选 | **电影录制监控 HUD**：基于 `ui_register_hud()` + 1 处轻量 `0x06475E62` 心跳钩子（拍照待机空闲时暂停 2 Hz GPU 重绘省电）提供录制红框指示、多画幅辅助线（自适应 3:2 Open Gate / 4:3 变形 / 17:9 C4K / 16:9，带 `vw/vh < 64` 护栏）与**顶部状态栏**（默认顶部，可选底部；含电池电压、主板 NTC Table-B 实时温度、高温 `HOT` 告警、10h+ 录制计时与自动隐藏），`Zero-FPU` 极简 `.bss` |
| **`dualiso.s5p`** | 可选 | **手动双原生 ISO 锁定**：基于无锁 32-bit ARMv7 `LDREX/STREX` 原子 CAS 直接操作 4B 对齐 `0x063029D0`（仅改 `[7:4]`/`[15:12]`，完整保留原厂动态低半字节 `[3:0]`/`[11:8]` 与高 16 位；`AUTO` 态零写入），在机内切换低/高双原生 ISO 增益档位并提供同时监测 `LV` (`0x08B442BA`) 与 `Rec` (`0x08B442E6`) 电路失配的 `LOW!H`/`HIGH!L` 角标告警，支持热卸载与 `dram_sleep` 无损原子还原 |
| **`spktr.s5p`** | 可选（Beta） | **SpektraFilm 81 波长物理胶片模拟引擎（Beta 测试版，与 `lut17.s5p` 互斥，需 `A:\SPK\` v2 资产包）**：完整移植 81 波长胶片/放大机/相纸/扫描仪物理模型（20 款胶卷 × 8 款相纸、CIECAM16-UCS 色域压缩、乳剂散射/光晕/3×3 染料云颗粒/USM/光学柔光镜），接入 CoreApi 照片处理管线（CDU NV16/NV12 + Still DAG + EXIF `0x0131`/`0x010E`）、10-bit HLG `.HSP`（`yc_compress=0`）管线、9³ 硬件 Live View 监看（含回放抑制）、3 核 SMP + NEON 向量化、v2 JSON 配方库与未开启 V-Log 实时 HUD/Toast 提醒；`~4.3 MiB` 大缓冲按需经 `api->heap_alloc()` 托管，支持热卸载与 `dram_sleep` 完整清理 |
| **`cn_lang.s5p`** | 可选 | **纯内存零 EEPROM 27 国原生语言解锁**：挂接 `05_postboot1` 两处 BL（`0x0727B8F4` 与 `0x073635D8`），调用原生 `0x0736368A` 切换全部 27 种完整内嵌语言及对应 FDL 矢量字库（零写 EEPROM/NAND，拔卡 100% 恢复原厂）；默认 `Stock` 透传、精简 5 项常用列表 + 可选展开 27 语言，并支持原厂 `设置 → 语言` 优先自动同步与热卸载字节级无损还原 |
| **`shutoff.s5p`** | 可选 | **单次关机关闭机械快门帘（换镜头防尘，零 SD I/O）**：在 Luminol 菜单新增 `关机快门帘` 子菜单，仅保留单一 RAM-only 选项（`关` / `仅下一次关机`）与 2 行只读状态/硬件安全快照；启动初始化校验 9 处 MC801 V2.90 序言指纹后链式 BL 挂接关机状态机 State 4 (`0x066C0D9C`) / State 6 (`0x066C113C`)，以零栈帧 Thumb 尾调用（`bx ip`）无损透传 `r0..r3`；仅在允许原因码（`0x01`/`0x03`）且实时物理电源开关确认为 OFF（`0x08CA96AC` bit 0 == 0）时，以 `cb_thumb=0`（零插件指针驻留固件 RAM）同步驱动原厂 MSHUT 二段式关帘（`0x0657A54E` + `0x0657A618`），内置 `6.80 V..12.00 V` 电压门控、校准时序与 `0x08AB0EB5` 校验、单调时钟确认 PI 预热与 `0x067B0A18` + 绕过锁定直写急停，下次开机由原厂 `task67` 自动重上弦；`Zero-FPU`、`.bss = 56 B`、支持热卸载与 `dram_sleep` 完整还原 |
| **`safefmt.s5p`** | 可选 | **原厂「卡格式化」只清 `DCIM`**：挂接格式化任务里调用原厂格式化 worker 的 BL `0x063EAE94`（→ `0x063EACFA`），启动时校验该调用点与 13 个原厂文件系统函数入口，不匹配则不挂钩、菜单显示「未启用(固件不匹配)」。SD 卡槽且 `mode_flags == 0` 时：只扫描文件夹确认 `\DCIM` 下不超过 3 层（原厂递归删除 `0x063E9BE8` 的每层路径表只有 5 级且无边界检查，超出即报 `0xA407` 且不删除任何文件），再 `FS_RMTREE` + `FS_MKDIR \DCIM`、删除回放缓存 `CACHE.DAT`，最后照原厂 worker 收尾（卸载、重挂、通知、进度 100、回调、ring done）。写保护、卡检查失败、机身内存或菜单关闭时交给原厂完整格式化；路径解析失败或同卡槽重入只报错（`0xA401` / `0xA409`），不会退回整卡格式化。QEMU `safefmt` 9 项；DC-S5D 实机：119_PANA 共 231 个文件被清除，内核、`S5_UD_A/B.BIN`、15 个插件与 `LIST.TXT`、50 个 LUT 共 69 个文件逐字节不变 |
| **`hwmon.s5p`** | 可选 | **设备状态页（无 Hook）**：`S5_UI_INFO` + `LIVE` 行，每秒刷新，只在页面显示时读数。电池电压取原厂电池任务写入的 `0x062A9200`（10 mV/计数，`0x064495BE` 读取处与字面量 `0x064496AC` 指纹校验）；原厂只按电压阈值（`0x06319000` 表）分档，PTP `BatteryLevel 0x5001` 在 8.41 V → 8.30 V 间一直为 100，因此电量按 2 节锂电池放电曲线分段插值估算，1 s 采样、1/8 指数平滑、上升满 3% 才上调、间隔 30 s 以上重新起算。温度：主板 NTC `0x08C9A3FC`（字面量 `0x06F1C87C` 校验）、机身两路 NTC `0x08C9A42A/42C` 取较高者，均用固件自带 8 段 NTC 换算表 `0x06F48D84`（运行时读取并校验首尾段）；电池温度为 `0x062A9226` 开尔文值。充电后拍摄张数 = 原厂静态照片计数 `0x062BF004`（`0x0657A57A` 处饱和自增，只计照片、不计录像，关机重开保留；代码与字面量 `0x0657A7E8` 指纹校验）减去 Core KV 中的基准；心跳每 10 s 采样电压（1/8 平滑）记录最低值 `vmin`，每降 0.10 V 保存一次（录像中或拍摄后 10 s 内不写卡）；开机 5 s 后静置电压比 `vmin` 高 ≥ 0.30 V（或计数小于基准）即视为充过电并重置基准。QEMU `hwmon` 8 项；DC-S5D 实机：8.28 V 显示约 94%，主板 47 °C / 机身 36 °C / 电池 33 °C 与原始读数一致，页面每秒刷新；拍 2 张照片计数 385 → 387，首次运行基准 387 / `vmin` 8.25 V 已写入 `S5_UD_A.BIN` |
| **`sd_fix.s5p`** | 可选 | **SD 卡驱动修正（3 处 `hook_bl` + 1 个按键 tick）**：启动时核对 `0x064BBE66` / `0x063CA3AA` / `0x064335A6` 三处原指令，不符则不加载。① `0x064335AA`：进回放时原厂按 `Sdd_IocGetCardType` bit 14（`SCR.SD_SPEC4`）把 UHS-I 卡误判成 UHS-II 而断电重挂（约 0.6 s），对卡槽 1、已就绪、`OCR` 显示非 UHS-II 的卡跳过；真 UHS-II 卡、卡槽 2 与未初始化状态照原厂。② 开机 3 s 后经 `SDD_Ioctl 0x33` 按 800 / 600 / 400 mA 依次协商 UHS-I 供电档位（原厂 200 mA），`0x064BBE6A` 钩子使重新识别卡后仍按此档。③ `0x063CA3AE` 之后把卡槽 1 模式缓存 `0x41`（UHS-II）改记 `0x21`（UHS-I），省去重识别时约 85 ms 的 UHS-II 尝试，卸载时还原。三项各有菜单开关（KV 持久化），另有卡槽 1/2 总线模式与供电档位、回放跳过次数的实时信息行。逆向分析与修复思路来自上游 PR #103（mide233），改写为 ABI v2，未移植其 Wi-Fi 策略项；payload 3,076 B，栈 40 B。QEMU `sdfix` 5 项 |
| **`neontst.s5p`** | 自测专用 | Cortex-A7 4 核 VFPv4-D32 + NEONv2 寄存器保存/恢复与 `~478 KiB` 多段竞技场压力测试，写入 `A:\NEON.LOG`（实机 `15/15 PASS`） |

---

## 6. 5 道 PC 端静态防变砖红线门禁

每次执行 `build_devkit.py` 自动串行通过以下 5 关，任一失败即中止构建：
1. **Gate 1 — 注册表指纹核验**：20 处 Hook 位点原厂字节与官方 `S5___V29.bin` 100% 匹配。
2. **Gate 2 — 保护区越界审计**：全部 ROM 补丁严格避开 48/49 个核心保护区（含通道 4、校准、RTOS 内核）。
3. **Gate 3 — 二进制代码卫生审计**：强制校验 `Zero-FPU`（Core/Loader 零浮点指令）、`Zero-ARM-BLX`、`max_stack <= 1,024 B` 及槽位体积上限。
4. **Gate 4 — Safe-Updater v2.1 全量审计**：调用 `safe-updater/tools/verify_s5_v29_flash_safety.mjs --strict` 校验全部 48 分区、23 硬锁分区、外层 CRC32 与 `0x070F8000` 门禁哈希。
5. **Gate 5 — QEMU 虚拟主板闭环验证**（默认执行；`--all-tests` 追加 L2/L3 套件）：详见 [`docs/TESTING_AND_QEMU_GUIDE.md`](docs/TESTING_AND_QEMU_GUIDE.md)。
