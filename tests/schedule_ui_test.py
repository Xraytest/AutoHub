"""用法: python tests/schedule_ui_test.py --exe <path/to/AutoHub.exe>.

定时页离屏渲染回归：默认预览只显示已启用时间点（一行三个），点击可进入全部定时，
并可打开批量编辑浮层。仅在临时目录的可执行文件副本上运行。
"""
import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def run(exe: Path, args, timeout=120):
    return subprocess.run([str(exe)] + args, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=timeout,
                          cwd=exe.parent,
                          creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def png_ok(path: Path):
    return path.is_file() and path.stat().st_size > 100000 and path.read_bytes()[:4] == b"\x89PNG"


def chip_rows(png_path: Path):
    """粗略统计预览卡片里 primary_light 时间点色块的横向条带数（需要 PIL）。"""
    try:
        from PIL import Image
    except Exception:
        return None, None
    im = Image.open(png_path).convert("RGB")
    w, h = im.size
    px = im.load()
    color = (243, 251, 255)
    bands = []
    in_band = False
    for y in range(h):
        n = 0
        for x in range(190, w):
            if px[x, y] == color:
                n += 1
        hit = n >= 50
        if hit and not in_band:
            bands.append(y)
            in_band = True
        elif not hit and in_band:
            in_band = False
    total = sum(1 for y in range(h) for x in range(190, w) if px[x, y] == color)
    return len(bands), total


def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--exe", type=Path, required=True)
    source = ap.parse_args().exe.resolve()
    if not source.is_file():
        ap.error(f"not a file: {source}")

    fails = []
    def check(name, ok, extra=""):
        print(f"  [{'OK' if ok else 'FAIL'}] {name}" + (f" — {extra}" if extra else ""))
        if not ok:
            fails.append(name)

    print("=== 定时列表预览 / 详情 / 批量编辑离屏测试 ===")
    with tempfile.TemporaryDirectory(prefix="autohub-sched-ui-") as temp:
        sandbox = Path(temp)
        exe = sandbox / "AutoHub.exe"
        shutil.copyfile(source, exe)
        state = sandbox / "AutoHubData" / "state"
        state.mkdir(parents=True)
        executors = {"executors": [{
            "id": "exec-test", "kind": "maa", "label": "测试执行器",
            "account_id": "", "core_id": "", "enabled": True, "created_at": 1}]}
        (state / "executors.json").write_text(json.dumps(executors, ensure_ascii=False), encoding="utf-8")

        def mk(i, t, enabled):
            return {"id": f"sched-{i}", "exec_id": "exec-test", "kind": "maa",
                    "label": "测试执行器", "source": f"test:Timer{i}", "enabled": enabled,
                    "smart_agent": False, "times": [t], "hour": int(t[:2]), "min": int(t[3:]),
                    "weekdays": [0, 1, 2, 3, 4, 5, 6], "force_start": False,
                    "close_game_after": False, "config": "Default"}

        entries = [mk(i, t, True) for i, t in enumerate(
            ["01:00", "02:00", "03:00", "04:00", "05:00", "06:00", "07:00", "08:00"])]
        entries += [mk(100, "09:00", False), mk(101, "10:00", False)]
        sched_path = state / "schedules.json"
        sched_path.write_text(json.dumps({"version": 1, "entries": entries}, ensure_ascii=False),
                              encoding="utf-8")
        settings = {
            "proxy": {"mode": "none", "host": "", "port": 0, "user": "", "pass": ""},
            "mirrorchyan_cdk": "",
            "llm": {"enabled": False, "base_url": "", "api_key": "", "model": ""},
            "startup_update": {},
            "theme": "light",
            "ui": {"last_page": "schedules", "last_exec_id": "exec-test", "sched_layout": "double"},
        }
        (state / "settings.json").write_text(json.dumps(settings, ensure_ascii=False), encoding="utf-8")

        preview = sandbox / "preview.png"
        r = run(exe, ["--dump-render", str(preview), "schedules", "--dump-size", "1280x800"])
        check("默认预览渲染成功", r.returncode == 0 and png_ok(preview),
              f"rc={r.returncode} size={preview.stat().st_size if preview.exists() else 0}")
        rows, total = chip_rows(preview)
        if rows is not None:
            check("预览只渲染启用时间点：8 个时间点排成 3 行（一行三个）",
                  rows == 3 and total > 15000, f"bands={rows} primary_light={total}")

        detail = sandbox / "detail.png"
        r = run(exe, ["--dump-render", str(detail), "schedules", "--show-sched-detail",
                      "--dump-size", "1280x800"])
        check("全部定时详情渲染成功",
              r.returncode == 0 and png_ok(detail) and "schedule detail opened exec=exec-test" in r.stderr,
              f"rc={r.returncode} stderr={r.stderr.strip()[-80:]}")

        batch = sandbox / "batch.png"
        r = run(exe, ["--dump-render", str(batch), "schedules", "--show-sched-batch",
                      "--dump-size", "1280x800"])
        check("批量编辑浮层渲染成功",
              r.returncode == 0 and png_ok(batch) and "schedule batch overlay opened selected=10" in r.stderr,
              f"rc={r.returncode} stderr={r.stderr.strip()[-80:]}")
        check("预览/详情/批量编辑画面各自不同",
              hashlib.sha256(preview.read_bytes()).digest()
              != hashlib.sha256(detail.read_bytes()).digest()
              and hashlib.sha256(detail.read_bytes()).digest()
              != hashlib.sha256(batch.read_bytes()).digest())

        # 全部停用时预览不显示任何时间色块
        for e in entries:
            e["enabled"] = False
        sched_path.write_text(json.dumps({"version": 1, "entries": entries}, ensure_ascii=False),
                              encoding="utf-8")
        off = sandbox / "preview_off.png"
        r = run(exe, ["--dump-render", str(off), "schedules", "--dump-size", "1280x800"])
        rows_off, total_off = chip_rows(off)
        if rows_off is not None:
            check("停用定时不在默认预览显示时间点",
                  r.returncode == 0 and rows_off == 0 and total_off < 5000,
                  f"rc={r.returncode} bands={rows_off} primary_light={total_off}")

    print("ALL PASS" if not fails else f"FAIL: {len(fails)} 项")
    return 0 if not fails else 1


if __name__ == "__main__":
    raise SystemExit(main())
