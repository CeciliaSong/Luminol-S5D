# Luminol-S5D — Luminol 松下原厂风格精简版（DC-S5D / DC-S5）

> 本仓库基于 [`LumiMod/Luminol`](https://github.com/LumiMod/Luminol)（MIT 协议），是面向 **Panasonic LUMIX DC-S5D / DC-S5（官方固件 V2.90，`S5D__V29.bin` / `S5___V29.bin` SHA-256 逐字节一致）** 的精简版本，侧重松下原厂风格的界面和日常拍摄用得上的功能，所有功能都在 DC-S5D 真机上验证过。感谢上游打下的底座，适合这个版本的改进会陆续移植过来。
>
> 本仓库以技术路线的探索和展示为主，设计思路、实测数据和走过的弯路都写在 [`docs/`](docs/) 里。主要内容：
>
> 1. **1:1 完整复刻松下原厂菜单视觉与机身操作逻辑（`S5_DK.BIN`）**：基于 `pvc03v` 实机 `20_osdover.bin` FDL 矢量字库、GDB 逆向逐像素校准与 **欧版真机 DC-S5D 实测打磨**，完整搬运松下原厂菜单的**后屏触控跟手高亮与松手进入、EVF/HDMI 视口自动屏蔽后屏触控、三拨盘统一方向、手动 `LVF` 键直通、EVF `1024×768` 等比行高缩放、底行自动整页翻页 + 右上角 `[ 1 ]  [ 2 ]` 数字页签、常驻 `DISP.` 说明气泡、半按快门直出**；同时保留原版 `Minimal` 主题供随时切换。
> 2. **纯 RAM 零 EEPROM 27 国语言解锁（独立插件 `cn_lang.s5p`）**：不触碰机身 EEPROM / NAND，一键解锁全部 27 种机内原生语言（默认 `Stock` 透传，精简 5 项常用列表 + 一键展开全 27 国 100% 原生文字），搭配独立 SC FDL 字体引擎与 **英文 / 简体中文** 内置 UI 联动，不加载插件即恢复原厂。
> 3. **原厂菜单里没有的拍摄功能**：**免 GPS/指南针 3 轴机身防抖赤道仪 + 全局长曝光倒计时（`astro`）**、电子快门 RAW Live ND 及总曝光 EXIF（`lvcnd`）、ROM 校准电量百分比角标（`hwmon`）、手持高分辨率（`hhrs`）、机内直出 LUT 与原厂格调式选择条（`lut17`）、延时曝光自动规则（`timelaps`）、6K Open Gate 超采小尺寸输出（`v_patch`），全部以原厂菜单样式呈现、DC-S5D 实拍验证。

**零重刷无缝切换**：已刷入官方 `LumiMod/Luminol` 底座的用户**无需重刷机身固件**，只需将 SD 卡根目录的 `S5_DK.BIN` 替换为本仓库构建版本即可立即体验原厂风格 UI（不习惯随时换回官方 `S5_DK.BIN`，**取出 SD 卡和电池、等几秒装回电池，就回到原厂系统**）。

---

## 界面预览（`960×640` QEMU OpenVG 仿真截图）

> **字体说明**：以下预览图由 L2 QEMU OpenVG 仿真画布截取（仿真环境使用宿主系统替代字体，字形/字宽与真机存在差异）；在真实 DC-S5D / DC-S5 机身上运行时，全部文字均直接调用机内 `20_osdover.bin` 原厂松下 FDL 矢量字库渲染，与松下官方菜单字体 100% 一致。

| S5 Sub-Page 原厂风格主菜单 | 常驻 `DISP.` 锚定说明气泡（简体中文） |
| :---: | :---: |
| ![S5 Sub-Page 主菜单](docs/images/ui_root_subpage.png) | ![常驻 DISP. 说明气泡](docs/images/ui_disp_help_sc.png) |

| 27 国原生文字语言抽屉（零缺字方块） | 15 段竖直琥珀量条（`Headphone Volume` 规范） |
| :---: | :---: |
| ![27 国原生文字语言抽屉](docs/images/ui_lang_27_drawer.png) | ![15 段竖直琥珀量条](docs/images/ui_int_gauge.png) |

| 多语言实时联动（日本語 / 繁中 / 简中 / EN） | 原厂居中确认弹窗（80% 压暗遮罩） |
| :---: | :---: |
| ![多语言实时联动](docs/images/ui_lang_ja.png) | ![原厂居中确认弹窗](docs/images/ui_modal_dialog.png) |

---

## 本分支核心定制亮点

### 1. 1:1 完整搬运松下原厂菜单逻辑与触控体验（`S5 Sub-Page` & `Minimal`）
通过本地 `pvc03v` 全启动链仿真、GDB 实测松下 `05_postboot1` 官方 OSD 文本管线（`720×480` 逻辑坐标系 × `4/3` OpenVG 矩阵缩放）与 **欧版真机 DC-S5D 实拍验证**，不仅在视觉上与真机 `S5D__V29.bin` 达到 **0–1 px 误差级对齐**，更**完整复现了松下原厂菜单的按键、拨盘、EVF 与后屏触控全套逻辑**：
- **原厂子页面体系（`S5 Sub-Page`，默认主题）**：1:1 复刻官方 `Power Save Mode` 与 `Monitor / Display` 视觉及分页规范——纯黑底、6 行斑马纹列表、`#468CFF` Setup 蓝标题、`#FFB316` 琥珀高亮条、贴底 `∩` 拱形 `↩` 返回角标、无冗余右侧滚动条；按到第 1 页底行再按「下」自动整页翻至第 2 页，长名称与状态栏支持 **原厂自适应单行（`48u`）/ 双行（`32u`）均衡换行**，告别超长 LUT 名与状态文字截断。
- **1:1 原厂后屏触控与 EVF 自动屏蔽（`0x06475BCC`）**：完整搬运松下原厂菜单触控逻辑——**手指按下即高亮对应行，在任意列表 / 选项抽屉 / 弹窗上滑动时琥珀高亮实时平滑跟随手指，松手进入当前高亮项（滑出目标区松手即取消）**；仅在后背 LCD（`960×640`）视口下启用触控，**无论是 `AUTO` 眼感应贴眼切 EVF、手动切`仅 EVF`（`1024×768`）还是外接 HDMI，均自动屏蔽后屏触控防误触**；多页全屏列表在右上角提供 1:1 原厂 `48×48` 数字页签 **`[ 1 ]  [ 2 ]`** 一键直跳整页，15 段竖直量条支持直接点按/拖动实时调值。
- **三拨盘统一方向、手动 `LVF` 直通 & EVF 等比缩放**：实机对齐前拨盘、后上拨盘、后控制轮三组物理拨盘方向（顺时针一律向下滚动 / 数值增加）；打开 Luminol 菜单时按机身 `LVF` 键直接透传切换 LCD/EVF 不退菜单；EVF `1024×768`（4:3）下自动采用 `98 px` 等比行高缩放。
- **拍摄优先直出 & 原厂常驻 `DISP.`**：任意 Luminol 界面下**半按快门 / 全按快门 / 按红点录像键**均自动保存配置并立即透传退回 Live View 取景；按机身 `DISP.` 键弹出无全屏遮罩的 `603×284` 锚定说明气泡（`3px #BEBEBE` 边框 + 右下 `[DISP. ×]` 徽标），**保持常驻并随上下翻行实时切换说明**（底部行自动向上翻转，再按 `DISP.` 或返回关闭）。
- **右侧选项抽屉、15 段竖直量条、原厂弹窗 & `Minimal` 双主题**：复刻官方 `Sleep Mode` 右侧滚动抽屉、官方 `Headphone Volume` 15 段竖直琥珀量条与 `80%` 压暗遮罩居中提示/确认弹窗；可在 `System Setup -> UI Style` 随时切换 `S5 Sub-Page`（原厂子页）与原版 `Minimal`；

### 2. 纯 RAM 零 EEPROM 27 国语言解锁插件（`cn_lang.s5p`）
- **原理解耦，严格零写盘**：松下 `20_osdover.bin` 固件包内本身已完整内置 27 种可用语言（每语种 13,622 条 UTF-16LE）及 8 组区域 FDL 矢量字库。`cn_lang.s5p` 仅在纯 RAM 中通过自愈 Hook 拦截 `05_postboot1` 的语言读取与切换入口（`0x0727B8F4` / `0x073635D8` -> `0x0736368A`），**全程 Zero-EEPROM、Zero-NAND**。
- **精简 5 项 + 一键展开 27 国原生文字**：默认 `Stock` 直通原厂，`Language Override` 精简列表提供 `Stock / 简体中文 / 繁體中文 / 日本語 / English` 五项一屏直达；开启 `Extended Languages` 后实时展开全部 **27 种机内语言**——全部 27 语种在任意系统语言下均以 **100% 真实母语文字** 显示（8 种区域字库语种由内置 OpenVG 矢量路径渲染，零缺字方块）。
- **独立 SC FDL 字体引擎与双语精简**：复用上游独立简体中文 FDL 字体上下文，即使机身处于英文/日文等任意语言，Luminol 菜单与插件中文文字均清晰显示零缺字；Core 与全部插件界面均提供 **英文 + 简体中文** 两套文案，随相机语言即时切换（其余语言显示英文，品牌名 `Luminol` 保持不变），用词参照机内原厂菜单；在松下原厂 **「设置 → 语言」** 手动切换语言时自动优先听从原厂并解除插件覆盖。
### 3. 拍摄功能：3 轴 IBIS 赤道仪、Live ND、手持高分辨率与机内 LUT
- **宾得式 3 轴机身防抖赤道仪 + 全局长曝光倒计时（`astro.s5p`）**：免 GPS、免电子罗盘，用两张短曝光照片提取 Q12 星点质心，以双精度拟合 X / Y 平移与 Roll 场旋，后续拍摄中通过多帧最小二乘法（`AstroDynOls`）持续微调速率，60 Hz 防抖控制仍使用整数运算。曝光开始时先对称预置到 `-T/2` 起点、扫过光学中心到 `+T/2`（26mm 下最长安全跟踪约 6.5 分钟），支持单帧长曝、延时摄影逐帧重置以及 Live View Composite（Live ND）跨帧连续跟踪，并在取景器提供常驻 IBIS 行程进度条与 `距限` 读数；同时内置**全局长曝光倒计时**（1:1 复刻松下原厂慢速曝光降噪暗灰风格 `#000000` + `#3C3C3C`，去掉提示文字只留居中剩余秒数，关闭赤道仪同样对 `≥3"` 单帧长曝生效）。
  - **DC-S5D 60 秒连续单帧实测对照（26mm / F16 / ISO 100，3,842 次 60 Hz IBIS 更新）**：全场 227 颗星中 **226 颗（99.6%）明显变圆**，全场中位长宽比 **`10.54× → 1.07×`**（中心 `10.28× → 1.05×`，四角 `10.44× → 1.27×`），边角场旋 **`8.29 px → 0.65 px`**。
  - **DC-S5D Live ND 协同实测（26mm / 4"×2 17-bit Mean）**：中位长宽比 **`3.34× → 1.17×`**，中心与边角星点均收敛为清晰针点。

  ![60秒连续单帧 3轴IBIS赤道仪 1:1 中心与边角实拍对照](docs/images/astro_60s_1to1.jpg)

  ![Live ND + 机内动态OLS 1:1 中心与边角实拍对照](docs/images/astro_livend_1to1.png)

- **电子快门 RAW Live ND（`lvcnd.s5p`）**：把原厂「实时视图合成」的逐帧取亮换成逐帧等权平均（第 N 帧以 1/N 的权重并入，像素取整用随机舍入，长期平均不偏暗也不偏亮），**JPEG 与 RW2 都是平均结果，且自动将 EXIF `ExposureTime` 修正为 `N × T_frame` 总曝光时长（绑定元数据实例防串片）**。**没有预设的 ND 档位**：不像 OM System（原奥林巴斯）的 Live ND 那样先选好 ND8、ND64 之类的档位，这里的等效档数由实际平均的帧数决定，拍得越久档数越高，什么时候结束由你按快门决定：平均 N 帧就是 ND N（原厂右下角显示的张数，如 96 帧 = ND96 ≈ 6.5 档），画面亮度与单帧相同；顺滑程度取决于总时长。替换的是原厂三核并行的合成函数；DC-S5D 实测在最快的每帧 1/1.6 秒下（连续 96 帧）每帧都完整合成。每次合成结束时在 Luminol 运行日志（内存环形日志，`tools/s5_dev.py log` 读取）记一行帧数和「被打断的帧数」（某帧没算完就被下一帧打断，正常为 0）；机身固件不匹配时「合成方式」显示「未启用(固件不匹配)」。开始合成时原厂仍用机械快门拍一次暗场，之后全程电子快门。菜单可在「取较亮（原厂）/ 平均（Live ND）」之间切换。每帧权重的定点精度随帧数自动提高，始终约 16 位有效数字：10 万帧内各帧权重偏差 ≤ 0.01%，100 万帧 ≤ 0.05%。每帧 1/1.3 秒及更慢时自动改用 17 位累加（旁路缓冲多存 3 位），长合成的暗部取整噪声降到 14 位时的约 1/3–1/5（镜头盖实测 1 秒 × 100 帧，暗部总噪声约低 5%，余下的主要是原厂单张暗场的噪声）；更快的快门来不及，自动保持 14 位，不会打断任何一帧。已知限制：单帧已过曝的高光（如手电直射）平均后会偏品红，降低单帧曝光即可避免。

  ![Live ND 示意：原厂取较亮 vs Luminol 平均](docs/images/livend_diagram.png)

  ![Live ND 实拍：冰岛海边结霜的溪流](docs/images/livend_sample_iceland.jpg)

  DC-S5D 实拍样张（冰岛，Live ND 平均模式）：溪水和云被平均成连续的拖影，结霜的草和石头仍然清晰。

- **手持高分辨率（`hhrs.s5p`）**：在原厂 8 帧高分辨率流程上打开类似 S5II 的手持模式，并扩展可用曝光范围（更长快门、更高 ISO）。原厂为 S5II 预留的 16 帧手持合成在 DC-S5D 上实测会卡死在合成阶段（硬件不支持），已移除。
- **机内直出 LUT（`lut17.s5p`）**：
  - 取景时按快捷键（默认 AF 模式键，可改为 REC / Fn2 / DISP / Fn1）弹出**仿原厂「照片格调」样式的 LUT 选择条**：后拨轮切 LUT、前拨轮调强度，SET 或半按快门确认，返回键取消并恢复原值；选择会自动存盘，关机重开后保持。
  - 左上角原厂描边字显示当前 `LUT 名称`，只在原厂信息层显示时出现，遇到降噪倒计时等原厂全屏画面自动隐藏。
  - 支持 33³ 高精度直出（每张 JPEG 仅比 17³ 多约 25 ms），高分辨率模式的主图也会套用 LUT。
  - [`tools/hlg_gainmap.py`](tools/hlg_gainmap.py) 可把套了 LUT 的 JPEG 与机内 HLG `.HSP` 合成 Ultra HDR JPEG。
- **自己烤胶片模拟 LUT（spektrafilm）**：仓库不附带 LUT 文件，但可以用开源胶片模拟器 [spektrafilm](https://github.com/andreavolpato/spektrafilm)（GPLv3，需自行下载）在电脑上烤出真实胶片光谱模拟的 33³ `.S5L`。[`tools/bake_spektra_s5l.py`](tools/bake_spektra_s5l.py) 的 `--neutral-tone` 会保留胶片颜色，只把明暗曲线换成适合叠在相机 JPEG 上的温和 S 曲线（不加的话负片会发暗发灰）。
  1. 准备环境（只需一次）：

     ```bash
     git clone --depth 1 https://github.com/andreavolpato/spektrafilm ../spektrafilm
     python3 -m venv ../spkvenv && ../spkvenv/bin/pip install "numpy~=2.4" "scipy~=1.17" "colour-science~=0.4.6" "scikit-image~=0.26" "matplotlib~=3.10" "opt-einsum~=3.4.0" numba
     ```

  2. 烤一款（例：Portra 400）：

     ```bash
     ../spkvenv/bin/python tools/bake_spektra_s5l.py --spektra-src ../spektrafilm --film kodak_portra_400 --input-cs srgb --sdr-stops=0 --size 33 --neutral-tone 0.2 --title "Kodak Portra 400" --out 016.S5L
     ```

  3. 换下表的 `--film` 和附加参数即可烤其他胶片；文件名按想要的顺序编号（`001.S5L`、`002.S5L`…），复制到 SD 卡 `LUT\` 后重启相机。

     | 胶片 | `--film` | 附加参数 |
     | :--- | :--- | :--- |
     | Fuji Provia 100F | `fujifilm_provia_100f` | `--scan-film --neutral-tone 0.35 --sat 1.1` |
     | Fuji Velvia 100 | `fujifilm_velvia_100` | `--scan-film --neutral-tone 0.45 --sat 1.4` |
     | Kodak Kodachrome 64 | `kodak_kodachrome_64` | `--scan-film --neutral-tone 0.45 --sat 1.15` |
     | Kodak Ektachrome E100 | `kodak_ektachrome_100` | `--scan-film --neutral-tone 0.35 --sat 1.1` |
     | Fuji Superia X-TRA 400 / Pro 400H / C200 | `fujifilm_xtra_400` / `fujifilm_pro_400h` / `fujifilm_c200` | `--neutral-tone 0.2` |
     | Kodak Portra 160 / 400 / 800 | `kodak_portra_160` / `kodak_portra_400` / `kodak_portra_800` | `--neutral-tone 0.2` |
     | Kodak Gold 200 / UltraMax 400 | `kodak_gold_200` / `kodak_ultramax_400` | `--neutral-tone 0.2` |
     | Kodak Ektar 100 | `kodak_ektar_100` | `--neutral-tone 0.2 --sat 1.1` |
     | Kodak Vision3 50D / 250D / 500T（电影负片） | `kodak_vision3_50d` / `kodak_vision3_250d` / `kodak_vision3_500t` | `--print kodak_2383 --neutral-tone 0.2` |

  4. 上面 16 款的效果预览（同一张色卡依次套用，左上角是原图）。`--neutral-tone` 让所有胶片的灰阶一致，区别主要在颜色：正片（Velvia、Kodachrome）最明显，同一家族的负片（Portra 800 与 UltraMax、Vision3 50D 与 250D）在模拟数据里本身就很接近：

     ![spektrafilm 胶片 LUT 预览](docs/images/film_pack_preview.jpg)
- **延时曝光自动规则（`timelaps.s5p`）**：原厂延时拍摄下的 A 档 + 自动 ISO 曝光规则（移植自上游 #66，含 cnpg666 对「立即开始」首张曝光的修复），以原生 Luminol 菜单行呈现。
- **AF-ON 冷启动放大修复（Core）**：修复不连 USB 冷开机后 AF-ON 键放大失效、需先切一次 AF-S/AF-C 的问题。

- **快速唤醒（Core）**：Luminol、插件和当前 LUT 在睡眠和关机时留在内存里，醒来不用等 SD 卡。DC-S5D 实测 3 次，开机计时约 0.23 秒时 LUT 就绪。用读卡器换过文件后，要到第二次开机才用新内容。设计和实测数据见 [`docs/FAST_WAKE_NOTES.md`](docs/FAST_WAKE_NOTES.md)。

### 4. 视频：6K Open Gate 超采输出（`v_patch.s5p`，实验）
- **是什么**：传感器照常按 6K Open Gate 全幅读出，相机内部缩小成更小的尺寸再编码。比直接录小尺寸更细腻（超采），文件也比 6K 小，是画质和存储之间的一个甜点档。
- **可选尺寸**：`6K（原厂）5952×3968` / `4.6K 4608×3072` / `4.2K 4224×2816` / `3.84K 3840×2560` / `2.88K 2880×1920`，都是 3:2 全幅。码率可以另外往下调：`200M（原厂）/ 150M / 100M / 72M`。
- **DC-S5D 实测**：3.84K 录出 3840×2560、23.976p、HEVC 10-bit；选 100M 实测约 97M，长录正常；选回 6K 后完整还原 5952×3968。
- **限制**：只对 **59.94Hz 系统频率下的 6K OG 23.98p** 生效（欧版机也可以把系统频率切到 59.94Hz）；需要先在同一页打开「解锁 6K/5.4K OpenGate」。果冻效应和 6K OG 一样。
- **怎么用**：Luminol 菜单 → 视频解锁 → 「6K OG 超采输出」选尺寸 →（可选）「6K OG 码率」→ 原厂视频菜单里把录像画质**重新选一次** 6K OG 23.98p。详细步骤见 [`docs/USER_GUIDE.md`](docs/USER_GUIDE.md) 第 9.1 节。
- **实现方式**：尺寸数据改编自 [rileydeacon/s5-unlocker](https://github.com/rileydeacon/s5-unlocker)（MIT，源码里保留了版权声明），做法上按 Luminol 的规矩重新实现：
  - **只改内存**：不往机身内部存储写加载器，也不改任何代码跳转；关机、卸载插件或选回 6K 就逐字还原原厂值。
  - **先核对再写**：写入前逐个核对 60 处原厂值（编码描述符、双核分片、宽高立即数），有一处对不上就不启用。
  - **和 Luminol 共存**：不需要 s5-unlocker 的加载器（它的加载地址正好落在 Luminol 插件区，两者不能同时跑），做成 `v_patch` 里的一个菜单项。
  - **码率只降不升**：不碰 6K 编码器的码率红线。

### 5. 视频：3K Open Gate 48p / 59.94p（`v_patch.s5p`，实验，默认关）
- **是什么**：全幅 3:2 的高帧率。传感器用 2×2 像素合并读出整个画幅，录 2880×1920 的 10-bit HEVC（原厂 200M），不用再为 60p 接受 APS-C 裁切。卷帘约 12.4 ms（59.94p）/ 14.8 ms（48p），比 6K OG 23.98p 的约 31 ms 快一倍多。
- **菜单**：Luminol → 视频解锁 → 「3K OG」四选一：`关` / `48p` / `60p` / `全部`。只在 59.94Hz 系统频率下生效。
  - **48p**：在录制质量列表里**新增**一档（图标写着 `4K 48p 420/10-L`，在 4K 24p 后面），不占用原厂档位。
  - **60p**：**借用** C4K 59.94p 这一档，开着时这一档录出来就是 3K OG，关掉才恢复。
  - **没有 50p**：上游还支持 50Hz 下借用 C4K 50p，本仓库关掉了。DC-S5D 切到 50Hz 后录制质量列表显示不出来（卸载 v_patch 也一样，原因还没查明），这一档没法选，就不做了。
- **确认方法**：菜单图标还是写 C4K / 4K，取景左上角也仍显示 `APS-C`，这些都不准；看录制质量的说明文字，显示 `2880x1920(3:2),...` 就对了。
- **DC-S5D 实测（2026-12-12）**：
  - 59.94p：2880×1920、HEVC Main 10、`60000/1001`，约 192M，16 秒 990 帧无丢帧。
  - 48p：2880×1920、HEVC Main 10、`48/1`，约 178M。
  - 和原厂 C4K 59.94p（APS-C）同机位对比，3K 两档的水平视角都是它的 **1.455 倍**（特征点匹配算出），确实是全宽。
- **限制**：需要打开「视频规格与时长解锁」；切换后要**重新选一次**录制质量；码率固定原厂 200M；录像中不能切换。
- **48p 不能在机内回放**：48p 是真 48.00 帧（原厂只有 47.95），相机回放会提示「此动态图像无法播放」，文件本身完好，电脑上能正常播放和剪辑。59.94p 用的是原厂帧率，不受影响。
- **实现方式**：数据与钩子逻辑来自 [rileydeacon/s5-unlocker](https://github.com/rileydeacon/s5-unlocker)（MIT），由上游 [PR #110](https://github.com/LumiMod/Luminol/pull/110) 移植到 Luminol，本仓库再改写到精简版插件接口：
  - **只改内存**：共 60 处数据（48p 39 / 59.94p 21）、2 段说明文字、20 处单条指令跳转、1 个取景比例钩子，以及 48p 需要的克隆时序表与扩展的传感器目录（放在 Core 保留内存 `0x07201940`，不随插件卸载清零）；关掉开关、卸载插件或关机都会逐字还原。
  - **先核对再写**：写入前逐个核对原厂值，有一处对不上就不启用；录像中不改。
  - **自动修复**：开着的时候每 200 ms 检查一次后加载的固件分区（回放、切换系统频率后它们会被重新加载成原厂），被还原了就重新写入。

---

## 完整内置功能模块总览

| 功能模块 | 带来的机身体验 | 默认状态 |
| :--- | :--- | :---: |
| **1:1 原厂观感菜单 (`Luminol`)** | 在机身 **「MENU → Setup（扳手）→ Others → `Luminol`」** 打开原生矢量字库控制面板，支持 `S5 Sub-Page` / `Minimal` 双主题、后屏跟手触控（EVF/HDMI 自动屏蔽）、三拨盘统一、右侧抽屉、15 段竖直量条与常驻 `DISP.` 帮助气泡 | 内置 |
| **纯 RAM 多语言解锁 (`cn_lang`)** | 欧版/美版 S5D / S5 纯内存解锁原生 27 国系统语言（含简体中文 / 繁体中文 / 日语 / 英语等），Zero-EEPROM / Zero-NAND，默认 `Stock` 直通，不加载插件即还原 | 可选开启 |
| **实时 3D LUT 直出与监看 (`lut17`)** | 支持直接读取 SD 卡 `.S5L` / `.VLT` / `.CUB`（或用 [`tools/bake_s5l.py`](tools/bake_s5l.py) 预烘焙），提供 **17³ / 33³ 机内直出 JPEG**（含高分辨率主图）、实时取景 ISP 同步预览、回放防双 LUT、**仿原厂照片格调选择条**（拨轮切换 / 调强度，自动存盘）、原厂描边字 LUT 标签与复古日期水印 | 默认启用 |
| **电子快门 RAW Live ND (`lvcnd`)** | 原厂「实时视图合成」改为逐帧等权平均：平均 N 帧 = ND N（没有预设档位）、电子快门、JPEG 与 RW2 都是平均结果，菜单一键切回原厂取亮（100 万帧内各帧权重偏差 ≤ 0.05%） | 可选开启 |
| **手持高分辨率 (`hhrs`)** | 原厂 8 帧高分辨率的手持模式 + 扩展曝光范围 | 可选开启 |
| **延时曝光规则 (`timelaps`)** | 延时拍摄下的 A 档 + 自动 ISO 曝光规则 | 可选开启 |
| **关机关闭快门帘 (`shutoff`)** | 关机时一次性合上快门帘保护传感器，零 SD 读写 | 可选开启 |
| **格式化时保留 Luminol 文件 (`safefmt`)** | 原厂「卡格式化」只删除 `DCIM`（照片、视频）和回放缩略图缓存，保留内核、插件、LUT 与设置；写保护、未格式化或损坏的卡仍走原厂完整格式化，菜单一项可切回原厂 | 可选开启 |
| **设备状态 (`hwmon`)** | Luminol 菜单里一页实时显示：按电压和锂电池放电曲线估算的电量（平滑处理，原厂没有精确百分比）、电池电压、主板 / 机身 / 电池温度与充电后拍摄张数（开机时电压比之前最低值高 0.3 V 以上即视为充过电）；无 Hook | 可选开启 |
| **视频规格与时长解锁 (`v_patch`)** | 原地内存补丁（机内实时开关，关机/卸载自动还原）：解除录制时长限制，开放 **6K Open Gate / 5.9K**、多档码率上限与 **4K/C4K 400M 4:2:2 10-bit ALL-I**；解锁的 MOV 规格并入原厂画质列表排序，另有实验性 6K Open Gate 超采输出尺寸和 **3K Open Gate 48p / 59.94p**（全幅 2880×1920） | 默认启用 |
| **SD 卡加速 (`sd_fix`)** | 修正原厂 SD 驱动的两处问题：UHS-I 卡每次进回放都被误判成 UHS-II 而断电重挂（约 0.6 秒卡顿），以及 UHS-I 供电档位被限在 200 mA；另外修正卡槽 1 把 UHS-I 卡记成 UHS-II 的模式缓存。三项都可单独关闭 | 可选开启 |
| **硬件波形图与矢量示波器 (`wfm`)** | 直驱 Venus Engine 硬件示波器（`AVIO_SetWfm`，零 CPU 像素开销），支持亮度波形图 / 矢量示波器、多尺寸、硬件透明度（100%/75%/50%）、四角停靠与 LCD/EVF 自适应 | 可选开启 |
| **录制监控 HUD / 双原生 ISO (`cinhud` / `dualiso`)** | `cinhud` 提供录制红框、多画幅辅助线与温控/电量/计时状态栏；`dualiso` 基于 32-bit 原子 CAS 手动锁定低/高双原生 ISO 档位 | 可选开启 |
| **SpektraFilm 物理胶片模拟 (`spktr`) [Beta]** | 81 波长全光谱物理胶片/放大机/相纸/扫描仪引擎（20 款胶卷 × 8 款相纸、10-bit HLG `.HSP`、9³ 实时监看与 JSON 配方库），与 `lut17` 互斥，需配合 [`tools/pack_spektra.py`](tools/pack_spektra.py) 生成 `A:\SPK\` 资产包 | 可选开启（Beta） |
| **安全可逆的热插拔体验** | 底座仅刷一次；更换或更新 SD 卡核心与插件后**正常开关机即热生效（免拔电池）**；内置异常重启自动熔断与离线救砖兜底 | 内置 |

---

## 相机用户快速上手

> 📖 **第一次用、不熟悉命令行？直接看 [`傻瓜操作手册`](docs/USER_GUIDE.md)**：每个功能都写成「按哪个键、看到什么、下一步做什么」，照着做就行。

### 1. 适用机型与准备
- **适用设备**：Panasonic LUMIX **DC-S5D / DC-S5**（官方 V2.90 固件，`S5D__V29.bin` 与 `S5___V29.bin` 二进制完全一致；**已在欧版实机 DC-S5D 上完成底座刷入与全插件实测**）。
- **必备物品**：满电原厂电池（电量 `>= 80%`）、**在松下机身内格式化过的 SD 卡**（FAT32 或 exFAT）、USB-C 数据线（仅首次解锁底座需要一次）。
- **DC-S5D 首次刷底座文件名提示**：DC-S5D 机身 `eep_fix` 型号前缀为 `S5D__`，首次刷底座时放在 SD 卡根目录的升级包需命名为 **`S5D__V30.BIN`**（DC-S5 为 `S5___V30.BIN`），刷完重启后记得删除该升级包。

### 2. 新机首次安装（仅需一次）
首次从官方 V2.90 安装底座固件前，工具会强制先备份你的 **机身唯一出厂校准数据（EEPROM）**，并通过 Safe-Updater 安全校验与纯内存解锁引导你从相机官方菜单完成刷入。

👉 **完整图文步骤、备份命令与应急救砖请直接阅读：[`新机部署与应急救砖指南`](docs/NEW_CAMERA_DEPLOY_GUIDE.md)**

### 3. 日常使用、开关语言/插件与热更新
- **打开菜单**：插好配完的 SD 卡开机，进入 **MENU → Setup（扳手图标）→ Others → `Luminol`**。
- **触控操作**：在相机后屏**按下即高亮对应行，任意列表 / 抽屉 / 弹窗上滑动手指琥珀高亮实时跟随，松手进入当前高亮项（滑出目标区松手取消）**；超过 6 行的全屏多页列表可通过右上角松下原厂数字页签 **`[ 1 ]  [ 2 ]`** 一键直跳翻页；数值抽屉支持直接点按/拖动量条或点击右侧 `∧`/`∨` 箭头，再次点按当前刻度位置（或顶部数值）确认，点左侧返回取消。
- **快门直出 & 帮助**：任意界面**半按/全按快门或按录像键**立即保存设置并退回取景拍照；按 **`DISP.`** 开启常驻说明气泡，上下移动光标实时刷新说明。
- **切换机身语言**：进入 `Language`（语言）→ `Display Language`（显示语言）选择语言。开启 `More Languages`（更多语言）可浏览全部 27 种，`Apply Now`（立即应用）可重新应用所选语言。
- **切换 UI 风格与查看帮助**：在 `System Setup -> UI Style` 可切换 `S5 Sub-Page` / `Minimal`；在任意条目上按机身 **`DISP.`** 键即可查看说明气泡。
- **导入自定义 LUT**：将 `.cube` / `.vlt` 滤镜放入 SD 卡 `LUT\` 目录（或用 [`tools/bake_s5l.py`](tools/bake_s5l.py) 预烘焙为短文件名 `.S5L`，如 `001.S5L`，推荐 `--size 33`）即可在机内选用。想要真实胶片模拟，见上文「自己烤胶片模拟 LUT」。
- **开关或排序插件**：编辑 SD 卡中的 `MODS\LIST.TXT`（默认启用 `lut17.s5p`、`v_patch.s5p`，其余插件取消 `#` 注释即可启用），每行一个插件文件名，加 `#` 注释即可停用，调换顺序即改变菜单顺序。也可以在机内「Luminol → 全局设置 → 插件列表」逐个开关：关闭立即卸载，开启在下次开机生效，设置保留。
- **一键热更新 SD 卡**：后续升级核心 UI 或插件无需重刷机身固件，同步 SD 卡后开关机两次即可生效（第一次开机后等约 10 秒；保留照片、LUT 与 KV 配置）：
  ```bash
  # 默认同步 S5_DK.BIN 与全部插件并保留现有 LIST.TXT
  python3 tools/deploy_sd.py sync-mods --target /path/to/sd_card
  ```
- **一键恢复原厂**：
  - 临时恢复：取出 SD 卡，再取出电池等几秒装回，即回到原厂欧版系统。不取电池也可以：取出卡后开机等约 10 秒，关机再开机（见[快速唤醒记录](docs/FAST_WAKE_NOTES.md)）；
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
- **⚡ USB-C PTP 零拔卡热加载与实时调试（DevLink）**：[`docs/DEVLINK_USB_PTP.md`](docs/DEVLINK_USB_PTP.md) — `PC (Tether)` 联机配置、Linux udev 免 `sudo` 规则、`s5_dev.py` 命令速查（含 `press` 远程按原厂实体键，供 agent 真机自动化测试）与 `0x9D01..0x9D0C` 协议规范
- **🛠️ 核心工程、铁律与领域剧本**：[`docs/DEVKIT_ENGINEERING_GUIDE.md`](docs/DEVKIT_ENGINEERING_GUIDE.md) — 权威内存地图、15 条硬件铁律、Hook/OpenVG/FDL/休眠与关机生命周期、视频/LUT/CDU/NEON 实战与 16 条历史踩坑录
- **⏱️ 快速唤醒探索记录**：[`docs/FAST_WAKE_NOTES.md`](docs/FAST_WAKE_NOTES.md) — 从内存启动的设计、每一轮实机数据、走错的几步和未验证项
- **📸 照片处理管线与公共 SDK 指南**：[`docs/PHOTO_PIPELINE_GUIDE.md`](docs/PHOTO_PIPELINE_GUIDE.md) — Still DAG 串行化、CDU 8 槽 LRU 精确一次切片、Live View/回放 AVIO 状态机与 3 核 SMP 零开销 SDK 规范
- **🎬 6K Open Gate 与 400M ALL-I 视频解锁踩坑总录**：[`docs/VPATCH_OPENGATE_PITFALLS.md`](docs/VPATCH_OPENGATE_PITFALLS.md) — 原地直接写内存架构、6 大实机踩坑根因、4K ALL-I vs 6K HEVC 编码器/VCL 池对比与开发红线
- **📐 ABI 线格式与系统接口参考**：[`FIRMWARE_FEATURES.md`](FIRMWARE_FEATURES.md) — `S5DK`/`S5P1` 二进制头、`S5CoreApi` 全量 vtable、状态/错误码与内置插件规格
- **🧪 自动化测试与双层 QEMU 仿真**：[`docs/TESTING_AND_QEMU_GUIDE.md`](docs/TESTING_AND_QEMU_GUIDE.md) · [`qemu/README.md`](qemu/README.md) — L0–L3 验证金字塔、9 大 QEMU 套件与 `pvc03v` 全启动链模型
- **🔬 硬件架构与原生固件符号字典**：[`docs/S5_HARDWARE_AND_FIRMWARE_ARCH.md`](docs/S5_HARDWARE_AND_FIRMWARE_ARCH.md) — SoC、MMU、MMIO、UPD-v2 48 分区、启动链与已核验固件地址
- **🛡️ 防变砖安全规范（Safe-Updater v2.1）**：[`safe-updater/docs/SPEC.md`](safe-updater/docs/SPEC.md) — 23 硬锁分区、48 核心保护区与机内硬门禁实现细节

---

## 致谢

本仓库用到了以下作者的工作，感谢他们（名字取自 git 提交记录）：

- **底座、Core 运行时与工具链**：上游 [`LumiMod/Luminol`](https://github.com/LumiMod/Luminol)（MIT 协议）的各位贡献者。
- **`lut17` / `v_patch` / `spktr` / `neontst`**：Liiii 编写，MIDE酱、pandacat、choedak94、iamydp 参与改进；本仓库在此基础上继续修改。
- **`wfm` / `cinhud` / `dualiso` / `shutoff`**：iamydp（上游 [PR #13](https://github.com/LumiMod/Luminol/pull/13)）。
- **`safefmt`（格式化时保留 Luminol 文件）**：思路与原厂格式化流程的固件分析来自 iamydp 在上游 [PR #13](https://github.com/LumiMod/Luminol/pull/13) 中提交、后来撤回的安全格式化插件；本仓库按精简版风格重写并在 DC-S5D 上实测。
- **`hwmon`（设备状态）**：温度传感器地址、电池电压位置与 NTC 换算表的定位来自 iamydp 在 `cinhud` 状态栏里的分析，本仓库在 DC-S5D 上逐项核对后使用。
- **`v_patch` 的 6K OG 超采输出**：尺寸数据来自 Riley Deacon 的 [s5-unlocker](https://github.com/rileydeacon/s5-unlocker)（MIT 协议），本仓库按 Luminol 的方式重写并逐项核对原厂值。
- **`v_patch` 的 3K OG 48p / 59.94p**：改动点与钩子逻辑来自 Riley Deacon 的 [s5-unlocker](https://github.com/rileydeacon/s5-unlocker)（MIT 协议），由 Liiii007 在上游 [PR #110](https://github.com/LumiMod/Luminol/pull/110) 移植到 Luminol；本仓库改写到精简版插件接口，并在 DC-S5D 上实录核对。
- **`sd_fix`（SD 卡加速）**：SD 驱动的逆向分析与修复思路来自 mide233（MIDE酱）的上游 [PR #103](https://github.com/LumiMod/Luminol/pull/103)，本仓库改写到精简版插件接口；`tools/s5_dev.py` 写入时不再补发零长度包的修正也来自该 PR。
- **`lut17` 的 4×4 Bayer 防断层**：mide233（MIDE酱）的上游 [PR #104](https://github.com/LumiMod/Luminol/pull/104)，直接合入。
- **胶片模拟**：[spektrafilm](https://github.com/andreavolpato/spektrafilm)（andreavolpato，GPLv3，仓库不附带，需自行下载）。

> **致谢与免责声明**：本仓库基于 [`LumiMod/Luminol`](https://github.com/LumiMod/Luminol)（MIT 协议）进行定制开发。本项目仅供个人学习、硬件研究与合法设备定制。尽管内置多层静态审计、机内硬门禁与离线救砖通道，刷写固件仍存在固有风险，请务必使用满电原厂电池并在操作前完成 EEPROM 备份。
