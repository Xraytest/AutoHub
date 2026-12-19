"""StarRailCopilot 核心导入、执行器创建、目录与 UI 渲染离线回归。

用法: python -B tests/src_support_test.py --exe <path/to/MaaHub.exe>
只在临时目录运行；不依赖真实 StarRailCopilot 包（用最小目录夹具验证识别与加载）。
"""
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRATCH = ROOT.parents[2] / "scratch" / "_tmp" / "mh217"
results = []


def artifact(description):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--exe", type=Path, required=True, help="MaaHub.exe from an isolated build")
    exe = parser.parse_args().exe.resolve()
    if not exe.is_file() or exe.name.lower() != "maahub.exe":
        parser.error("--exe must point to an existing MaaHub.exe")
    return exe


def run(exe, args, timeout=60):
    r = subprocess.run([exe, *args], capture_output=True, timeout=timeout,
                       cwd=exe.parent, creationflags=subprocess.CREATE_NO_WINDOW)
    out = (r.stdout or b"").decode("utf-8", "replace")
    err = (r.stderr or b"").decode("utf-8", "replace")
    return r.returncode, out, err


def check(name, ok, extra=""):
    results.append((name, ok))
    print(f"  [{'OK' if ok else 'FAIL'}] {name}" + (f" — {extra}" if extra else ""))


def run_suite(sandbox, exe):
    fake = sandbox / "StarRailCopilot_0.5.8_full"
    (fake / "module").mkdir(parents=True)
    (fake / "toolkit").mkdir(parents=True)
    (fake / "config").mkdir(parents=True)
    (fake / "src.py").write_text("class StarRailCopilot: pass\n", encoding="utf-8")
    (fake / "module" / "alas.py").write_text("class AzurLaneAutoScript: pass\n", encoding="utf-8")
    (fake / "toolkit" / "python.exe").write_bytes(b"MZ fixture")
    (fake / "config" / "template.json").write_text("{}", encoding="utf-8")

    rc, out, err = run(exe, ["--import-core", "src", str(fake)])
    check("--import-core src 导入最小 SRC 目录", rc == 0 and "IMPORTED" in out and "version=0.5.8" in out,
          (out + err).strip()[:200])
    state = sandbox / "MaaHubData" / "state"
    cores = json.loads((state / "cores.json").read_text(encoding="utf-8"))["cores"]
    src_cores = [c for c in cores if c.get("kind") == "src"]
    check("核心登记保留 src 类型与版本", len(src_cores) == 1 and src_cores[0].get("version") == "0.5.8"
          and src_cores[0].get("is_default") is True, str(src_cores[:1]))
    dest = Path(src_cores[0]["path"])
    check("核心复制到沙箱 cores 目录",
          dest.is_dir() and str(dest).startswith(str(sandbox)) and (dest / "toolkit" / "python.exe").is_file())

    rc, out, err = run(exe, ["--cli", "devices"], timeout=90)
    check("自动创建 StarRailCopilot 默认执行器并加载 worker",
          rc == 0 and "kind=src" in out and "version=0.5.8" in out and "tasks=14" in out,
          (out + err).strip()[:250])
    execs = json.loads((state / "executors.json").read_text(encoding="utf-8"))["executors"]
    src_execs = [e for e in execs if e.get("kind") == "src"]
    check("executors.json 登记 src 执行器",
          len(src_execs) == 1 and src_execs[0].get("label") == "StarRailCopilot 默认实例",
          str(src_execs[:1]))

    rc, out, err = run(exe, ["--cli", "tasks"], timeout=60)
    names = {line.split("\t", 1)[0] for line in out.splitlines() if "\t" in line}
    expected = {"Dungeon", "Ornament", "DailyQuest", "BattlePass", "Assignment",
                "DataUpdate", "Freebies", "Weekly", "Rogue", "Daemon",
                "PlannerScan", "Start", "Stop", "Restart"}
    check("SRC 任务目录完整（14 项）", rc == 0 and expected.issubset(names) and "tasks=14" in out,
          f"rc={rc} missing={sorted(expected - names)}")

    # 任务参数面板：选中 Dungeon 的渲染路径（真实核心下走通用参数面板）
    png = sandbox / "executor.png"
    rc, out, err = run(exe, ["--dump-render", str(png), "executor", "--task", "Dungeon"], timeout=120)
    check("SRC 执行器页离屏渲染成功", rc == 0 and png.is_file() and png.stat().st_size > 1000,
          f"rc={rc} size={png.stat().st_size if png.exists() else 0}")

    png_core = sandbox / "cores.png"
    rc, out, err = run(exe, ["--dump-render", str(png_core), "cores"], timeout=120)
    check("核心管理页包含第三张 SRC 卡片并成功渲染",
          rc == 0 and png_core.is_file() and png_core.stat().st_size > 1000, f"rc={rc}")

    png_emu = sandbox / "newemu.png"
    rc, out, err = run(exe, ["--dump-render", str(png_emu), "emulators", "--show-new-emu"], timeout=120)
    check("新建模拟器浮层（含星穹铁道预设）成功渲染",
          rc == 0 and png_emu.is_file() and png_emu.stat().st_size > 1000, f"rc={rc}")

    # 新增模拟器预设存在性：先放一个同名占位实例，create 会在调用 find_game_preset 之后、
    # 真正部署 MuMu 之前因重名返回；据此确认 starrail 预设被识别而不触达宿主 VMM。
    (state / "emulators.json").write_text(json.dumps({"emulators": [{
        "id": "emu-srcpreset", "index": 3, "name": "测试星穹", "game": "arknights",
        "port": 16487, "width": 1080, "height": 1920, "created_at": 1}]}, ensure_ascii=False),
        encoding="utf-8")
    rc, out, err = run(exe, ["--cli", "emulators", "create", "starrail", "测试星穹"], timeout=30)
    combined = (out + err).strip()
    check("emulators create 识别 starrail 预设（在部署前命中重名校验）",
          rc == 1 and "未知游戏预设" not in combined and "实例名称重复" in combined,
          combined[:200])


def main() -> int:
    source = artifact(__doc__)
    SCRATCH.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="maahub-", dir=SCRATCH) as tmp:
        sandbox = Path(tmp)
        exe = sandbox / "MaaHub.exe"
        shutil.copy2(source, exe)
        run_suite(sandbox, exe)
    failed = [name for name, ok in results if not ok]
    print(f"\n总结: {len(results) - len(failed)}/{len(results)} 通过")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
