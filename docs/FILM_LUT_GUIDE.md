# 自己烤胶片模拟 LUT（spektrafilm）

> 仓库不附带 LUT 文件。用开源胶片模拟器 [spektrafilm](https://github.com/andreavolpato/spektrafilm)（GPLv3，需自行下载）可以在电脑上生成胶片光谱模拟的 33³ `.S5L`，给 `lut17` 使用。
> 在相机里选 LUT 的方法见[操作手册第 5 节](USER_GUIDE.md)。

[`tools/bake_spektra_s5l.py`](../tools/bake_spektra_s5l.py) 的 `--neutral-tone` 会保留胶片颜色，只把明暗曲线换成适合叠在相机 JPEG 上的温和 S 曲线。不加的话，负片会发暗发灰。

1. 准备环境（只需一次）：

   ```bash
   git clone --depth 1 https://github.com/andreavolpato/spektrafilm ../spektrafilm
   python3 -m venv ../spkvenv && ../spkvenv/bin/pip install "numpy~=2.4" "scipy~=1.17" "colour-science~=0.4.6" "scikit-image~=0.26" "matplotlib~=3.10" "opt-einsum~=3.4.0" numba
   ```

2. 烤一款（例：Portra 400）：

   ```bash
   ../spkvenv/bin/python tools/bake_spektra_s5l.py --spektra-src ../spektrafilm --film kodak_portra_400 --input-cs srgb --sdr-stops=0 --size 33 --neutral-tone 0.2 --title "Kodak Portra 400" --out 016.S5L
   ```

3. 换成下表的 `--film` 和附加参数即可烤其他胶片；文件名按想要的顺序编号（`001.S5L`、`002.S5L`…），复制到 SD 卡 `LUT\` ，然后重启相机两次（第一次开机后等约 10 秒）。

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

4. 上表 16 款的效果预览（同一张色卡依次套用，左上角是原图）。`--neutral-tone` 让所有胶片的灰阶一致，区别主要在颜色：正片（Velvia、Kodachrome）最明显，同一家族的负片（Portra 800 与 UltraMax、Vision3 50D 与 250D）在模拟数据里本身就很接近：

   ![spektrafilm 胶片 LUT 预览](images/film_pack_preview.jpg)
