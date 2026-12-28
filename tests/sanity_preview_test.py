"""Exercise the read-only CLI and optionally render isolated native screenshots."""
import argparse
import copy
import json
import shutil
import subprocess
import tempfile
import time
from pathlib import Path


def run(exe, *args):
    return subprocess.run([str(exe), *map(str, args)], cwd=exe.parent, capture_output=True,
                          text=True, encoding="utf-8", errors="replace", timeout=30,
                          creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def contents(root):
    return {str(path.relative_to(root)): (path.read_bytes(), path.stat().st_mtime_ns)
            if path.is_file() else None for path in root.rglob("*")}


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--render-to", type=Path)
    args = parser.parse_args()
    if args.render_to:
        args.render_to.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="maahub-sanity-preview-") as temp:
        root = Path(temp)
        exe = root / "MaaHub.exe"
        shutil.copyfile(args.exe, exe)

        def preview(*selection, rc=0):
            before = contents(root)
            result = run(exe, "--cli", "sched-sanity-preview", *selection)
            assert contents(root) == before, "preview wrote to its executable or data directory"
            assert result.returncode == rc, (result.returncode, result.stdout, result.stderr)
            if rc == 0:
                payload = json.loads(result.stdout)
                assert payload["read_only"] is True
                return {row["id"]: row for row in payload["entries"]}

        assert preview() == {}
        preview("nonexistent", rc=1)
        preview("a", "b", rc=2)
        for prefix in [("--config", "absent.json"), ("--offscreen",), ("--config", "--cli"),
                       ("--import-core", "maa", "absent")]:
            before = contents(root)
            result = run(exe, *prefix, "--cli", "sched-sanity-preview")
            assert result.returncode == 2 and "without preceding options" in result.stderr, result
            assert contents(root) == before, "rejected preview fell through to normal startup"
        legacy_loose = root / "state"
        legacy_loose.mkdir()
        write(legacy_loose / "schedules.json", {"entries": []})
        assert preview() == {}  # no migration

        state = root / "MaaHubData" / "state"
        state.mkdir(parents=True)
        # The dev lineage reads MaaHubData even if AutoHubData is registered.
        modern = root / "AutoHubData" / "state"
        modern.mkdir(parents=True)
        settings = {"theme": "light", "ui": {"last_page": "schedules"}}
        write(modern / "executors.json", {"executors": []})
        write(modern / "schedules.json", {"entries": []})
        write(state / "settings.json", settings)
        executors = {"executors": [
            {"id": "ark", "kind": "maa", "label": "明日方舟 · 测试", "enabled": True},
            {"id": "end", "kind": "maaend", "label": "终末地 · 测试", "enabled": True,
             "connect": {"mode": "adb"}},
        ]}
        write(state / "executors.json", executors)
        base = {"smart_agent": True, "enabled": True, "close_game_after": True,
                "times": ["04:00"], "weekdays": list(range(7))}
        entries = [dict(base, id="ma", exec_id="ark", kind="maa"),
                   dict(base, id="me", exec_id="end", kind="maaend"),
                   dict(base, id="fixed", exec_id="ark", kind="maa", smart_agent=False),
                   dict(base, id="src", exec_id="star", kind="src"),
                   dict(base, id="missing", exec_id="gone", kind="maa"),
                   dict(base, id="disabled", exec_id="ark", kind="maa", enabled=False)]
        entries[0].update(sanity_preview={"stale": True}, smart_due=False)
        write(state / "schedules.json", {"entries": entries})
        lists = {"ark": ["Award", "Fight#second", "StartUp", "Fight#first", "Fight#unchecked", "Fight#second"],
                 "end": ["AndroidOpenGame", "DailyRewards", "ProtocolSpace#first", "AutoEssence#second", "CloseGame#last"],
                 "gone": ["Fight"]}
        checks = {"ark": ["Fight#first", "Fight#second", "StartUp", "Award", "Fight#not-in-queue"],
                  "end": lists["end"]}
        write(state / "task-lists.json", lists)
        write(state / "task-checks.json", checks)
        now = int(time.time())
        samples = {
            "ark": {"kind": "maa", "sanity_current": 209, "sanity_max": 210,
                    "sanity_source": "maa:SanityBeforeStage", "sanity_ts": now - 361},
            "end": {"kind": "maaend", "sanity_current": 359, "sanity_max": 360,
                    "sanity_source": "maaend:CommonSanityText", "sanity_cap_measured": True,
                    "sanity_ts": now - 361},
        }

        def put(samples):
            write(state / "smart-agent.json", {"executors": samples})

        put(samples)
        rows = preview()
        assert set(rows) == {"ma", "me", "missing", "disabled"}
        for key, projected in (("ma", 210), ("me", 360)):
            row = rows[key]
            assert row["legacy"]["due"] and row["legacy"]["trigger"] == "daily"
            assert row["proposed"]["due"] and row["proposed"]["reading"]["projected_current"] == projected
            assert row["blocked_by"] == "" and row["executor_busy"] is None
        assert rows["ma"]["legacy"]["queue"] == ["StartUp", "Fight#second", "Fight#first", "Award", "CloseDown"]
        assert rows["ma"]["proposed"]["queue"] == ["StartUp", "Fight#second", "Fight#first", "CloseDown"]
        assert rows["me"]["proposed"]["queue"] == ["AndroidOpenGame", "ProtocolSpace#first", "AutoEssence#second", "CloseGame#last"]
        assert rows["missing"]["blocked_by"] == "执行器不存在" and not rows["missing"]["proposed"]["due"]
        assert rows["disabled"]["blocked_by"] == "定时已停用"
        executors["executors"][0]["enabled"] = False
        write(state / "executors.json", executors)
        assert preview("ma")["ma"]["blocked_by"] == "执行器已停用"
        executors["executors"][0]["enabled"] = True
        write(state / "executors.json", executors)
        print("PASS: both games, legacy trigger, queue order and instance IDs, lifecycle and eligibility")

        for update, expected in [
            ({"sanity_source": "run-baseline", "sanity_current": 0}, "synthetic"),
            ({"sanity_source": "run-complete", "sanity_current": 0}, "synthetic"),
            ({"sanity_source": ""}, "unknown"),
            ({"kind": "maaend"}, "unknown"),
            ({"sanity_ts": now - 21601, "values_updated_at": now}, "stale"),
            ({"sanity_ts": now + 600}, "invalid"),
            ({"sanity_current": 209.5}, "invalid"),
            ({"sanity_max": 0}, "invalid"),
            ({"last_attempt_at": now - 1}, "cooldown"),
            ({"sanity_ts": now, "sanity_current": 0}, "below_cap"),
        ]:
            put(dict(samples, ark=dict(samples["ark"], **update)))
            proposed = preview("ma")["ma"]["proposed"]
            assert proposed["reading"]["status"] == expected, proposed
            assert not proposed["due"] and "estimated_full_at" not in proposed["reading"], proposed
        put(dict(samples, ark=dict(samples["ark"], sanity_ts=now)))
        reading = preview("ma")["ma"]["proposed"]["reading"]
        assert reading["status"] == "below_cap" and reading["estimated_full_at"] == now + 360
        put(dict(samples, end=dict(samples["end"], sanity_cap_measured=False)))
        proposed = preview("me")["me"]["proposed"]
        assert proposed["reading"]["status"] == "cap_unknown" and not proposed["due"]
        assert "estimated_full_at" not in proposed["reading"]
        put(samples)
        write(state / "task-checks.json", dict(checks, ark=["StartUp", "Award"]))
        proposed = preview("ma")["ma"]["proposed"]
        assert proposed["reading"]["status"] == "no_sanity_task" and proposed["queue"] == []
        write(state / "task-checks.json", dict(checks, ark=[]))
        assert preview("ma")["ma"]["legacy"]["queue"] == []
        write(state / "task-checks.json", {"end": checks["end"]})
        assert preview("ma")["ma"]["legacy"]["queue"] == lists["ark"] + ["CloseDown"]
        write(state / "task-lists.json", {"ark": lists["ark"], "gone": lists["gone"]})
        assert preview("me")["me"]["legacy"]["queue"] == checks["end"]
        write(state / "task-lists.json", lists)
        (state / "task-checks.json").write_text("{bad", encoding="utf-8")
        preview("ma", rc=2)
        write(state / "task-checks.json", checks)
        preview("fixed", rc=1)
        preview("src", rc=1)
        print("PASS: provenance, cooldown, stale/invalid readings, missing checks/queue, invalid JSON; no disk writes")

        if args.render_to:
            for key, size in (("ma", "1280x800"), ("me", "960x600")):
                render = copy.deepcopy(next(e for e in entries if e["id"] == key))
                render["enabled"] = False
                write(state / "schedules.json", {"entries": [render]})
                if key == "me":
                    put(dict(samples, end=dict(samples["end"], sanity_cap_measured=False)))
                output = (args.render_to / f"sanity-preview-{key}.png").resolve()
                result = run(exe, "--dump-render", output, "schedules", "--show-sched-detail", "--dump-size", size)
                assert result.returncode == 0 and output.is_file(), (result.stdout, result.stderr)
                assert output.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n"
                assert f"schedule detail opened exec={render['exec_id']}" in result.stderr
                print(f"PASS: {key} native offscreen schedule detail {size}")

        for command in [("--cli", "help", "--cli", "sched-sanity-preview"),
                        ("--config", "--cli", "sched-sanity-preview", "--cli", "help")]:
            result = run(exe, *command)
            assert result.returncode == 0 and "usage:" in result.stdout, result


if __name__ == "__main__":
    main()
