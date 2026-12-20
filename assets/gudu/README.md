# 咕嘟 V1.0 · 设备素材

[像素尺寸预览](preview.png) · [主机 LVGL 页面](lvgl-preview.png) · [可编辑图层](gudu.svg) · [挂点表](anchors.md)

[Gudu SVG](gudu.svg) 依照选定的 V1.0 原画重新描绘。四个身体组分别保留右弯水滴尖和额头高光。眼睛及眉毛、腮红、嘴、手、脚使用独立部件组。可以在 Inkscape 或其他 SVG 编辑器内调整路径及颜色。保留部件组 ID 和组内原点，移动画板上的外层展示组不会影响导出。

| 文件 | 用途 |
| --- | --- |
| `gudu.svg` | 编辑体型和部件，颜色为 sRGB |
| `anchors.json` | 编辑四档阈值、地面和挂点，坐标以 144 × 144 角色框计 |
| `export.swift` | 在 macOS 离线光栅化、裁边、打包及生成预览 |
| [gudu_assets.c](../../ESP32-S3-Touch-LCD-2.8-Test/main/ui/gudu_assets.c) / [gudu_assets.h](../../ESP32-S3-Touch-LCD-2.8-Test/main/ui/gudu_assets.h) | LVGL 8.3 的只读 `LV_IMG_CF_TRUE_COLOR_ALPHA` 描述符和像素 |
| `preview.png` / `anchors.md` | 导出的图示和坐标，随源更新 |

从仓库根目录导出。需要 macOS 自带的 AppKit 和 Swift 命令行开发工具。

~~~sh
swift assets/gudu/export.swift
~~~

如需迁移到另一个设备或检查 Alpha 通道，可一并导出逐件裁切的 sRGB RGBA PNG。

~~~sh
swift assets/gudu/export.swift --rgba-dir /tmp/gudu-rgba
~~~

设备使用 144、112 和 47 px 三种离线尺寸。关闭工程 Kconfig 的「Gudu sprite artwork」可回退到几何渲染。47 px 只含设置风格预览所需的日常体型和基础表情。Flash 像素按从左到右、从上到下存放，每像素依次为 RGB565 低字节、高字节和直通 Alpha。导出器检查半透明像素和纯红半透明样本的字节序，并限制图像包不超过 384 KiB。

## 许可与署名

咕嘟角色图样、编辑用 SVG、导出预览中的角色图像和固件中的角色像素数据采用 [CC BY 4.0](LICENSE)。可以复制、改作和商用。分享时请保留署名，链接到本节和许可，并说明对素材做过的改动。

> 咕嘟（GuDu）角色素材 © 2026 Lin-Drives，采用 CC BY 4.0。

导出工具和固件中的自有代码采用[项目 MIT 许可证](../../LICENSE)。预览里若涉及界面字形，字形适用[第三方声明](../../THIRD_PARTY_NOTICES.md)所列的字体许可。
