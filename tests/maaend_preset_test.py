"""MaaEnd 官方任务预设（REQ-205）/ ADB close 映射 / 选项 controller 过滤离线回归。
用法: python tests/maaend_preset_test.py --exe <path/to/AutoHub.exe>

只在临时目录运行可执行文件副本；仅通过 cores.json 指向项目内只读 MaaEndCore，
不改动 project build 下的 state/日志/配置。
"""
import argparse
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def strip_jsonc(text):
    out, i, n, in_str, esc = [], 0, len(text), False, False
    while i < n:
        c = text[i]
        if in_str:
            out.append(c)
            if esc:
                esc = False
            elif c == "\\":
                esc = True
            elif c == '"':
                in_str = False
            i += 1
            continue
        if c == '"':
            in_str = True
            out.append(c)
            i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] not in "\r\n":
                i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                i += 1
            i += 2
            continue
        out.append(c)
        i += 1
    return "".join(out)


def load_jsonc(path):
    with open(path, encoding="utf-8-sig") as f:
        return json.loads(strip_jsonc(f.read()))


def find_core():
    cands = []
    for base in (ROOT / "build" / "AutoHubData" / "cores",):
        for p in base.glob("maaend-*"):
            if (p / "interface.json").is_file() and (p / "maafw" / "MaaFramework.dll").is_file():
                cands.append(p)
    if not cands:
        raise SystemExit("找不到 MaaEnd core（build/AutoHubData/cores/maaend-*）")
    return sorted(cands)[-1]


def core_presets(core):
    iface = load_jsonc(core / "interface.json")
    out = {}
    for rel in iface.get("import", []):
        if not rel.endswith(".json") or "preset" not in rel:
            continue
        p = core / rel.replace("/", os.sep)
        if not p.is_file():
            continue
        d = load_jsonc(p)
        for pr in d.get("preset", []) or []:
            if isinstance(pr, dict) and pr.get("name"):
                out[pr["name"]] = pr
    return out


