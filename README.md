# ESP32-S3-WaterDrinking-Bot
基于微雪 ESP32-S3-Touch-LCD-2.8 的饮水提醒器项目。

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
