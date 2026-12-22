# 第三方组件与素材

本仓库的 [MIT 许可证](LICENSE)适用于 Lin-Drives 的自有软件。[咕嘟角色图样及其导出的角色像素](assets/gudu/README.md#许可与署名)适用 CC BY 4.0。以下第三方内容沿用各自的许可或权利声明。

## 代码

| 内容 | 来源、范围及许可 |
| --- | --- |
| LVGL 8.3.11 | [LVGL v8.3.11](https://github.com/lvgl/lvgl/tree/v8.3.11) 的本地副本，核心代码采用 [MIT][lvgl]，内附字体见下表。当前副本省略音乐和 Widgets 演示、SimSun 生成物及含这些第三方内容的 CMSIS 包 |
| ESP LVGL Port 2.6.2 | [Espressif 组件](https://components.espressif.com/components/espressif/esp_lvgl_port/versions/2.6.2)的随仓库副本，采用 [Apache-2.0][lvgl-port] |
| Espressif LCD 和触摸代码 | `main/LCD_Driver/Vernon_ST7789T/` 和 `main/Touch_Driver/esp_lcd_touch/` 的原有版权行和 SPDX 标记声明 [Apache-2.0][esp-apache] |
| ESP-IDF v5.5.0 | 构建使用外部 [ESP-IDF v5.5.0](https://github.com/espressif/esp-idf/tree/v5.5) 安装环境。ESP-IDF 的[项目许可证][esp-apache]为 Apache-2.0，各子组件的许可按其各自声明 |
| esp-audio-player 1.0.7 | [chmorgan/esp-audio-player](https://github.com/chmorgan/esp-audio-player) 随仓库保留的组件代码采用 [Apache-2.0][audio]。项目构建不使用其测试音频，测试样例未随当前源码分发 |
| esp-libhelix-mp3 1.0.3 | [chmorgan/esp-libhelix-mp3](https://github.com/chmorgan/esp-libhelix-mp3) 的 ESP 包装层采用 [Apache-2.0][helix-wrapper]。内层 RealNetworks 解码源码适用[内层许可声明][helix-inner]，其中列明 [RPSL 1.0][rpsl]，并说明持有适用 RCSL 许可时的条件 |

## 字体与图标

| 内容 | 来源、范围及许可 |
| --- | --- |
| Noto Sans SC Regular | [Google Fonts](https://fonts.google.com/noto/specimen/Noto+Sans+SC) 的字形经子集化和栅格化，嵌入 `main/ui/drink_font.c`。采用 [SIL OFL 1.1][noto]，生成与增补来源见[调试记录 013][clock-notes]、[016][confirm-notes]、[017][intake-notes]、[021][history-notes]和[022][power-notes] |
| Montserrat Medium | [Montserrat Project](https://github.com/JulietaUla/Montserrat) 的字体及 LVGL 生成的字形，包括固件默认的 Montserrat 14，采用 [SIL OFL 1.1][montserrat] |
| Font Awesome 5 Free | [Font Awesome](https://github.com/FortAwesome/Font-Awesome/tree/5.x) 的字体及合入 LVGL 字库的图标字形。随附[上游许可][font-awesome]，字体采用 [SIL OFL 1.1][font-awesome-ofl]，上游独立图标适用 CC BY 4.0 |
| DejaVu Sans | [DejaVu Fonts](https://dejavu-fonts.github.io/) 的字体及 LVGL 生成字形。随附[上游许可][dejavu]，其中列有 Bitstream 和 Arev 的相关条款 |
| Lato Regular | LVGL FreeType 示例内的 Lato 字体，© tyPoland Łukasz Dziedzic，采用 [SIL OFL 1.1][lato] |
| UNSCII 8 / 16 | Viznut 的字形，用于 LVGL 内附的可选字库。作者将这两个变体列为公有领域。 [UNSCII 上游说明](https://viznut.fi/unscii/) |

## 微雪示例代码

| 项目 | 核对情况 |
| --- | --- |
| 原始来源 | [Waveshare ESP32-S3-Touch-LCD-2.8 官方资源页](https://www.waveshare.com/wiki/ESP32-S3-Touch-LCD-2.8#Resources)提供的 [Demo ZIP](https://files.waveshare.com/wiki/ESP32-S3-Touch-LCD-2.8/ESP32-S3-Touch-LCD-2.8-Demo.zip)，其中 ESP-IDF 示例是早期导入的来源 |
| 仍在固件构建中的部分 | `main/Touch_Driver/CST328.*`、`main/LCD_Driver/ST7789.*`、`main/I2C_Driver/` 和 `main/LVGL_Driver/` 中源自 Demo 的代码。若文件另有可识别的上游许可标记，以该标记及实际来源为准 |
| 其余历史代码 | `main/PCF85063/`、`QMI8658/`、`SD_Card/`、`Audio_Driver/`、`BAT_Driver/`、`PWR_Key/`、`Wireless/` 等路径中的厂商示例部分。当前固件使用项目自有的 `main/app/drink_power_board.c` 实现电压采集和电源保持 |
| 权利状态 | 官方页面提供下载。核对的 ZIP 未找到涵盖上述厂商示例驱动的统一再分发许可。本项目的 MIT 授权不涵盖这些厂商代码。对外分发源码或含这些驱动的固件前，需取得适用授权，或更换为许可明确的实现 |

清理后的工作树已移除 SimSun 字体和对应生成数据、Arial、HYGothic-Medium、含这些文件的 CMSIS 包、音乐和 Widgets 演示及测试音频。旧提交可能仍含这些内容。

[lvgl]: ESP32-S3-Touch-LCD-2.8-Test/components/lvgl__lvgl/LICENCE.txt
[lvgl-port]: ESP32-S3-Touch-LCD-2.8-Test/managed_components/espressif__esp_lvgl_port/license.txt
[esp-apache]: third_party/espressif/LICENSE
[audio]: ESP32-S3-Touch-LCD-2.8-Test/components/chmorgan__esp-audio-player/LICENSE
[helix-wrapper]: ESP32-S3-Touch-LCD-2.8-Test/components/chmorgan__esp-libhelix-mp3/LICENSE
[helix-inner]: ESP32-S3-Touch-LCD-2.8-Test/components/chmorgan__esp-libhelix-mp3/libhelix-mp3/LICENSE.txt
[rpsl]: ESP32-S3-Touch-LCD-2.8-Test/components/chmorgan__esp-libhelix-mp3/libhelix-mp3/RPSL.txt
[noto]: ESP32-S3-Touch-LCD-2.8-Test/main/ui/OFL-NotoSansSC.txt
[clock-notes]: docs/调试记录/013_M31蓝牙校时与RTC.md
[confirm-notes]: docs/调试记录/016_M34确认与断电恢复.md
[intake-notes]: docs/调试记录/017_M35每日目标与单次量.md
[history-notes]: docs/调试记录/021_M36七日统计与水量修正.md
[power-notes]: docs/调试记录/022_M41主供电电池监测.md
[montserrat]: third_party/montserrat/LICENSE
[font-awesome]: third_party/font-awesome/LICENSE
[font-awesome-ofl]: third_party/font-awesome/OFL-1.1.txt
[dejavu]: third_party/dejavu/LICENSE
[lato]: third_party/lato/LICENSE