def run(exe, args, timeout=600):
    return subprocess.run([str(exe)] + args, cwd=exe.parent, capture_output=True,
                          text=True, encoding="utf-8", errors="replace", timeout=timeout,
                          creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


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
    core = find_core()
    raw_presets = core_presets(core)
    fails = []

    def check(name, ok, extra=""):
        print(f"  [{'OK' if ok else 'FAIL'}] {name}" + (f" — {extra}" if extra else ""))
        if not ok:
            fails.append(name)

    print("=== MaaEnd 官方预设 / 日志显示离线测试 ===")
    with tempfile.TemporaryDirectory(prefix="autohub-end-preset-") as td:
        sandbox = Path(td)
        exe = sandbox / "AutoHub.exe"
        shutil.copyfile(source, exe)
        state = sandbox / "AutoHubData" / "state"
        state.mkdir(parents=True)
        eid = "exec-preset-test"
        core_id = "core-end-preset"
        (state / "cores.json").write_text(json.dumps({"cores": [{
            "id": core_id, "kind": "maaend", "name": "MaaEnd Core", "path": str(core),
            "version": "v3.0.0", "core_ver": "v5.16.0-beta.2", "is_default": True,
        }], "updated_at": 1}, ensure_ascii=False), encoding="utf-8")
        # 托管模拟器执行器：connect.mode=adb（与现役 MaaEnd 执行器一致）
        (state / "executors.json").write_text(json.dumps({"executors": [{
            "id": eid, "kind": "maaend", "label": "测试终末地", "account_id": "",
            "core_id": core_id, "enabled": True, "created_at": 1,
            "connect": {"mode": "adb"},
        }]}, ensure_ascii=False), encoding="utf-8")

        # 1) 官方预设解析：顺序/标签/任务数/enabled/option 规范化
        r = run(exe, ["--cli", "presets", eid, "--json"])
        check("presets 命令退出 0", r.returncode == 0, r.stderr.strip()[-200:])
        presets = json.loads(r.stdout or "[]") if r.returncode == 0 else []
        by_name = {p.get("name"): p for p in presets}
        check("内置四套预设完整", [p.get("name") for p in presets] ==
              ["DailyFull", "QuickDaily", "RealtimeAssist", "IndependentTasks"],
              ",".join(p.get("name", "?") for p in presets))
        check("预设中文标签已解析",
              [p.get("label") for p in presets] == ["全套日常", "快速日常", "实时辅助", "独立任务"],
              str([p.get("label") for p in presets]))
        check("预设说明已解析", all(p.get("description") for p in presets))

        def tasks_of(pn):
            return (by_name.get(pn) or {}).get("tasks") or []

        raw_daily_names = [t["name"] for t in raw_presets["DailyFull"]["task"]]
        # ADB 执行器上 CloseGamePC（主机端动作）适配为安卓端 CloseGame，其余保持官方顺序
        exp_daily_names = ["CloseGame" if n == "CloseGamePC" else n for n in raw_daily_names]
        daily = tasks_of("DailyFull")
        quick = tasks_of("QuickDaily")
        realtime = tasks_of("RealtimeAssist")
        indep = tasks_of("IndependentTasks")
        check("DailyFull 20 项版本顺序完整（预设目录保留官方 CloseGamePC，应用时再按 ADB 映射）",
              [t.get("name") for t in daily] == raw_daily_names,
              f"{len(daily)} items")
        check("DailyFull enabled=false 保留但不勾选",
              [t["name"] for t in daily if t.get("enabled", True) is False] ==
              ["AccountSwitch", "AutoStockStaple", "AutoCollect", "AutoEssence"])
        check("QuickDaily/RealtimeAssist/IndependentTasks 数量",
              [len(quick), len(realtime), len(indep)] == [7, 1, 18],
              f"{len(quick)}/{len(realtime)}/{len(indep)}")

        dmap = {t["name"]: t for t in daily}
        qmap = {t["name"]: t for t in quick}
        rm0 = realtime[0] if realtime else {}
        diji = (dmap.get("DijiangRewards") or {}).get("option") or {}
        check("switch/checkbox 规范化成 bool",
              diji.get("StageTaskSetting") is True and diji.get("ClueSetting") is True
              and diji.get("FastCollectClue") is False, str(diji)[:160])
        prot = (dmap.get("ProtocolSpace") or {}).get("option") or {}
        check("select 规范化成本地化标签",
              isinstance(prot.get("ProtocolSpaceMode"), str)
              and prot.get("ProtocolSpaceMode") not in ("", "TargetInventory")
              and prot.get("ProtocolSpaceObtainModeClaim") not in ("", "ObtainScaling1"),
              str(prot))
        check("input 嵌套对象与多选数组保持原样",
              isinstance((qmap.get("CreditShoppingN2", {}).get("option") or {})
                         .get("CreditShoppingClueSend"), dict)
              and isinstance((dmap.get("AutoCollect", {}).get("option") or {})
                             .get("AutoCollectWulingCommonItems"), list))
        check("RealtimeAssist 选项已规范化",
              (rm0.get("option") or {}).get("AutoSkip") is True
              and (rm0.get("option") or {}).get("AutoPat") is False,
              str((rm0.get("option") or {}).get("AutoPat")))

        # 2) 规范化前后经 --cli override 构造出的 entry/pipeline_override 完全一致
        for pn in ("DailyFull", "QuickDaily", "RealtimeAssist"):
            raw_opts = {t["name"]: t.get("option", {}) for t in raw_presets[pn].get("task", [])
                        if isinstance(t, dict) and t.get("option")}
            norm_opts = {t["name"]: t.get("option", {}) for t in by_name[pn]["tasks"]
                         if t.get("option")}
            if not raw_opts:
                continue

            def ask(params):
                rr = run(exe, ["--cli", "override", eid, "*", json.dumps(params, ensure_ascii=False)])
                plans = {}
                if rr.returncode == 0:
                    for line in rr.stdout.splitlines():
                        if "\t" in line:
                            k, v = line.split("\t", 1)
                            plans[k] = json.loads(v)
                return plans

            a, b = ask(raw_opts), ask(norm_opts)
            diff = [t for t in raw_opts if a.get(t) != b.get(t)]
            check(f"{pn} 规范化前后 override 等价", not diff, ",".join(diff[:5]))

        # 2b) 选项 controller 白名单：ADB 下云游戏专用 ClientVersionCloudLocked 不得覆盖 CN 包名；
        #     CloseGamePC 在 ADB 映射 CloseGame 后应停 CN 终末地包
        r = run(exe, ["--cli", "override", eid, "AndroidOpenGame", "{}"])
        og = json.loads(r.stdout.splitlines()[-1]) if r.returncode == 0 and r.stdout.strip() else {}
        og_txt = json.dumps(og, ensure_ascii=False)
        check("ADB AndroidOpenGame 使用 CN 包名（忽略 CloudADB 选项）",
              "com.hypergryph.endfield/com.u8.sdk.U8UnityContext" in og_txt
              and "cloud.endfield" not in og_txt, og_txt[:240])
        r = run(exe, ["--cli", "override", eid, "CloseGame", "{}"])
        cg = json.loads(r.stdout.splitlines()[-1]) if r.returncode == 0 and r.stdout.strip() else {}
        cg_txt = json.dumps(cg, ensure_ascii=False)
        check("ADB CloseGame 停 CN 终末地包（忽略 CloudADB 选项）",
              '"package": "com.hypergryph.endfield"' in cg_txt
              and "cloud.endfield" not in cg_txt, cg_txt[:240])

        # 3) 首次打开无队列：基于 DailyFull 铺设（ADB 前置 AndroidOpenGame，默认不勾选关游）
        r = run(exe, ["--dump-render", str(sandbox / "default.png"), "executor"])
        check("默认种子渲染退出 0", r.returncode == 0, r.stderr.strip()[-200:])
        lists = json.loads((state / "task-lists.json").read_text(encoding="utf-8"))
        checks = json.loads((state / "task-checks.json").read_text(encoding="utf-8"))
        exp_seed_names = ["AndroidOpenGame"] + exp_daily_names
        check("默认队列为 DailyFull 顺序并前置 AndroidOpenGame（ADB CloseGame 映射）",
              lists.get(eid) == exp_seed_names, str(lists.get(eid))[:140])
        exp_seed_enabled = ({"CloseGame" if t["name"] == "CloseGamePC" else t["name"]
                             for t in daily if t.get("enabled", True)}
                            - {"CloseGame", "CloseGamePC"}) | {"AndroidOpenGame"}
        check("默认勾选 16 项（前置 AndroidOpenGame，默认不勾选 CloseGame）",
              set(checks.get(eid) or []) == exp_seed_enabled
              and len(checks.get(eid) or []) == 16, f"{len(checks.get(eid) or [])} checked")
        params = (json.loads((state / "task-params.json").read_text(encoding="utf-8")) or {}).get(eid, {})
        check("默认种子写入官方选项参数",
              (params.get("DijiangRewards") or {}).get("ClueSetting") is True
              and "CreditShoppingClueSend" in (params.get("CreditShoppingN2") or {}))

        # 4) 一键替换：已有自定义队列/重复实例/旧参数 -> 应用 QuickDaily 后完全替换
        old_list = ["Fight", "Custom", "VisitFriends#2"]
        (state / "task-lists.json").write_text(json.dumps({eid: old_list}, ensure_ascii=False), encoding="utf-8")
        (state / "task-order.json").write_text(json.dumps({eid: old_list}, ensure_ascii=False), encoding="utf-8")
        (state / "task-checks.json").write_text(json.dumps({eid: ["Fight", "Custom"]}, ensure_ascii=False), encoding="utf-8")
        (state / "task-params.json").write_text(json.dumps({eid: {
            "Fight": {"times": 99}, "VisitFriends": {"OldKey": True}, "Custom": {"task_names": ["x"]},
        }}, ensure_ascii=False), encoding="utf-8")
        (state / "task-alias.json").write_text(json.dumps({eid + "|Custom": "旧别名"}, ensure_ascii=False), encoding="utf-8")
        r = run(exe, ["--dump-render", str(sandbox / "quick.png"), "executor",
                      "--apply-preset", "QuickDaily"])
        check("apply-preset QuickDaily 退出 0", r.returncode == 0 and "ok=1" in r.stderr,
              r.stderr.strip()[-200:])
        qorder = [t["name"] for t in quick]
        lists = json.loads((state / "task-lists.json").read_text(encoding="utf-8"))[eid]
        order = json.loads((state / "task-order.json").read_text(encoding="utf-8"))[eid]
        checks = json.loads((state / "task-checks.json").read_text(encoding="utf-8"))[eid]
        params = json.loads((state / "task-params.json").read_text(encoding="utf-8"))[eid]
        alias = json.loads((state / "task-alias.json").read_text(encoding="utf-8"))
        quick_exp = ["CloseGame" if n == "CloseGamePC" else n for n in qorder]
        check("替换后队列顺序 = QuickDaily（ADB CloseGame 映射）",
              lists == quick_exp and order == quick_exp, str(lists))
        check("替换后移除旧任务/重复实例/旧别名",
              "Fight" not in lists and "Custom" not in lists and "VisitFriends#2" not in lists
              and (eid + "|Custom") not in alias)
        check("替换后勾选 = 7 项", set(checks) == set(quick_exp) and len(checks) == 7)
        dopt = (by_name["QuickDaily"]["tasks"][1].get("option") or {})
        copt = (by_name["QuickDaily"]["tasks"][2].get("option") or {})
        dropt = (by_name["QuickDaily"]["tasks"][5].get("option") or {})
        check("替换后参数写入 QuickDaily 官方选项",
              all(params.get("DijiangRewards", {}).get(k) == v for k, v in dopt.items())
              and all(params.get("CreditShoppingN2", {}).get(k) == v for k, v in copt.items())
              and all(params.get("DailyRewards", {}).get(k) == v for k, v in dropt.items()))
        check("替换后旧任务参数已清除",
              "Fight" not in params and "OldKey" not in params.get("VisitFriends", {})
              and "Custom" not in params, str(list(params.keys())))

        # 5) 再次替换为 DailyFull：顺序恢复 20 项、仅 16 项勾选、无 QuickDaily 残留参数
        r = run(exe, ["--dump-render", str(sandbox / "daily.png"), "executor",
                      "--apply-preset", "DailyFull"])
        lists = json.loads((state / "task-lists.json").read_text(encoding="utf-8"))[eid]
        checks = json.loads((state / "task-checks.json").read_text(encoding="utf-8"))[eid]
        params = json.loads((state / "task-params.json").read_text(encoding="utf-8"))[eid]
        check("DailyFull 替换 20 项/16 勾选",
              r.returncode == 0 and lists == exp_daily_names
              and len(checks) == 16, f"{len(lists)}/{len(checks)}")
        check("DailyFull 覆盖 QuickDaily 旧参数（无 DailyRewards / StockLimit 残留）",
              "DailyRewards" not in params
              and "CreditShoppingClueStockLimit" not in params.get("CreditShoppingN2", {})
              and (params.get("CreditShoppingN2") or {}).get("CreditShoppingKeepShelfRecord") is False)
        check("DailyFull 选项写入",
              (params.get("ProtocolSpace") or {}).get("ProtocolSpaceMode") == prot.get("ProtocolSpaceMode"))

        # 6) 浮层离屏渲染可用
        r = run(exe, ["--dump-render", str(sandbox / "modal.png"), "executor", "--show-preset"])
        check("预设浮层渲染退出 0", r.returncode == 0 and (sandbox / "modal.png").stat().st_size > 100000,
              r.stderr.strip()[-160:])

    print("\n" + ("ALL PASS" if not fails else f"FAILED: {len(fails)}"))
    for f in fails:
        print("  - " + f)
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
