"""macOS ESP32-S3 build and flash runner. Run with the ESP-IDF Python."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import time
from datetime import datetime

ROOT = Path(__file__).resolve().parents[1]
NAME = "ESP32-S3-Touch-LCD-2.8-Test"
LOCAL = ROOT / ".esp-local"
BUILD = LOCAL / "build"
CURRENT = LOCAL / "current.log"


def viewer():
    """Only read log files. Never open the serial port from Terminal."""
    print("\033]0;ESP32-S3 · 饮水提醒器\007", end="", flush=True)
    with (LOCAL / "viewer.lock").open("w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        while True:
            path = CURRENT.resolve()
            with path.open("rb") as stream:
                (LOCAL / "viewing").write_text(path.name)
                while CURRENT.resolve() == path:
                    data = stream.read(65536)
                    if data:
                        # Suppress terminal escape sequences from device output.
                        sys.stdout.buffer.write(data.replace(b"\x1b", b""))
                        sys.stdout.buffer.flush()
                    else:
                        time.sleep(0.1)


def show_log(path):
    link = LOCAL / "next.log"
    link.unlink(missing_ok=True)
    link.symlink_to(path.name)
    link.replace(CURRENT)
    with (LOCAL / "viewer.lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            subprocess.run(["open", "-a", "Terminal"], check=True)
        else:
            fcntl.flock(lock, fcntl.LOCK_UN)
            launcher = LOCAL / "ESP32-S3.command"
            cmd = shlex.join([sys.executable, str(Path(__file__).resolve()), "--viewer"])
            launcher.write_text("#!/bin/zsh\nexec " + cmd + "\n")
            launcher.chmod(0o700)
            subprocess.run(["open", "-a", "Terminal", str(launcher)], check=True)
    shown = LOCAL / "viewing"
    for _ in range(120):
        if shown.exists() and shown.read_text() == path.name:
            return
        time.sleep(0.1)
    raise RuntimeError("Terminal 未接入日志，请检查文件访问权限和窗口提示")


def run(args, log):
    import serial
    from serial.tools.list_ports import comports

    def note(text):
        print(text, flush=True)
        print(text, file=log, flush=True)

    def command(*cmd, cwd=LOCAL):
        subprocess.run(cmd, cwd=cwd, stdout=log, stderr=subprocess.STDOUT, check=True)

    settings = json.loads((ROOT / "macOS.code-workspace").read_text())["settings"]
    os.environ.update(settings["idf.customExtraVars"])
    os.environ["PATH"] = settings["idf.customExtraPaths"] + ":" + os.environ["PATH"]
    os.environ["PYTHONUNBUFFERED"] = "1"
    py = settings["idf.pythonBinPath"]
    source = LOCAL / "source" / NAME
    source.mkdir(parents=True, exist_ok=True)
    note("\n[1/4] 编译 ESP32-S3 · " + NAME)
    command("git", "rev-parse", "HEAD", cwd=ROOT)
    command("git", "status", "--short", "--", NAME, cwd=ROOT)
    # Isolate generated sdkconfig and local component paths from the Windows checkout.
    command("/usr/bin/rsync", "-a", "--delete", "--exclude=/build/", "--exclude=/.vscode/",
            str(ROOT / NAME) + "/", str(source) + "/")
    command(py, str(Path(os.environ["IDF_PATH"]) / "tools/idf.py"), "-B", str(BUILD),
            "build", cwd=source)
    digest = hashlib.sha256((BUILD / (NAME + ".elf")).read_bytes()).hexdigest()
    note("编译通过 · ELF SHA256 " + digest)
    if not args.flash:
        return

    def device():
        ports = [p for p in comports() if p.device.startswith("/dev/cu.") and
                 (p.vid, p.pid) == (0x303A, 0x1001) and
                 (not args.port or p.device == args.port)]
        if len(ports) != 1:
            raise RuntimeError("需要唯一的乐鑫 USB Serial/JTAG 设备，多板时请指定 --port")
        return ports[0].device, ports[0].serial_number

    port, identity = device()
    meta = json.loads((BUILD / "flasher_args.json").read_text())
    files = [x for pair in meta["flash_files"].items() for x in pair]
    tool = [py, "-m", "esptool", "--chip", "esp32s3", "--port", port, "--baud", "921600"]
    note(f"\n[2/4] 烧录 {port} · 按本次构建的分区地址写入")
    command(*tool, "--after", "no_reset", "write_flash", *meta["write_flash_args"],
            *files, cwd=BUILD)
    note("\n[3/4] 校验 Flash 并复位")
    if device() != (port, identity):
        raise RuntimeError("设备发生变化")
    command(*tool, "verify_flash", *meta["write_flash_args"], *files, cwd=BUILD)
    note(f"\n[4/4] 启动日志 · 115200 · {args.seconds} 秒")
    data = bytearray()
    with serial.Serial(port, 115200, timeout=0.2, exclusive=True) as uart:
        end = time.monotonic() + args.seconds
        while time.monotonic() < end:
            block = uart.read(4096)
            data.extend(block)
            log.buffer.write(block)
            log.flush()
    hashes = re.findall(rb"ELF file SHA256:\s*([a-f0-9]{8,})", data)
    if len(hashes) != 1 or not digest.startswith(hashes[0].decode()):
        raise RuntimeError("未确认唯一且匹配的启动 ELF 哈希，请检查日志或复位情况")
    if b"Calling app_main()" not in data or re.search(
            rb"Guru Meditation|panic'ed|abort\(\)|Backtrace:|assert failed", data):
        raise RuntimeError("启动异常或未进入 app_main，请检查串口日志")
    note("\n启动镜像匹配，已进入 app_main，串口已释放。")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--flash", action="store_true", help="写入并复位，示例挂载 SD 失败可能格式化卡")
    parser.add_argument("--port", help="指定 /dev/cu.usbmodem…")
    parser.add_argument("--seconds", type=int, default=15, choices=range(3, 601), metavar="3..600")
    args = parser.parse_args()
    os.umask(0o077)
    LOCAL.mkdir(exist_ok=True)
    if args.viewer:
        viewer()
        return
    with (LOCAL / "run.lock").open("w") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            sys.exit("已有任务运行中")
        path = LOCAL / datetime.now().strftime("%Y%m%d-%H%M%S-%f.log")
        with path.open("x") as log:
            print(f"日志：{path}", flush=True)
            print(f"\n===== {path.name} =====", file=log, flush=True)
            try:
                show_log(path)
                run(args, log)
            except (Exception, KeyboardInterrupt) as exc:
                print(f"\n任务停止：{exc!s}", file=log, flush=True)
                sys.exit(f"任务停止，请检查 {path}：{exc}")
            print("\n任务完成 · 等待下次运行，按 Ctrl+C 退出日志窗口", file=log)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
