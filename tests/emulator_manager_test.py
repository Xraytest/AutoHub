"""MuMu Core 模拟器管理沙箱测试（不触碰真实 build/state 与 build/emulators）。

用法：python tests/emulator_manager_test.py
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

BUILD = Path(r"D:\WorkSpace\projects\maa\maa-hub-cpp\build")
SANDBOX = BUILD / "_emu_test"
EXE = str(SANDBOX / "MaaHub.exe")
STATE = SANDBOX / "MaaHubData" / "state"
EMUS = SANDBOX / "MaaHubData" / "emulators"

results = []


def run(args, timeout=120):
    r = subprocess.run([EXE] + args, capture_output=True, timeout=timeout, cwd=str(SANDBOX))
    out = (r.stdout or b"").decode("utf-8", "replace")
    err = (r.stderr or b"").decode("utf-8", "replace")
    return r.returncode, out, err


def check(name, ok, extra=""):
    results.append((name, ok))
    print(f"  [{'OK' if ok else 'FAIL'}] {name}" + (f" — {extra}" if extra else ""))


def main() -> int:
    shutil.rmtree(SANDBOX, ignore_errors=True)
    SANDBOX.mkdir(parents=True)
    shutil.copy2(BUILD / "MaaHub.exe", EXE)
    if (BUILD / "config.json").exists():
        shutil.copy2(BUILD / "config.json", SANDBOX / "config.json")

    # 1. 空目录：状态可解析、实例为空
    rc, out, _ = run(["--cli", "emulators", "status", "--json"])
    data = {}
    try:
        data = json.loads(out)
    except Exception:
        pass
    check("status --json 有效", rc == 0 and isinstance(data.get("runtime"), dict) and data.get("instances") == [],
          f"rc={rc}")
    check("运行时只报 MuMu 模式",
          data.get("runtime", {}).get("mode") == "mumu-core",
          str(data.get("runtime")))

    # 2. AVD 子命令必须已移除
    for sub in ("create", "install-image", "install-runtime", "install-all", "clone", "base"):
        rc_x, out_x, _ = run(["--cli", "emulators", sub])
        check(f"AVD 子命令 {sub} 已移除", rc_x != 0 and "unknown emulators subcommand" in out_x, out_x.strip())

    # 3. 绑定：无实例时拒绝，且不破坏状态
    STATE.mkdir(parents=True, exist_ok=True)
    (STATE / "executors.json").write_text(
        json.dumps({"executors": [{"id": "exec-maa1", "kind": "maa", "label": "MAA测试",
                                   "account_id": "", "core_id": "", "enabled": True, "created_at": 1}]}),
        encoding="utf-8"
    )
    rc_b, out_b, _ = run(["--cli", "emulators", "bind", "exec-maa1", "nope"])
    check("绑定不存在的实例被拒绝", rc_b != 0 and "emulator not found" in out_b, out_b.strip())

    # 4. 伪造一个内核实例目录：状态文件登记后列表可见
    (STATE / "emulators.json").write_text(json.dumps({"emulators": [{
        "id": "emu-test1", "index": 3, "name": "MAA_1", "game": "arknights",
        "port": 16487, "width": 1080, "height": 1920, "created_at": 1}]}), encoding="utf-8")
    rc_l, out_l, _ = run(["--cli", "emulators", "list"])
    check("实例列表读取状态文件",
          rc_l == 0 and "emu-test1" in out_l and "127.0.0.1:16487" in out_l, out_l.strip())

    # 5. 离屏渲染模拟器页
    png_path = SANDBOX / "emulators_page.png"
    rc_r, _, err_r = run(["--dump-render", str(png_path), "emulators"], timeout=120)
    png_ok = png_path.exists() and png_path.stat().st_size > 1000 and png_path.read_bytes()[:4] == b"\x89PNG"
    check("--dump-render emulators 成功", rc_r == 0 and png_ok,
          f"rc={rc_r} size={png_path.stat().st_size if png_path.exists() else 0}")

    shutil.rmtree(SANDBOX, ignore_errors=True)
    failed = [name for name, ok in results if not ok]
    print(f"\n总结: {len(results) - len(failed)}/{len(results)} 通过")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
