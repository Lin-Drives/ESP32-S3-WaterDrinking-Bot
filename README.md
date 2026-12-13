# ESP32-S3-WaterDrinking-Bot
我想做一个放在桌上的饮水提醒器。早上在微雪 ESP32-S3-Touch-LCD-2.8 上设好间隔，到点看到提醒，喝完水点一下屏幕，记下一次。

这个仓库也记录一个有 C 语言基础的学习者，怎样借助 AI 从零上手 ESP32 和 FreeRTOS。目前已经看到示例界面，下一步是验证手指点下去后，程序究竟收到了什么。

## 从一个熟悉的 C 函数开始

第一次看到这行启动日志时，可以先猜一猜，屏幕接下来还能刷新吗？

```text
I (2418) main_task: Returned from app_main()
```

打开 [main.c](ESP32-S3-Touch-LCD-2.8-Test/main/main.c)，先找三个函数就够了。

1. **谁开始工作？** 在 `app_main()` 里找到 `lvgl_task_monitor()`。它调用 `xTaskCreatePinnedToCore()`，把函数名 `lvgl_task` 作为参数传进去。学过 C 的函数指针，就有了理解任务入口的起点。
2. **谁继续工作？** 找到 `lvgl_task()` 的 `while (1)`。它反复调用 `lv_timer_handler()`，让图形库 LVGL 处理计时、输入和刷新。FreeRTOS 会独立调度已经创建的任务，所以 `app_main()` 返回后，这个循环仍能运行。
3. **等待时谁能工作？** `vTaskDelay()` 让当前任务暂时等待，其他就绪任务可以运行。对照 `Driver_Loop()`，找找它每轮做什么、等多久。两个任务都在 Core 0，也能轮流工作。先读懂这两个循环，再研究是否有必要分配到不同核心。

不必先读完芯片手册。遇到具体问题，可以让 AI 帮忙追踪函数，再自己用板子验证。例如：

> 从手指按下到 LVGL 收到坐标，帮我在仓库里找出调用路径。先别改代码。列出每一步能看到的证据，再告诉我哪一步还没验证。

先试着自己找 [触摸读取回调](ESP32-S3-Touch-LCD-2.8-Test/main/LVGL_Driver/LVGL_Driver.c) 里的 `data->point.x`，再对照 [第一次烧录的日志](docs/调试记录/002_历史示例烧录.md)。你能从日志里证明按钮已经响应过一次吗？

## 按需阅读

- 继续开发时先看 [项目状态](docs/项目状态.md) 和 [近期任务](docs/TODO.md)。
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

切换 ESP-IDF 版本后，请检查工程的 `.vscode/settings.json`。如果扩展写入了本机的 `idf.currentSetup` 绝对路径，将它保留在对应平台的工作区中，避免提交到共享设置。

共享的 C/C++ 配置保留原 Windows 项 `ESP-IDF`，macOS 使用 `Mac`。如安装 Microsoft C/C++ 扩展且配置未自动切换，可用命令面板的 C/C++ 配置选择命令切换。旧版扩展任务保留供 Windows 使用，macOS 使用乐鑫 ESP-IDF 扩展自带的命令。
