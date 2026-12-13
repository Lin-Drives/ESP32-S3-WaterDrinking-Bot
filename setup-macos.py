"""Generate the local VS Code workspace without configuring or building the project."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

root = Path(__file__).resolve().parent
base = Path.home() / "Work/05_Tools/Espressif"
sdk = Path(os.environ.get("IDF_PATH", base / "frameworks/esp-idf-v5.5.0"))
tools = Path(os.environ.get("IDF_TOOLS_PATH", base / "tools"))
env = {"IDF_PATH": str(sdk), "IDF_TOOLS_PATH": str(tools), "IDF_TARGET": "esp32s3"}
output = subprocess.check_output(
    [sys.executable, str(sdk / "tools/idf_tools.py"), "export", "--format", "key-value"],
    env={**os.environ, **env}, text=True,
)
values = dict(line.split("=", 1) for line in output.splitlines() if "=" in line)
for key in ("IDF_PYTHON_ENV_PATH", "OPENOCD_SCRIPTS", "ESP_ROM_ELF_DIR"):
    env[key] = values[key]
paths = values["PATH"].removesuffix(":$PATH")
compiler = shutil.which("xtensa-esp32s3-elf-gcc", path=paths)
python = Path(env["IDF_PYTHON_ENV_PATH"]) / "bin/python3"
if not compiler or not python.is_file():
    sys.exit("Install ESP-IDF v5.5 for esp32s3 with Python 3.12 first.")

workspace = {
    "folders": [{"path": "ESP32-S3-Touch-LCD-2.8-Test"}],
    "settings": {
        "idf.currentSetup": str(sdk),
        "idf.customExtraVars": env,
        "idf.espIdfPath": str(sdk),
        "idf.pythonBinPath": str(python),
        "idf.customExtraPaths": paths,
        "C_Cpp.default.compilerPath": compiler,
        "terminal.integrated.env.osx": {**env, "PATH": paths + ":${env:PATH}"},
    },
}
target = root / "macOS.code-workspace"
target.write_text(json.dumps(workspace, indent=2, ensure_ascii=False) + "\n")
print(target)
