"""用法: python tests/schedule_bind_test.py --exe <path/to/AutoHub.exe>.

验证定时与执行器的绑定机制：失效 exec_id 按 label / source 安装标签 / 同类唯一 重绑，
调度任务序列在 task-lists 缺失时回退 task-checks。仅在临时目录的可执行文件副本上运行。
"""
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def run(exe: Path, args):
    r = subprocess.run([str(exe)] + args, capture_output=True, text=True, encoding="utf-8",
                       errors="replace", timeout=120, cwd=exe.parent,
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    return r.returncode, r.stdout, r.stderr


def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    source = parser.parse_args().exe.resolve()
    if not source.is_file():
        parser.error(f"not a file: {source}")

    fails = []

    def check(name, ok, extra=""):
        print(f"  [{'OK' if ok else 'FAIL'}] {name}" + (f" — {extra}" if extra else ""))
        if not ok:
            fails.append(name)

    print("=== 定时-执行器绑定测试 ===")
    with tempfile.TemporaryDirectory(prefix="autohub-schedbind-") as temp:
        sandbox = Path(temp)
        exe = sandbox / "AutoHub.exe"
        shutil.copyfile(source, exe)
        state = sandbox / "AutoHubData" / "state"
        state.mkdir(parents=True)
        executors = {"executors": [
            {"id": "exec-m1", "kind": "maa", "label": "MAA 默认实例", "account_id": "",
             "core_id": "core-m", "enabled": True, "created_at": 1},
            {"id": "exec-m2", "kind": "maa", "label": "MAA Default @MaaAssistantArknights_1",
             "account_id": "", "core_id": "core-m", "enabled": True, "created_at": 2},
            {"id": "exec-e1", "kind": "maaend", "label": "MaaEnd 默认实例", "account_id": "",
             "core_id": "core-e", "enabled": True, "created_at": 3},
        ]}
        (state / "executors.json").write_text(json.dumps(executors, ensure_ascii=False), encoding="utf-8")

        def sched(sid, exec_id, kind, label, src):
            return {"id": sid, "exec_id": exec_id, "kind": kind, "label": label, "source": src,
                    "enabled": True, "times": ["04:00"], "weekdays": [0, 1, 2, 3, 4, 5, 6],
                    "force_start": False, "close_game_after": False, "config": "Default"}

        entries = [
            sched("s1", "exec-old-1", "maa", "MAA 默认实例", "nope:Timer.Timer9"),          # label
            sched("s2", "exec-old-2", "maa", "MAA Default @MaaAssistantArknights_1_old",
                  "MaaAssistantArknights_1:Timer.Timer2"),                                    # source tag
            sched("s3", "exec-old-3", "maaend", "末地旧实例", "x:Timer.Timer1"),             # single kind
            sched("s4", "exec-old-4", "maa", "未知执行器", "unknown:Timer.Timer4"),          # ambiguous
            sched("s5", "exec-m2", "maa", "MAA Default @MaaAssistantArknights_1", "t:Timer.T1"),  # bound
        ]
        (state / "schedules.json").write_text(
            json.dumps({"version": 1, "entries": entries}, ensure_ascii=False), encoding="utf-8")
        (state / "task-checks.json").write_text(json.dumps(
            {"exec-m1": ["StartUp", "Fight", "Recruit", "Infrast", "Mall", "Award", "CloseDown"]},
            ensure_ascii=False), encoding="utf-8")
        (state / "task-lists.json").write_text(json.dumps(
            {"exec-m2": ["Award", "Fight"]}, ensure_ascii=False), encoding="utf-8")

        rc, out, err = run(exe, ["--cli", "sched-list"])
        check("sched-list 正常退出", rc == 0, f"rc={rc} {err.strip()[:120]}")

        after = {e["id"]: e for e in json.loads(
            (state / "schedules.json").read_text(encoding="utf-8"))["entries"]}
        check("同 kind+label 重绑", after["s1"]["exec_id"] == "exec-m1", after["s1"]["exec_id"])
        check("label 同步为新执行器名", after["s1"]["label"] == "MAA 默认实例", after["s1"]["label"])
        check("source 安装标签重绑", after["s2"]["exec_id"] == "exec-m2", after["s2"]["exec_id"])
        check("同类唯一执行器重绑", after["s3"]["exec_id"] == "exec-e1", after["s3"]["exec_id"])
        check("kind 同步", after["s3"]["kind"] == "maaend" and after["s3"]["label"] == "MaaEnd 默认实例")
        check("同类多候选不瞎绑", after["s4"]["exec_id"] == "exec-old-4", after["s4"]["exec_id"])
        check("已绑定不迁移", after["s5"]["exec_id"] == "exec-m2", after["s5"]["exec_id"])

        rc, out, err = run(exe, ["--cli", "sched-tasks", "exec-m1"])
        lines = [l.strip() for l in out.splitlines() if l.startswith("  ")]
        expect = ["StartUp", "Recruit", "Infrast", "Fight", "Mall", "Award", "CloseDown"]
        check("task-lists 缺失回退 task-checks（规范序）", lines == expect, ",".join(lines))

        rc, out, err = run(exe, ["--cli", "sched-tasks", "exec-m2"])
        lines = [l.strip() for l in out.splitlines() if l.startswith("  ")]
        check("task-lists 优先", lines == ["Award", "Fight"], ",".join(lines))

        rc, out, err = run(exe, ["--cli", "sched-tasks", "exec-e1"])
        check("无任务列表返回空", "tasks=0" in out, out.strip().splitlines()[-1] if out.strip() else err.strip())

        # 勾选是权威：队列只提供顺序，未勾选项不进入定时序列。
        executors["executors"].append(
            {"id": "exec-m3", "kind": "maa", "label": "MAA 混合队列", "account_id": "",
             "core_id": "core-m", "enabled": True, "created_at": 4})
        executors["executors"].append(
            {"id": "exec-m4", "kind": "maa", "label": "MAA 全不勾选", "account_id": "",
             "core_id": "core-m", "enabled": True, "created_at": 5})
        (state / "executors.json").write_text(json.dumps(executors, ensure_ascii=False), encoding="utf-8")
        checks = json.loads((state / "task-checks.json").read_text(encoding="utf-8"))
        checks["exec-m3"] = ["StartUp", "Fight", "Recruit", "Infrast", "Mall", "Award"]
        checks["exec-m4"] = []
        checks["exec-e1"] = [
            "AutoEcoFarm", "AutoSell", "AutoStockpile", "CloseGamePC", "CreditShoppingN2",
            "DailyRewards", "DeliveryJobs", "DijiangRewards", "EnvironmentMonitoring",
            "GiftOperator", "ProtocolSpace", "ResourceRecycleStation", "SeizeDeliveryJobs",
            "SellProduct", "VisitFriends",
        ]
        (state / "task-checks.json").write_text(json.dumps(checks, ensure_ascii=False), encoding="utf-8")
        lists = json.loads((state / "task-lists.json").read_text(encoding="utf-8"))
        lists["exec-m3"] = ["StartUp", "Fight", "Recruit", "Infrast", "Mall", "Award", "CloseDown"]
        lists["exec-e1"] = [
            "SellProduct", "SeizeDeliveryJobs", "DeliveryJobs", "AutoStockpile", "AutoSell",
            "EnvironmentMonitoring", "ResourceRecycleStation", "AutoEcoFarm", "ProtocolSpace",
            "DijiangRewards", "VisitFriends", "GiftOperator", "DailyRewards",
            "TrialOfSwordmancy", "CreditShoppingN2", "CloseGamePC",
        ]
        (state / "task-lists.json").write_text(json.dumps(lists, ensure_ascii=False), encoding="utf-8")

        rc, out, err = run(exe, ["--cli", "sched-tasks", "exec-m3"])
        lines = [l.strip() for l in out.splitlines() if l.startswith("  ")]
        expect = ["StartUp", "Recruit", "Infrast", "Fight", "Mall", "Award"]
        check("队列+勾选：未勾选的 CloseDown 不入列且按规范序",
              rc == 0 and lines == expect, ",".join(lines))

        rc, out, err = run(exe, ["--cli", "sched-tasks", "exec-e1"])
        lines = [l.strip() for l in out.splitlines() if l.startswith("  ")]
        expect = ["SellProduct", "SeizeDeliveryJobs", "DeliveryJobs", "AutoStockpile", "AutoSell",
                  "EnvironmentMonitoring", "ResourceRecycleStation", "AutoEcoFarm", "ProtocolSpace",
                  "DijiangRewards", "VisitFriends", "GiftOperator", "DailyRewards",
                  "CreditShoppingN2", "CloseGamePC"]
        check("MaaEnd 定时序列按勾选过滤（未勾选的 TrialOfSwordmancy 不入列）",
              rc == 0 and lines == expect, ",".join(lines))
        check("队列+勾选：CloseGamePC 保持末位", lines and lines[-1] == "CloseGamePC",
              lines[-1] if lines else "")

        rc, out, err = run(exe, ["--cli", "sched-tasks", "exec-m4"])
        check("勾选为空时定时序列为空", "tasks=0" in out,
              out.strip().splitlines()[-1] if out.strip() else err.strip())

    print("\n" + ("ALL PASS" if not fails else f"FAILED: {len(fails)}"))
    return 0 if not fails else 1


if __name__ == "__main__":
    raise SystemExit(main())
