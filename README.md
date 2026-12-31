# Luminol-S5D

给 **Panasonic LUMIX DC-S5D / DC-S5**（官方固件 V2.90）增加功能的机内扩展：机内直出 LUT、电子快门 Live ND、手持高分辨率、机身防抖追星、视频规格解锁等，全部放在松下原厂样式的菜单里。

- **功能都在 SD 卡上**：机身只需刷一次底座，之后加功能、换版本都只动 SD 卡。
- **可以恢复原厂**：取出 SD 卡和电池，等几秒装回电池，就是原厂状态。也可以刷回官方固件。
- **本仓库的定位**：基于 [LumiMod/Luminol](https://github.com/LumiMod/Luminol)（MIT）的精简版，以技术路线的探索和展示为主。设计思路、实测数据和走过的弯路都写在[技术记录](#技术记录与开发文档)里。

> **第一次使用？** 先看[新机部署指南](docs/NEW_CAMERA_DEPLOY_GUIDE.md)刷底座，再看[操作手册](docs/USER_GUIDE.md)，每个功能都写明了按哪个键、会看到什么。
>
> 刷写固件有风险，请先读[安全须知](#安全须知)。

## 目录

[功能一览](#功能一览) · [机内截图](#机内截图) · [重点功能](#重点功能) · [安装与使用](#安装与使用) · [安全须知](#安全须知) · [已知限制](#已知限制) · [技术记录与开发文档](#技术记录与开发文档) · [致谢](#致谢)

## 功能一览

「验证」一栏写的是在 DC-S5D 真机上测到什么程度。写着「无实测记录」的不一定有问题，只是本仓库还没有单独测过。

### 拍照

| 功能 | 作用 | 默认 | 验证 |
| :--- | :--- | :---: | :--- |
| **机内直出 LUT** `lut17` | JPEG 直接套用 17³ / 33³ LUT，取景同步预览；取景时按键弹出选择条，拨轮换 LUT、调强度；可印复古日期。RAW 不受影响 | 开 | 实拍 |
| **Live ND** `lvcnd` | 把原厂「实时视图合成」的取最亮改成取平均，相当于 ND 滤镜；JPEG 和 RAW 都生效 | 关 | 实拍 |
| **星空追踪** `astro` | 移动防抖传感器抵消星空转动；另有 3 秒以上曝光的倒计时 | 关 | 模拟星场实拍，未拍真实星空 |
| **手持高分辨率** `hhrs` | 原厂 8 张高分辨率模式可以手持拍；快门和 ISO 范围放宽 | 关 | 手持 8 张合成正常 |
| **定时拍摄曝光** `timelaps` | A 档加自动 ISO 的定时拍摄，可设 ISO、快门范围和先后顺序 | 关 | 菜单和加载正常，曝光效果未实拍 |

### 视频

| 功能 | 作用 | 默认 | 验证 |
| :--- | :--- | :---: | :--- |
| **规格与时长解锁** `v_patch` | 解除录制时长限制，增加 6K Open Gate、4K / C4K 400M ALL-I 等规格 | 开 | 实录 |
| **6K OG 缩小录制** `v_patch`（实验） | 6K 全幅读出，机内缩小到 4.6K / 4.2K / 3.84K / 2.88K 再录 | 关 | 3.84K 实录 |
| **3K Open Gate** `v_patch`（实验） | 全幅 3:2 的 2880×1920，48p 或 59.94p | 关 | 两档都实录 |
| **波形监视器 / 向量示波器** `wfm` | 调用相机自带的硬件示波器，大小、位置和透明度可调 | 关 | 无实测记录 |
| **录制显示** `cinhud` | 红色录制边框、画幅标记、电压和温度状态栏 | 关 | 无实测记录 |
| **双原生 ISO** `dualiso` | 手动固定低或高原生 ISO 电路 | 关 | 无实测记录 |

### 相机体验

| 功能 | 作用 | 默认 | 验证 |
| :--- | :--- | :---: | :--- |
| **原厂样式菜单** | 触控、拨盘、`DISP.` 说明、取景器都按原厂菜单的逻辑；中英文随相机语言切换 | 内置 | 实机 |
| **快速唤醒** | 睡眠和关机后从内存启动，不等 SD 卡 | 内置 | 实机 3 次，约 0.23 秒就绪 |
| **插件开关** | 在相机里开关插件，不用取卡改文件 | 内置 | 实机 |
| **AF-ON 放大修复** | 修正不接 USB 冷开机后，AF-ON 键的放大功能失效 | 内置 | 实机 |
| **按钮分配** | 给 LUT 快捷选择指定按键，支持组合键；可测试任意按键 | 内置 | 实机 |
| **27 种语言** `cn_lang` | 欧版、美版机身显示中文等机内自带语言，不改写机身存储 | 关 | 实机 |
| **设备状态** `hwmon` | 电池图标上显示电量百分比（估算）；查看电压、温度和充电后拍摄张数 | 关 | 实机 |
| **格式化保留** `safefmt` | 原厂「卡格式化」只删照片和视频，保留 Luminol、LUT 和设置 | 关 | 实机格式化 |
| **SD 卡加速** `sd_fix` | 减少 UHS-I 卡进入回放时的停顿，提高供电上限 | 关 | 实机生效，提速幅度未自测 |
| **关机时快门** `shutoff` | 下次关机时合上快门帘，方便换镜头 | 关 | 无实测记录 |

另有 `spktr`（机内胶片模拟，Beta）：不能和 `lut17` 同时使用，要自己生成素材包；在 DC-S5D 上只确认能加载，没有验证成片，HLG 照片输出确认无效。日常使用建议用 `lut17` 加[自己烤的胶片 LUT](docs/FILM_LUT_GUIDE.md)。

## 机内截图

以下都是 DC-S5D 真机截取的画面。取景画面只截到文字图层，灰底是后加的。

| 原厂菜单里的入口 | Luminol 主菜单 | LUT 设置 |
| :---: | :---: | :---: |
| ![原厂「其他」菜单里的 Luminol](docs/images/cam_menu_entry.png) | ![Luminol 主菜单](docs/images/cam_luminol_root.png) | ![LUT 页](docs/images/cam_lut_page.png) |
| **LUT 快捷选择条** | **取景时的 LUT 名和电量百分比** | **视频解锁** |
| ![LUT 快捷选择条](docs/images/cam_lut_picker.png) | ![取景画面](docs/images/cam_liveview.png) | ![视频解锁页](docs/images/cam_video_page.png) |
| **星空追踪** | **设备状态** | **按 `DISP.` 看说明** |
| ![星空追踪页](docs/images/cam_astro_page.png) | ![设备状态页](docs/images/cam_status_page.png) | ![DISP. 说明气泡](docs/images/cam_help.png) |

## 重点功能

### Live ND

把很多张照片平均成一张，水流和人群会变得顺滑，画面亮度和单张相同。

- **不用先选档位**：平均了 N 张就相当于 ND N，什么时候结束由你按快门决定。屏幕右下角的张数就是当前的 ND 数。
- **RAW 也是平均结果**，照片信息里的快门时间记为总曝光时间（实测 2 秒 × 3 张记为 6 秒）。
- **除了开始时的一次暗场，全程电子快门。** 最快每张 1/1.6 秒，实测连续 96 张都完整合成。
- 限制：只能在 M 档用，要上三脚架；单张就已经过曝的光源，平均后会偏品红。

![原厂取较亮与 Luminol 平均的区别](docs/images/livend_diagram.png)

![Live ND 实拍：冰岛海边结霜的溪流](docs/images/livend_sample_iceland.jpg)

DC-S5D 实拍，冰岛。溪水和云成了连续的拖影，结霜的草和石头仍然清晰。做法见[照片管线文档第八节](docs/PHOTO_PIPELINE_GUIDE.md)。

### 星空追踪

拍两张星空照片，相机算出星星移动的方向和速度，之后曝光时移动传感器跟着走。不需要 GPS 和电子罗盘，也能和 Live ND 一起用。

在**模拟星场**上实拍 60 秒（26 mm），星点长宽比的中位数从 10.54 降到 1.07，接近圆点。还没有拍过真实星空，而且这组数据来自改进前的算法。原理、数据和未验证的部分见[星空追踪记录](docs/ASTRO_NOTES.md)。

![60 秒单帧，模拟星场，中心与边角 1:1 对照](docs/images/astro_60s_1to1.jpg)

### 机内直出 LUT

- 支持 `.S5L`、`.VLT` 和 `.CUB`（`.cube` 改名），放进 SD 卡的 `LUT` 文件夹即可。
- 取景时按一个键弹出选择条：后拨轮换 LUT，前拨轮调强度，SET 或半按快门确认。关机重开后保持。
- 高分辨率模式的 JPEG 也会套用。
- 可以[自己烤 16 款胶片模拟 LUT](docs/FILM_LUT_GUIDE.md)。仓库不附带 LUT 文件。
- [`tools/hlg_gainmap.py`](tools/hlg_gainmap.py) 可以在电脑上把套了 LUT 的 JPEG 和机内 HLG 照片合成 Ultra HDR JPEG。

### 全幅 Open Gate 视频

| | 6K OG 缩小录制 | 3K OG |
| :--- | :--- | :--- |
| 读出 | 6K 全幅读出后缩小 | 全幅 2×2 像素合并 |
| 尺寸 | 4608×3072、4224×2816、3840×2560、2880×1920 | 2880×1920 |
| 帧率 | 23.98p | 48p、59.94p |
| 卷帘 | 约 31 ms | 约 14.8 ms（48p）、12.4 ms（59.94p） |
| 码率 | 200M，可降到 150 / 100 / 72M | 固定 200M |

- 两项都只在 **59.94Hz** 系统频率下有效。改完设置后，要在原厂菜单里重新选一次录制质量。
- 60p 会占用 C4K 59.94p 这一档；48p 的文件不能在相机上回放，电脑上正常。
- 数据来自 [s5-unlocker](https://github.com/rileydeacon/s5-unlocker)，写入前逐项核对原厂值，只改内存。**不要和 s5-unlocker 同时使用。**

步骤见[操作手册第 9 节](docs/USER_GUIDE.md)，实现和踩过的坑见[视频解锁记录](docs/VPATCH_OPENGATE_PITFALLS.md)。

### 快速唤醒

以前每次醒来都要等 SD 卡就绪，再重新加载插件和 LUT。现在它们留在内存里，醒来直接启动，稍后再核对卡上的内容。实测 3 次，开机计时约 0.23 秒时 LUT 就绪。

代价是**用读卡器换过文件后，要到第二次开机才用新内容**。设计、每一轮数据和走错的几步见[快速唤醒记录](docs/FAST_WAKE_NOTES.md)。

## 安装与使用

**需要准备**：DC-S5D 或 DC-S5（官方 V2.90）、满电的原厂电池、在相机里格式化过的 SD 卡、USB-C 数据线（只有首次安装要用）。

1. **刷底座（只做一次）**：按[新机部署指南](docs/NEW_CAMERA_DEPLOY_GUIDE.md)操作。工具会先备份机身的出厂校准数据。
   - 已经刷过上游 Luminol 底座的，不用重刷。
   - DC-S5D 的升级包要命名为 `S5D__V30.BIN`，DC-S5 是 `S5___V30.BIN`。刷完重启后删掉它。
2. **构建并写入 SD 卡**（构建环境见 [`AGENTS.md`](AGENTS.md)）：

   ```bash
   python3 tools/build_devkit.py --mod-only
   ```

   ```bash
   python3 tools/deploy_sd.py sync-mods --target /path/to/sd_card
   ```

   照片、LUT、设置和已有的插件列表都会保留。
3. **打开菜单**：MENU → 设置（扳手）→ 其他 → `Luminol`。
4. **打开需要的插件**：默认只开 `lut17` 和 `v_patch`。其余的在「插件列表」里打开，下次开机生效；列表里没有的，先在 SD 卡的 `MODS\LIST.TXT` 里加一行。

**换过卡上的文件之后，要开机两次才生效**：第一次开机后等约 10 秒，再关机、开机。

**恢复原厂**：取出 SD 卡和电池，等几秒装回电池。要彻底还原，把官方 `S5D__V29.bin`（DC-S5 为 `S5___V29.bin`）放进 SD 卡，用原厂菜单更新固件。

## 安全须知

- **不要在 SD 卡上放名为 `MC801e.upd` 的文件**，它会跳过校准数据保护。
- **刷底座时用满电的原厂电池**，中途不要断电或取卡。
- **文件名用 8.3 短名**：主名不超过 8 个字符，后缀不超过 3 个，只用英文、数字和下划线。
- 底座刷写前，电脑端和相机里都有 [Safe-Updater](safe-updater/README.md) 检查，锁定引导、充电芯片和校准分区。插件连续两次启动异常时，会自动退回原厂系统。

这些保护能降低风险，但不能完全消除。本项目仅供个人学习、硬件研究和合法的设备定制，请自行承担风险。

## 已知限制

- 只在一台欧版 DC-S5D 上实测。DC-S5 的官方固件与它逐字节相同，但本仓库没有在 DC-S5 上测过。
- 只支持固件 V2.90。插件启动时会核对固件，不匹配就不启用。
- 5.4K Open Gate 录制会让相机卡死，已从录制质量列表里隐藏。
- 50Hz 下没有 3K Open Gate。
- HLG 照片（`.HSP`）不能在机内套 LUT。
- 电量百分比由电压估算，拍摄时会偏低。

## 技术记录与开发文档

**探索记录**

- [快速唤醒](docs/FAST_WAKE_NOTES.md)：从内存启动的设计、每一轮实机数据和走错的几步
- [星空追踪](docs/ASTRO_NOTES.md)：防抖追星的原理、标定和模拟星场实测
- [视频解锁](docs/VPATCH_OPENGATE_PITFALLS.md)：6K / 3K Open Gate 的实现，以及实机上踩过的坑
- [照片管线](docs/PHOTO_PIPELINE_GUIDE.md)：机内 LUT、Live ND、高分辨率和 HLG 照片的处理流程
- [硬件与固件](docs/S5_HARDWARE_AND_FIRMWARE_ARCH.md)：芯片、内存布局、启动过程和已核对的固件地址

**使用**

- [操作手册](docs/USER_GUIDE.md) · [新机部署与救砖](docs/NEW_CAMERA_DEPLOY_GUIDE.md) · [自己烤胶片 LUT](docs/FILM_LUT_GUIDE.md)

**开发**

- [`AGENTS.md`](AGENTS.md)：开发者和 AI 助手的入口，仓库结构、红线和构建命令
- [写一个插件](docs/PLUGIN_LIFECYCLE_GUIDE.md) · [用 USB 热加载、截图和遥控按键](docs/DEVLINK_USB_PTP.md) · [核心工程手册](docs/DEVKIT_ENGINEERING_GUIDE.md)
- [接口与插件规格](FIRMWARE_FEATURES.md) · [测试与仿真](docs/TESTING_AND_QEMU_GUIDE.md) · [虚拟相机](qemu/README.md) · [Safe-Updater 规范](safe-updater/docs/SPEC.md) · [贡献指南](CONTRIBUTING.md)

## 致谢

本仓库用到了以下作者的工作，感谢他们（名字取自 git 提交记录）：

- **底座、Core 运行时与工具链**：上游 [`LumiMod/Luminol`](https://github.com/LumiMod/Luminol)（MIT 协议）的各位贡献者。
- **`lut17` / `v_patch` / `spktr` / `neontst`**：Liiii 编写，MIDE酱、pandacat、choedak94、iamydp 参与改进；本仓库在此基础上继续修改。
- **`wfm` / `cinhud` / `dualiso` / `shutoff`**：iamydp（上游 [PR #13](https://github.com/LumiMod/Luminol/pull/13)）。
- **`safefmt`（格式化时保留 Luminol 文件）**：思路与原厂格式化流程的固件分析来自 iamydp 在上游 [PR #13](https://github.com/LumiMod/Luminol/pull/13) 中提交、后来撤回的安全格式化插件；本仓库按精简版风格重写并在 DC-S5D 上实测。
- **`hwmon`（设备状态）**：温度传感器地址、电池电压位置与 NTC 换算表的定位来自 iamydp 在 `cinhud` 状态栏里的分析，本仓库在 DC-S5D 上逐项核对后使用。
- **`v_patch` 的 6K OG 超采输出**：尺寸数据来自 Riley Deacon 的 [s5-unlocker](https://github.com/rileydeacon/s5-unlocker)（MIT 协议），本仓库按 Luminol 的方式重写并逐项核对原厂值。
- **`v_patch` 的 3K OG 48p / 59.94p**：改动点与钩子逻辑来自 Riley Deacon 的 [s5-unlocker](https://github.com/rileydeacon/s5-unlocker)（MIT 协议），由 Liiii007 在上游 [PR #110](https://github.com/LumiMod/Luminol/pull/110) 移植到 Luminol；本仓库改写到精简版插件接口，并在 DC-S5D 上实录核对。
- **`timelaps`（定时拍摄曝光）**：cnpg666 的上游 [PR #66](https://github.com/LumiMod/Luminol/pull/66)，包括「立即开始」首张曝光的修复；本仓库改写了菜单。
- **`hhrs`（手持高分辨率）**：本仓库重写，部分固件位置与 cnpg666 的上游 [PR #46](https://github.com/LumiMod/Luminol/pull/46) 交叉核对。
- **`lut17` 的高分辨率 JPEG 支持**：cnpg666 的上游 [PR #65](https://github.com/LumiMod/Luminol/pull/65)。
- **`sd_fix`（SD 卡加速）**：SD 驱动的逆向分析与修复思路来自 mide233（MIDE酱）的上游 [PR #103](https://github.com/LumiMod/Luminol/pull/103)，本仓库改写到精简版插件接口；`tools/s5_dev.py` 写入时不再补发零长度包的修正也来自该 PR。
- **`lut17` 的 4×4 Bayer 防断层**：mide233（MIDE酱）的上游 [PR #104](https://github.com/LumiMod/Luminol/pull/104)，直接合入。
- **胶片模拟**：[spektrafilm](https://github.com/andreavolpato/spektrafilm)（andreavolpato，GPLv3，仓库不附带，需自行下载）。

本仓库沿用 MIT 协议，见 [`LICENSE`](LICENSE)。
