"""自托管模拟器工厂沙箱测试（不触碰真实 build/state 与 build/emulators）。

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
STATE = SANDBOX / "state"
EMUS = SANDBOX / "emulators"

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

    # 1. Clean status --json
    rc, out, err = run(["--cli", "emulators", "status", "--json"])
    data = {}
    try:
        data = json.loads(out)
    except Exception:
        pass
    check("status --json 有效", rc == 0 and isinstance(data.get("runtime"), dict) and data.get("instances") == [],
          f"rc={rc}")

    # 2. Create emu-a (API 33 google_apis -> port 5554)
    rc, out, _ = run(["--cli", "emulators", "create", "emu-a", "--api", "33", "--tag", "google_apis"])
    check("create emu-a 分配 5554", rc == 0 and "port=5554" in out and "adb=emulator-5554" in out, out.strip())
    id_a = ""
    for tok in out.split():
        if tok.startswith("id="):
            id_a = tok.split("=", 1)[1]
    ini_file = EMUS / "avd" / f"{id_a}.ini"
    cfg_file = EMUS / "avd" / f"{id_a}.avd" / "config.ini"
    cfg_txt = cfg_file.read_text(encoding="utf-8") if cfg_file.exists() else ""
    check("AVD ini 与 config.ini 生成",
          ini_file.exists() and cfg_file.exists()
          and "hw.lcd.width=1280" in cfg_txt
          and "hw.lcd.height=720" in cfg_txt
          and r"image.sysdir.1=system-images\android-33\google_apis\x86_64" in cfg_txt)

    # 3. Create emu-b (API 30 default headless -> port 5556)
    rc, out, _ = run(["--cli", "emulators", "create", "emu-b", "--api", "30", "--tag", "default", "--headless"])
    check("create emu-b 分配 5556", rc == 0 and "port=5556" in out, out.strip())

    # 4. Delete emu-a and create emu-c -> reuses port 5554
    rc_del, out_del, _ = run(["--cli", "emulators", "delete", "emu-a"])
    rc_c, out_c, _ = run(["--cli", "emulators", "create", "emu-c"])
    check("delete 后新建复用 5554", rc_del == 0 and rc_c == 0 and "port=5554" in out_c, out_c.strip())
    id_c = ""
    for tok in out_c.split():
        if tok.startswith("id="):
            id_c = tok.split("=", 1)[1]

    # 5. Bind maa executor to emu-c -> get-connect maa
    STATE.mkdir(parents=True, exist_ok=True)
    (STATE / "executors.json").write_text(
        json.dumps({"executors": [{"id": "exec-maa1", "kind": "maa", "label": "MAA测试",
                                   "account_id": "", "core_id": "", "enabled": True, "created_at": 1}]}),
        encoding="utf-8"
    )
    rc_b, out_b, _ = run(["--cli", "emulators", "bind", "maa", "emu-c"])
    rc_g, out_g, _ = run(["--cli", "get-connect", "maa"])
    conn_json = {}
    for line in out_g.splitlines():
        if "\t" in line:
            try:
                conn_json = json.loads(line.split("\t", 1)[1])
            except Exception:
                pass
    expected_adb = str(EMUS / "sdk" / "platform-tools" / "adb.exe")
    check("bind maa -> get-connect 对齐",
          rc_b == 0 and rc_g == 0
          and conn_json.get("mode") == "adb"
          and conn_json.get("address") == "emulator-5554"
          and conn_json.get("adb_path") == expected_adb
          and conn_json.get("managed_emulator_id") == id_c,
          f"conn={conn_json}")

    # 6. Dump render emulators page (--dump-render <png> <page>)
    png_path = SANDBOX / "emulators_page.png"
    rc_r, _, err_r = run(["--dump-render", str(png_path), "emulators"], timeout=120)
    png_ok = png_path.exists() and png_path.stat().st_size > 1000 and png_path.read_bytes()[:4] == b"\x89PNG"
    check("--dump-render emulators 成功", rc_r == 0 and png_ok, f"rc={rc_r} size={png_path.stat().st_size if png_path.exists() else 0}")

    shutil.rmtree(SANDBOX, ignore_errors=True)
    failed = [name for name, ok in results if not ok]
    print(f"\n总结: {len(results) - len(failed)}/{len(results)} 通过")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
