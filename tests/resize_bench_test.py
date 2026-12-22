"""窗口缩放离屏性能回归：拖动缩放只预览上一帧，松开后只完整重绘一次。

用法: python -B tests/resize_bench_test.py --exe <path/to/AutoHub.exe>
在临时沙箱运行，隐藏窗口，不显示/不抢焦点（REQ-258）。
"""
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
results = []


def run(exe, args, timeout=120):
    return subprocess.run([str(exe)] + args, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=timeout,
                          cwd=exe.parent,
                          creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def check(name, ok, extra=""):
    results.append((name, ok))
    print(f"  [{'OK' if ok else 'FAIL'}] {name}" + (f" — {extra}" if extra else ""))


def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--exe", type=Path, required=True)
    exe = ap.parse_args().exe.resolve()
    if not exe.is_file():
        ap.error(f"not a file: {exe}")

    with tempfile.TemporaryDirectory(prefix="autohub-resize-") as temp:
        sandbox = Path(temp)
        exe = sandbox / "AutoHub.exe"
        shutil.copyfile(ap.parse_args().exe.resolve(), exe)
        state = sandbox / "AutoHubData" / "state"
        state.mkdir(parents=True)
        (state / "executors.json").write_text(json.dumps({
            "executors": [{
                "id": "exec-test", "kind": "src", "label": "缩放测试执行器",
                "account_id": "", "core_id": "", "enabled": True,
                "created_at": 1, "emulator_id": "",
            }]
        }, ensure_ascii=False), encoding="utf-8")
        settings = {
            "proxy": {"mode": "none", "host": "", "port": 0, "user": "", "pass": ""},
            "mirrorchyan_cdk": "",
            "llm": {"enabled": False, "base_url": "", "api_key": "", "model": ""},
            "startup_update": {},
            "theme": "light",
            "ui": {"last_page": "executor", "last_exec_id": "exec-test"},
        }
        (state / "settings.json").write_text(json.dumps(settings, ensure_ascii=False),
                                             encoding="utf-8")

        steps = 48
        r = run(exe, ["--dump-size", "1400x900", "--resize-bench", str(steps),
                      "executor", "--dump-exec", "exec-test", "--resize-logs", "1200"],
                timeout=120)
        lines = [ln for ln in r.stdout.splitlines() if ln.startswith("{")]
        data = json.loads(lines[-1]) if r.returncode == 0 and lines else {}
        check("离屏缩放基准运行成功", r.returncode == 0 and bool(data),
              f"rc={r.returncode} err={(r.stderr or '')[-160:]}")
        if not data:
            print("FAIL")
            return 1

        check("拖动期间全部走旧帧预览，无整页重绘",
              data.get("preview_frames") == steps and data.get("full_frames_during") == 0,
              f"preview={data.get('preview_frames')} full_during={data.get('full_frames_during')}")
        check("预览帧耗时保持流畅",
              data.get("preview_avg_ms", 999) < 16.0 and data.get("preview_max_ms", 999) < 50.0,
              f"avg={data.get('preview_avg_ms', -1):.2f}ms max={data.get('preview_max_ms', -1):.2f}ms")
        check("松开后只做一次完整重绘并落在最终尺寸",
              data.get("full_frames_final") == 1 and data.get("final_width") == 1800
              and data.get("final_height") == 1100 and data.get("full_paints_total") == 2,
              f"final={data.get('full_frames_final')} size={data.get('final_width')}x{data.get('final_height')} total={data.get('full_paints_total')}")
        check("缩放期间不重解析/不重折行日志",
              data.get("log_rebuilds_during") == 0 and data.get("log_wrap_during") == 0,
              f"rebuilds={data.get('log_rebuilds_during')} wraps={data.get('log_wrap_during')}")
        check("缩放后日志只按新宽度重折行、不重新解析历史",
              data.get("log_wrap_final") == 1 and data.get("log_rebuilds_final") == 0,
              f"wrap={data.get('log_wrap_final')} rebuilds={data.get('log_rebuilds_final')}")
        check("1200 条长日志下完整重绘不卡死",
              data.get("full_after_ms", 1e9) < 1500.0,
              f"full_after={data.get('full_after_ms', -1):.1f}ms")

        png = sandbox / "executor.png"
        rr = run(exe, ["--dump-size", "1400x900", "--dump-render", str(png),
                       "executor", "--dump-exec", "exec-test"], timeout=120)
        check("日志缓存改造后执行器页仍可离屏渲染",
              rr.returncode == 0 and png.is_file() and png.stat().st_size > 1000,
              f"rc={rr.returncode}")

    failed = [n for n, ok in results if not ok]
    print(f"\n总结: {len(results) - len(failed)}/{len(results)} 通过")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
