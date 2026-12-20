"""Summarize display timing, durable confirmation and task stacks from a board capture."""
import argparse
from collections import defaultdict
from pathlib import Path
import re

PAGES = {
    0: "Home",
    1: "Controls",
    2: "Settings",
    3: "Diagnostics",
    4: "Reminder",
    5: "Confirmed",
    6: "Snoozed",
}
MOTION = re.compile(
    r"M2\.6-perf: motion page=(\d+) frames=(\d+) chunks=(\d+) pixels=(\d+) n=(\d+) gaps_us=([\d,]*)(?: name=(\w+))?"
)
TOUCH = re.compile(
    r"M2\.6-perf: touch page=(\d+) input_to_ui_us=(\d+) input_to_spi_us=(\d+) chunks=(\d+)(?: name=(\w+))?"
)
CONFIRM_SCREEN = re.compile(
    r"M2\.6-perf: confirm=(waiting|committed) seq=\d+ input_to_ui_us=(\d+) input_to_spi_us=(\d+) chunks=\d+"
)
CONFIRM_COMMIT = re.compile(r"M3\.4-record: committed seq=\d+ accept_to_commit_us=(\d+)")
TASK_STACK = re.compile(r"(ui|app)_stack_min=(\d+) \1_stack_peak=\d+/(\d+)")


def metrics(samples):
    """Return nearest-rank P50, P95 and maximum in milliseconds."""
    if not samples:
        return "— | — | —"
    ordered = sorted(samples)
    count = len(ordered)
    indices = ((count + 1) // 2 - 1, (95 * count + 99) // 100 - 1, count - 1)
    return " | ".join(f"{ordered[index] / 1000:.3f}" for index in indices)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=Path)
    args = parser.parse_args()
    motion = defaultdict(list)
    touch = defaultdict(list)
    confirmation = defaultdict(list)
    stacks = defaultdict(list)
    checkpoints = []
    for path in args.logs:
        checkpoint = None
        for line in path.read_text(errors="replace").splitlines():
            if match := MOTION.search(line):
                page, frames, chunks, pixels, count = map(int, match.groups()[:5])
                gaps = [int(value) for value in match[6].split(",") if value]
                if len(gaps) != count:
                    parser.error(f"{path} contains a truncated motion sample: {line}")
                motion[match[7] or PAGES.get(page, str(page))].append((frames, chunks, pixels, gaps))
            if match := TOUCH.search(line):
                page, ui, spi = map(int, match.groups()[:3])
                touch[match[5] or PAGES.get(page, str(page))].append((ui, spi))
            if match := CONFIRM_SCREEN.search(line):
                stage, ui, spi = match.groups()
                confirmation[f"Touch → {stage} UI"].append(int(ui))
                confirmation[f"Touch → {stage} SPI"].append(int(spi))
            if match := CONFIRM_COMMIT.search(line):
                confirmation["App acceptance → durable confirmation"].append(int(match[1]))
            if "M2.5-ui: bytes: " in line:
                for task, free, allocated in TASK_STACK.findall(line):
                    free, allocated = int(free), int(allocated)
                    if 0 < free <= allocated:
                        stacks[(task, allocated)].append(free)
            if "M2.6-perf: stress " in line:
                checkpoint = line.split("M2.6-perf: ", 1)[1].split("\x1b", 1)[0]
            if checkpoint and "M2.5-ui: bytes: " in line:
                memory = line.split("M2.5-ui: bytes: ", 1)[1].split("\x1b", 1)[0]
                checkpoints.append((checkpoint, memory))
                checkpoint = None

    if motion:
        print("| Feedback | Clips | Frames | SPI blocks | SPI pixels | Intervals | P50 ms | P95 ms | Max ms |")
        print("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
        for name, clips in sorted(motion.items()):
            frames = sum(clip[0] for clip in clips)
            chunks = sum(clip[1] for clip in clips)
            pixels = sum(clip[2] for clip in clips)
            gaps = [gap for clip in clips for gap in clip[3]]
            print(
                f"| {name} | {len(clips)} | {frames} | {chunks} | "
                f"{pixels} | {len(gaps)} | {metrics(gaps)} |"
            )

    if touch:
        print("\n| Destination and endpoint | Samples | P50 ms | P95 ms | Max ms |")
        print("| --- | ---: | ---: | ---: | ---: |")
        for name, samples in sorted(touch.items()):
            for index, endpoint in enumerate(("UI", "SPI")):
                timings = [sample[index] for sample in samples]
                print(f"| {name} / {endpoint} | {len(timings)} | {metrics(timings)} |")

    if checkpoints:
        print("\nStress checkpoints")
        for label, memory in checkpoints:
            print(f"- {label}  {memory}")
    if confirmation:
        print("\n| Confirmation endpoint | Samples | P50 ms | P95 ms | Max ms |")
        print("| --- | ---: | ---: | ---: | ---: |")
        for endpoint, samples in confirmation.items():
            print(f"| {endpoint} | {len(samples)} | {metrics(samples)} |")

    if stacks:
        print("\n| Task | Stack budget (B) | Samples | Minimum free (B) |")
        print("| --- | ---: | ---: | ---: |")
        for (task, allocated), samples in sorted(stacks.items()):
            print(f"| {task} | {allocated} | {len(samples)} | {min(samples)} |")

    if not (motion or touch or checkpoints or confirmation or stacks):
        parser.exit(1, "No performance samples found.\n")


if __name__ == "__main__":
    main()
