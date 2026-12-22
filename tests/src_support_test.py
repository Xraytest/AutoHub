"""StarRailCopilot 核心导入、执行器创建、目录与 UI 渲染离线回归。

用法: python -B tests/src_support_test.py --exe <path/to/AutoHub.exe>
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
    parser.add_argument("--exe", type=Path, required=True, help="AutoHub.exe from an isolated build")
    exe = parser.parse_args().exe.resolve()
    if not exe.is_file() or exe.name.lower() != "autohub.exe":
        parser.error("--exe must point to an existing AutoHub.exe")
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
    arg_dir = fake / "module" / "config" / "argument"
    i18n_dir = fake / "module" / "config" / "i18n"
    arg_dir.mkdir(parents=True)
    i18n_dir.mkdir(parents=True)
    args = {
        "Dungeon": {
            "Dungeon": {
                "Name": {"type": "select", "value": "do_not_use", "option": ["do_not_use", "Calyx_X"]},
                "Team": {"type": "select", "value": 1, "option": [1, 2]},
            },
            "TrailblazePower": {
                "UseFuel": {"type": "checkbox", "value": False},
                "FuelReserve": {"type": "input", "value": 5},
            },
            "Scheduler": {"Enable": {"type": "checkbox", "value": True}},
        },
        "Ornament": {
            "Ornament": {
                "Dungeon": {"type": "select", "value": "Divergent_A", "option": ["Divergent_A", "Divergent_B"]},
                "UseImmersifier": {"type": "state", "value": True, "option": [True, False]},
            },
            "Scheduler": {"Enable": {"type": "checkbox", "value": True}},
        },
        "Rogue": {
            "RogueWorld": {
                "World": {"type": "select", "value": "World_8", "option": ["World_8", "World_9"]},
            },
            "RogueBlessing": {
                "CustomBlessingFilter": {"type": "textarea", "value": "A > B"},
            },
            "Scheduler": {"Enable": {"type": "checkbox", "value": True}},
        },
        "Daemon": {
            "Daemon": {"Enable": {"type": "checkbox", "value": True}},
        },
    }
    for sched_task in ("Assignment", "Freebies", "Weekly", "DailyQuest", "BattlePass",
                       "DataUpdate", "Restart"):
        args[sched_task] = {"Scheduler": {"Enable": {"type": "checkbox", "value": True}}}
    zh = {
        "Dungeon": {
            "_info": {"name": "每日副本设置", "help": "打本清体力直到清空"},
            "Name": {"name": "副本名称", "help": "默认打本设置", "do_not_use": "不参与每日副本", "Calyx_X": "材料：信用点（测试）"},
            "Team": {"name": "打本队伍", "1": "1", "2": "2"},
            "UseFuel": {"name": "使用燃料"},
            "FuelReserve": {"name": "保留 X 燃料"},
        },
        "Ornament": {
            "_info": {"name": "饰品提取设置", "help": ""},
            "Dungeon": {"name": "副本名称", "Divergent_A": "饰品：测试 A", "Divergent_B": "饰品：测试 B"},
            "UseImmersifier": {"name": "使用沉浸器领取遗器", "True": "已启用"},
        },
        "RogueWorld": {"_info": {"name": "模拟宇宙设置", "help": ""}, "World": {"name": "模拟宇宙关卡", "World_8": "第八世界", "World_9": "第九世界"}},
        "RogueBlessing": {"_info": {"name": "祝福设置", "help": ""}, "CustomBlessingFilter": {"name": "自定义祝福过滤器", "help": "仅自定义时生效"}},
        "Scheduler": {"_info": {"name": "启用该功能", "help": ""}, "Enable": {"name": "启用该功能"}},
        "Daemon": {"_info": {"name": "剧情连点器设置", "help": ""}, "Enable": {"name": "启用剧情连点器"}},
    }
    tpl = {
        "Dungeon": {"Dungeon": {"Name": "do_not_use", "Team": 1}, "TrailblazePower": {"UseFuel": False, "FuelReserve": 5}},
        "Ornament": {"Ornament": {"Dungeon": "Divergent_A", "UseImmersifier": True}},
        "Rogue": {"RogueWorld": {"World": "World_8"}, "RogueBlessing": {"CustomBlessingFilter": "A > B"}, "Scheduler": {"Enable": True}},
        "Daemon": {"Daemon": {"Enable": True}},
    }
    tpl["Dungeon"]["Scheduler"] = {"Enable": True}
    tpl["Ornament"]["Scheduler"] = {"Enable": True}
    for sched_task in ("Assignment", "Freebies", "Weekly", "DailyQuest", "BattlePass",
                       "DataUpdate", "Restart"):
        tpl[sched_task] = {"Scheduler": {"Enable": True}}
    (arg_dir / "args.json").write_text(json.dumps(args, ensure_ascii=False), encoding="utf-8")
    (i18n_dir / "zh-CN.json").write_text(json.dumps(zh, ensure_ascii=False), encoding="utf-8")
    (fake / "config" / "template.json").write_text(json.dumps(tpl, ensure_ascii=False), encoding="utf-8")

    rc, out, err = run(exe, ["--import-core", "src", str(fake)])
    check("--import-core src 导入最小 SRC 目录", rc == 0 and "IMPORTED" in out and "version=0.5.8" in out,
          (out + err).strip()[:200])
    state = sandbox / "AutoHubData" / "state"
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

    # 任务参数目录：从核心 args.json / zh-CN.json / template.json 动态生成类型与下拉选项
    src_id = src_execs[0]["id"]
    rc, out, err = run(exe, ["--cli", "tasks", src_id, "--json"], timeout=60)
    lines = [ln for ln in out.splitlines() if ln.strip().startswith("[")]
    cat = {t["name"]: t for t in json.loads(lines[-1])} if rc == 0 and lines else {}
    dparams = {p["name"]: p for p in cat.get("Dungeon", {}).get("params", [])}
    dname = dparams.get("dungeon", {})
    dteam = dparams.get("team", {})
    check("SRC 任务显示名对齐官方中文名",
          cat.get("Dungeon", {}).get("description") == "每日副本"
          and cat.get("Ornament", {}).get("description") == "饰品提取"
          and cat.get("Assignment", {}).get("description") == "委托"
          and cat.get("Daemon", {}).get("description") == "剧情连点器",
          str({k: cat.get(k, {}).get("description") for k in ("Dungeon", "Ornament", "Assignment", "Daemon")}))
    check("枚举项渲染为 select 并带本地化选项",
          dname.get("type") == "select" and dname.get("description") == "副本名称"
          and [o.get("label") for o in dname.get("options", [])] == ["不参与每日副本", "材料：信用点（测试）"]
          and dname.get("default") == "do_not_use",
          json.dumps(dname, ensure_ascii=False)[:220])
    check("数字选项保留整数类型供配置写回",
          dteam.get("type") == "select" and dteam.get("description") == "打本队伍"
          and [o.get("value") for o in dteam.get("options", [])] == [1, 2]
          and dteam.get("default") == 1,
          json.dumps(dteam, ensure_ascii=False)[:180])
    dfuel = dparams.get("use_fuel", {})
    dres = dparams.get("fuel_reserve", {})
    check("勾选项为 bool、数值项为 number",
          dfuel.get("type") == "bool" and dfuel.get("default") is False
          and dres.get("type") == "number" and dres.get("default") == 5,
          f"use_fuel={dfuel.get('type')} fuel_reserve={dres.get('type')}")
    sched_tasks = ("Dungeon", "Ornament", "Assignment", "Freebies", "Weekly", "Rogue",
                   "DailyQuest", "BattlePass", "DataUpdate", "Restart")
    sched_missing = []
    for t in sched_tasks:
        sp = {p["name"]: p for p in cat.get(t, {}).get("params", [])}.get("scheduler_enable")
        if not sp or sp.get("type") != "bool" or sp.get("default") is not True:
            sched_missing.append(t)
    dparams_all = {p["name"]: p for p in cat.get("Daemon", {}).get("params", [])}
    daemon_enable = dparams_all.get("enable", {})
    check("Core 默认勾选项补全（Scheduler.Enable / Daemon.Enable）",
          not sched_missing and daemon_enable.get("type") == "bool"
          and daemon_enable.get("default") is True
          and daemon_enable.get("description") == "启用剧情连点器",
          f"missing={sched_missing} daemon={daemon_enable}")
    rparams = {p["name"]: p for p in cat.get("Rogue", {}).get("params", [])}
    rfilter = rparams.get("custom_blessing_filter", {})
    check("textarea 字段识别为多行文本并带分组元数据",
          rfilter.get("type") == "text" and rfilter.get("group") == "RogueBlessing"
          and rfilter.get("group_label") == "祝福设置"
          and rfilter.get("description") == "自定义祝福过滤器",
          json.dumps(rfilter, ensure_ascii=False)[:220])

    # 任务参数面板：--dump-exec 直接选中 SRC 执行器与任务离屏渲染
    png = sandbox / "executor.png"
    rc, out, err = run(exe, ["--dump-size", "1400x900", "--dump-exec", src_id,
                             "--dump-render", str(png), "executor", "Dungeon"], timeout=120)
    check("SRC 执行器页离屏渲染成功（--dump-exec 选中 SRC）",
          rc == 0 and png.is_file() and png.stat().st_size > 1000 and f"selected exec={src_id}" in (out + err),
          f"rc={rc} size={png.stat().st_size if png.exists() else 0}")

    png_rogue = sandbox / "executor_rogue.png"
    rc, out, err = run(exe, ["--dump-size", "1400x900", "--dump-exec", src_id,
                             "--dump-render", str(png_rogue), "executor", "Rogue"], timeout=120)
    check("SRC 多行文本配置页离屏渲染成功",
          rc == 0 and png_rogue.is_file() and png_rogue.stat().st_size > 1000,
          f"rc={rc} size={png_rogue.stat().st_size if png_rogue.exists() else 0}")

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
    with tempfile.TemporaryDirectory(prefix="autohub-", dir=SCRATCH) as tmp:
        sandbox = Path(tmp)
        exe = sandbox / "AutoHub.exe"
        shutil.copy2(source, exe)
        run_suite(sandbox, exe)
    failed = [name for name, ok in results if not ok]
    print(f"\n总结: {len(results) - len(failed)}/{len(results)} 通过")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
