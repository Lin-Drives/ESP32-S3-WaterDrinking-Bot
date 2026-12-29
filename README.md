# ESP32-S3-WaterDrinking-Bot
咕嘟是一台运行在微雪 ESP32-S3 2.8 寸触屏上的离线饮水提醒器。平时陪伴，轻触展开，到点亮屏。支持提前记录、推迟提醒和断电暂停续计。

**[第二阶段总结｜界面、架构与实测](docs/第二阶段总结.md)** · [当前状态](docs/项目状态.md) · [试用清单](docs/TODO.md)

## 从一个熟悉的 C 函数开始

第一次看到这行启动日志时，可以先猜一猜，屏幕接下来还能刷新吗？

```text
I (2418) main_task: Returned from app_main()
```

从 [main.c](ESP32-S3-Touch-LCD-2.8-Test/main/main.c) 跟到两个任务入口。

1. **谁开始工作？** `app_main()` 初始化板卡与队列，调用 `xTaskCreatePinnedToCore()` 把两个 C 函数交给 FreeRTOS，随后可以返回。
2. **谁继续刷新？** [drink_ui_task()](ESP32-S3-Touch-LCD-2.8-Test/main/ui/drink_ui.c#L875) 取最新快照并调用 `lv_timer_handler()`，负责触摸、绘制和反馈。
3. **为什么计时期间仍能点屏幕？** [diag_app_task()](ESP32-S3-Touch-LCD-2.8-Test/main/app/diag_comm.c#L114) 等待消息或超时。等待时即使 App 优先级比 UI 高，UI 也能在同一核运行。可以在诊断页观察双任务栈峰值。

不必先读完芯片手册。遇到具体问题，可以让 AI 帮忙追踪函数，再自己用板子验证。例如：

> 从手指按下到 LVGL 收到坐标，帮我在仓库里找出调用路径。先别改代码。列出每一步能看到的证据，再告诉我哪一步还没验证。

先试着自己找 [触摸读取回调](ESP32-S3-Touch-LCD-2.8-Test/main/LVGL_Driver/LVGL_Driver.c) 里的 `data->point.x`，再对照 [第一次烧录的日志](docs/调试记录/002_历史示例烧录.md)。你能从日志里证明按钮已经响应过一次吗？

## 按需阅读

- 继续开发时先看 [项目状态](docs/项目状态.md) 和 [近期任务](docs/TODO.md)。
- [学习笔记 01｜软件分层、消息传递与 FreeRTOS 双任务设计](docs/学习笔记/001_软件分层与FreeRTOS双任务设计.md)
- [学习笔记 02｜从手机校时理解 BLE 协议栈](docs/学习笔记/002_从手机校时理解BLE协议栈.md)
- 了解产品目标看 [项目计划](docs/项目计划.md)，了解选择理由看 [技术决策](docs/技术决策.md)。
- 第一次接板先看 [USB 通信验证](docs/调试记录/001_USB通信验证.md)，遇到引脚问题查 [硬件资源](docs/硬件资源.md)。
- 协作、测试、提交和跨会话交接规则见 [AGENTS.md](AGENTS.md)。

## VS Code 工作区

在 VS Code 中用「文件 → 从文件打开工作区」选择仓库根目录下对应的文件。两个工作区都指向同一个 ESP32-S3-Touch-LCD-2.8-Test 工程，使用 ESP-IDF v5.5（5.5.0）。

- Windows 打开 `Windows.code-workspace`。原有盘符、工具路径、COM17 和 clangd 参数保留在这里。直接打开工程文件夹只会加载共享设置。
- macOS 打开 `macOS.code-workspace`。该文件含本机绝对路径，由下方命令在仓库根目录生成，不纳入 Git。更换 SDK 或工具目录后重新生成。重新生成会覆盖本地工作区设置。

```zsh
"$HOME/Work/05_Tools/Espressif/tools/python_env/idf5.5_py3.12_env/bin/python3" setup-macos.py
```

默认 SDK 目录为 `~/Work/05_Tools/Espressif/frameworks/esp-idf-v5.5.0`，工具目录为 `~/Work/05_Tools/Espressif/tools`。使用其他目录时可设置 `IDF_PATH` 和 `IDF_TOOLS_PATH`，并使用对应的 ESP-IDF Python 运行脚本。脚本仅读取工具路径并生成工作区，不触发 CMake。

## 许可证

- 项目自有软件采用 [MIT](LICENSE)，版权所有 © 2026 Lin-Drives。
- 咕嘟角色图样及其导出图像采用 [CC BY 4.0](assets/gudu/LICENSE)。转载或改作时请署名 Lin-Drives、附许可链接并标明改动。见[角色素材说明](assets/gudu/README.md#许可与署名)。
- 第三方组件、字体和厂商示例按各自条款处理。仍在用的部分微雪示例驱动有待确认再分发许可。见[第三方声明](THIRD_PARTY_NOTICES.md)。

切换 ESP-IDF 版本后，请检查工程的 `.vscode/settings.json`。如果扩展写入了本机的 `idf.currentSetup` 绝对路径，将它保留在对应平台的工作区中，避免提交到共享设置。

共享的 C/C++ 配置保留原 Windows 项 `ESP-IDF`，macOS 使用 `Mac`。如安装 Microsoft C/C++ 扩展且配置未自动切换，可用命令面板的 C/C++ 配置选择命令切换。旧版扩展任务保留供 Windows 使用，macOS 使用乐鑫 ESP-IDF 扩展自带的命令。

## macOS 实时编译与烧录窗口

先按上节生成本机工作区。下面的命令在仓库根目录执行，使用 ESP-IDF 5.5 的 Python 环境（含 esptool 4 和 pyserial）。第一次建议先只编译。

```zsh
IDF_PY="$HOME/Work/05_Tools/Espressif/tools/python_env/idf5.5_py3.12_env/bin/python3"
"$IDF_PY" tools/board.py
```

**烧录会覆盖板上的程序并复位。** 应先备份需要保留的内容。该示例在 SD 卡挂载失败时可能自动格式化，请提前备份卡内数据或移除卡片。关闭其他串口监视器，确认连接的是目标 ESP32-S3 后再执行。

```zsh
"$IDF_PY" tools/board.py --flash
```

- 默认只接受唯一一台乐鑫原生 USB Serial/JTAG 设备。连接多块板时用 `"$IDF_PY" -m serial.tools.list_ports -v` 查找设备，再加 `--port /dev/cu.usbmodem…` 指定真实端口。
- 首次打开 Terminal 日志窗口，后续运行会复用仍在监听的窗口。显示端只读日志。按 Ctrl+C 退出显示不会中止编译或烧录。启动任务的终端会报告进度和最终结果。
- `--flash` 先编译，再按生成的地址表写入并校验，复位后默认监听 15 秒，使用 `--seconds 30` 可改为 30 秒。工具检查一次匹配的 ELF 哈希和进入 `app_main` 的日志。串口输出设置改变或启动过慢时，应检查原始日志，不要直接认定烧录失败。
- `.esp-local/` 是工具专用目录。每次同步会覆盖其中的源码副本并删除副本内多余文件，请只编辑仓库工程源码。编译产物在 `.esp-local/build/`，每轮日志独立保存，`.esp-local/current.log` 指向最新一份。这些文件不提交。工具不会自动备份 Flash。
- 第一次实机验证见 [调试记录 003](docs/调试记录/003_Mac编译与烧录.md)。
