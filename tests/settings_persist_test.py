"""用法: python tests/settings_persist_test.py --exe <path/to/AutoHub.exe>.

仅在临时目录运行可执行文件副本，夹具写到该副本的 AutoHubData/state。
"""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

CASES = [
    {"auto_start": True, "start_minimized": True, "start_run": False,
     "update_check_on_start": False, "update_auto_download": True,
     "update_auto_install": False,
     "update_auto_maa": False, "update_auto_maaend": True, "update_auto_src": True,
     "update_channel_maa": "nightly", "update_channel_maaend": "beta"},
    {"auto_start": False, "start_minimized": False, "start_run": True,
     "update_check_on_start": True, "update_auto_download": False,
     "update_auto_install": True,
     "update_auto_maa": True, "update_auto_maaend": False, "update_auto_src": False,
     "update_channel_maa": "beta", "update_channel_maaend": "stable"},
]

# 定时页布局样式（ui.sched_layout）：缺省/非法值回退双列，用户选择原样回读
LAYOUT_CASES = [
    (None, "double"),
    ({"last_page": "schedules", "last_exec_id": "", "sched_layout": "single"}, "single"),
    ({"last_page": "schedules", "last_exec_id": "", "sched_layout": "double"}, "double"),
    ({"sched_layout": "bogus"}, "double"),
]

# 推理后端按核心类型分别持久化；缺省/非法值回退 auto
INFERENCE_CASES = [
    (None, {"maa": "auto", "maaend": "auto"}),
    ({"maa": "directml", "maaend": "webgpu"},
     {"maa": "directml", "maaend": "webgpu"}),
    ({"maa": "cpu", "maaend": "bogus"}, {"maa": "cpu", "maaend": "auto"}),
]


def run_inference_case(i, inf, expected, exe, state):
    data = {
        "proxy": {"mode": "none", "host": "127.0.0.1", "port": 7890,
                  "user": "", "pass": ""},
        "mirrorchyan_cdk": "",
        "llm": {"enabled": False, "base_url": "https://api.deepseek.com",
                "api_key": "", "model": "deepseek-chat"},
        "startup_update": {},
    }
    if inf is not None:
        data["inference"] = inf
    state.parent.mkdir(parents=True, exist_ok=True)
    state.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    try:
        r = subprocess.run([str(exe), "--settings-dump"], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=60, cwd=exe.parent,
                           creationflags=subprocess.CREATE_NO_WINDOW)
    except (OSError, subprocess.TimeoutExpired) as e:
        print(f"  推理用例 {i}: FAIL（{e}）")
        return False
    if r.returncode != 0:
        print(f"  推理用例 {i}: FAIL（退出码 {r.returncode}）: {r.stderr.strip()}")
        return False
    try:
        got = json.loads(r.stdout).get("inference")
    except Exception as e:
        print(f"  推理用例 {i}: FAIL（JSON 解析失败: {e}）")
        return False
    ok = got == expected
    print(f"  推理用例 {i}: {'PASS' if ok else 'FAIL'}")
    if not ok:
        print(f"    inference: 期望 {expected} 实际 {got}")
    return ok


def run_layout_case(i, ui, expected, exe, state):
    data = {
        "proxy": {"mode": "none", "host": "127.0.0.1", "port": 7890,
                  "user": "", "pass": ""},
        "mirrorchyan_cdk": "",
        "llm": {"enabled": False, "base_url": "https://api.deepseek.com",
                "api_key": "", "model": "deepseek-chat"},
        "startup_update": {},
    }
    if ui is not None:
        data["ui"] = ui
    state.parent.mkdir(parents=True, exist_ok=True)
    state.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    try:
        r = subprocess.run([str(exe), "--settings-dump"], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=60, cwd=exe.parent,
                           creationflags=subprocess.CREATE_NO_WINDOW)
    except (OSError, subprocess.TimeoutExpired) as e:
        print(f"  布局用例 {i}: FAIL（{e}）")
        return False
    if r.returncode != 0:
        print(f"  布局用例 {i}: FAIL（退出码 {r.returncode}）: {r.stderr.strip()}")
        return False
    try:
        got = json.loads(r.stdout).get("ui", {}).get("sched_layout")
    except Exception as e:
        print(f"  布局用例 {i}: FAIL（JSON 解析失败: {e}）")
        return False
    ok = got == expected
    print(f"  布局用例 {i}: {'PASS' if ok else 'FAIL'}")
    if not ok:
        print(f"    ui.sched_layout: 期望 {expected} 实际 {got}")
    return ok


def run_case(i, su, exe, state, expect=None):
    data = {
        "proxy": {"mode": "none", "host": "127.0.0.1", "port": 7890,
                  "user": "", "pass": ""},
        "mirrorchyan_cdk": "",
        "llm": {"enabled": False, "base_url": "https://api.deepseek.com",
                "api_key": "", "model": "deepseek-chat"},
        "startup_update": su,
    }
    state.parent.mkdir(parents=True, exist_ok=True)
    state.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")

    try:
        r = subprocess.run([str(exe), "--settings-dump"], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=60, cwd=exe.parent,
                           creationflags=subprocess.CREATE_NO_WINDOW)
    except (OSError, subprocess.TimeoutExpired) as e:
        print(f"  用例 {i}: FAIL（{e}）")
        return False
    if r.returncode != 0:
        print(f"  用例 {i}: FAIL（退出码 {r.returncode}）: {r.stderr.strip()}")
        return False
    try:
        got = json.loads(r.stdout).get("startup_update", {})
    except Exception as e:
        print(f"  用例 {i}: FAIL（JSON 解析失败: {e}）")
        return False

    exp = expect if expect is not None else su
    ok = all(got.get(k) == v for k, v in exp.items())
    print(f"  用例 {i}: {'PASS' if ok else 'FAIL'}")
    if not ok:
        for k, v in exp.items():
            g = got.get(k)
            if g != v:
                print(f"    {k}: 期望 {v} 实际 {g}")
    return ok


def run_channel_default_case(exe, state):
    su = {"update_channel_maa": "", "update_channel_maaend": ""}
    return run_case("渠道缺省", su, exe, state, expect=su)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True, help="AutoHub.exe to copy and test")
    source = parser.parse_args().exe.resolve()
    if not source.is_file():
        parser.error(f"not a file: {source}")

    print("=== 启动/更新设置持久化测试 ===")
    with tempfile.TemporaryDirectory(prefix="autohub-settings-") as temp:
        sandbox = Path(temp)
        exe = sandbox / "AutoHub.exe"
        shutil.copyfile(source, exe)
        state = sandbox / "AutoHubData" / "state" / "settings.json"
        results = [run_case(i, su, exe, state) for i, su in enumerate(CASES, 1)]
        results.append(run_channel_default_case(exe, state))
        results.append(run_case(
            "渠道非法值", {"update_channel_maa": "bogus", "update_channel_maaend": "nightly"},
            exe, state,
            expect={"update_channel_maa": "stable", "update_channel_maaend": "beta"}))
        results += [run_layout_case(i, ui, exp, exe, state)
                    for i, (ui, exp) in enumerate(LAYOUT_CASES, 1)]
        results += [run_inference_case(i, inf, exp, exe, state)
                    for i, (inf, exp) in enumerate(INFERENCE_CASES, 1)]
    all_ok = all(results)
    print("\n" + ("ALL PASS" if all_ok else "FAILED"))
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())