"""REQ-142 offline CLI regression. From the project directory, run:

    python -B tests/emulator_manager_test.py --exe <isolated-build>/AutoHub.exe

Only the executable is copied into a fresh per-run directory. No MuMu payload,
ADB, configuration or user state is copied. Do not add a real VM fixture here.
"""
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRATCH = ROOT.parents[2] / "scratch" / "_tmp" / "mh142" / "int2"
results = []


def artifact(description):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--exe", type=Path, required=True, help="AutoHub.exe from an isolated build")
    exe = parser.parse_args().exe.resolve()
    if not exe.is_file() or exe.name.lower() != "autohub.exe":
        parser.error("--exe must point to an existing AutoHub.exe")
    return exe


def isolated_directory():
    SCRATCH.mkdir(parents=True, exist_ok=True)
    return tempfile.TemporaryDirectory(prefix="autohub-", dir=SCRATCH)


def run(exe, args, timeout=30):
    r = subprocess.run([exe, *args], capture_output=True, timeout=timeout,
                       cwd=exe.parent, creationflags=subprocess.CREATE_NO_WINDOW)
    out = (r.stdout or b"").decode("utf-8", "replace")
    err = (r.stderr or b"").decode("utf-8", "replace")
    return r.returncode, out, err


def check(name, ok, extra=""):
    results.append((name, ok))
    print(f"  [{'OK' if ok else 'FAIL'}] {name}" + (f" — {extra}" if extra else ""))


def run_suite(sandbox, exe):
    state = sandbox / "AutoHubData" / "state"
    emus = sandbox / "AutoHubData" / "emulators"

    def cli(*args):
        return run(exe, ("--cli", "emulators", *args))

    def rejected(name, args, code, marker):
        rc, out, err = cli(*args)
        check(name, rc == code and marker in out + err, f"rc={rc}: {(out + err).strip()}")

    legacy = sandbox / "state"
    legacy.mkdir()
    state.mkdir(parents=True)
    sentinel = b"REQ-142 synthetic data"
    (legacy / "migration-fixture.txt").write_bytes(sentinel)
    (legacy / "conflict.txt").write_bytes(b"old")
    (state / "conflict.txt").write_bytes(b"new")
    rc, out, _ = cli("status", "--json")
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

    check("runtime 位于隔离 AutoHubData", data.get("runtime", {}).get("root") == str(emus))
    check("无模板时 template_ready 为 false", data.get("runtime", {}).get("template_ready") is False)
    migrated = state / "migration-fixture.txt"
    check("中断的迁移可继续：无冲突旧文件移动且内容完整",
          migrated.is_file() and migrated.read_bytes() == sentinel and
          not (legacy / migrated.name).exists())
    check("迁移保留冲突文件两份内容",
          (legacy / "conflict.txt").is_file() and (legacy / "conflict.txt").read_bytes() == b"old" and
          (state / "conflict.txt").is_file() and (state / "conflict.txt").read_bytes() == b"new")

    for sub in ("install-image", "install-runtime", "install-all", "clone", "base"):
        rejected(f"AVD 子命令 {sub} 已移除", (sub,), 2, "unknown emulators subcommand")
    rejected("deploy 拒绝多余参数", ("deploy", "unexpected"), 2, "emulators deploy")
    for args in (("create",), ("create", "arknights"), ("create", "not-a-game", "QA"),
                 ("create", "endfield", "QA", "unexpected"), ("create", "endfield", "   "),
                 ("create", "endfield", ""), ("create", "arknights", "--confirm")):
        rejected(f"拒绝非法创建调用 {args!r}", args, 2, "emulators create")
    check("参数检查不写入模拟器状态或内核",
          not (state / "emulators.json").exists() and not (emus / "mumu-core").exists())

    templates = emus / "mumu-core" / "templates"
    templates.mkdir(parents=True)
    for name, expected in (("data.vdi", False), ("ota.vdi", True)):
        (templates / name).write_bytes(sentinel)  # Presence only; never a runnable disk.
        rc, out, _ = cli("status", "--json")
        check(f"模板文件存在状态：{expected}", rc == 0 and
              json.loads(out).get("runtime", {}).get("template_ready") is expected)
    shutil.rmtree(templates)

    executors = state / "executors.json"
    executors.write_text(
        json.dumps({"executors": [{"id": "exec-maa1", "kind": "maa", "label": "MAA测试",
                                   "account_id": "", "core_id": "", "enabled": True, "created_at": 1}]}),
        encoding="utf-8"
    )
    rejected("绑定不存在的实例被拒绝", ("bind", "exec-maa1", "nope"), 1, "emulator not found")

    # 只有注册表和文本见证文件，无 .nemu / VDI，避免触达宿主 VMM。
    emulators = state / "emulators.json"
    emulators.write_text(json.dumps({"emulators": [{
        "id": "emu-test1", "index": 3, "name": "MAA_1", "game": "arknights",
        "port": 16487, "width": 1080, "height": 1920, "created_at": 1,
        "vm_uuid": "32cf5453-8918-4dd2-8a61-0a1c6de0cf76"}]}), encoding="utf-8")
    rc_l, out_l, _ = cli("list")
    check("实例列表读取状态文件",
          rc_l == 0 and "emu-test1" in out_l and "127.0.0.1:16487" in out_l, out_l.strip())

    # GPU 指定：auto 始终可用；设备名/核显别名依赖本机 Vulkan 枚举。
    rc_g, out_g, err_g = cli("gpus", "--json")
    gpu_list = []
    try:
        parsed_g = json.loads(out_g)
        if isinstance(parsed_g, list):
            gpu_list = parsed_g
    except Exception:
        pass
    check("gpus --json 返回数组", isinstance(gpu_list, list) and rc_g == (0 if gpu_list else 1),
          f"rc={rc_g} {(out_g + err_g).strip()[:120]}")
    rc_a, out_a, err_a = cli("gpu", "emu-test1", "auto")
    data_a = json.loads(emulators.read_bytes())
    check("gpu auto 写回空值", rc_a == 0 and "GPU_SET" in out_a and
          data_a["emulators"][0].get("gpu", "") == "",
          (out_a + err_a).strip())
    rejected("拒绝缺少参数的 gpu", ("gpu", "emu-test1"), 2, "emulators gpu")
    rejected("拒绝空 GPU 名", ("gpu", "emu-test1", "  "), 2, "emulators gpu")
    if gpu_list:
        first_name = gpu_list[0].get("name", "")
        rc_s, out_s, err_s = cli("gpu", "emu-test1", first_name)
        data_s = json.loads(emulators.read_bytes())
        check("gpu <设备名> 原子落盘",
              rc_s == 0 and "GPU_SET" in out_s and data_s["emulators"][0].get("gpu") == first_name,
              f"rc={rc_s} {(out_s + err_s).strip()}")
        integrated = next((g for g in gpu_list if g.get("type") == 1), None)
        if integrated:
            rc_i, out_i, _ = cli("gpu", "emu-test1", "integrated")
            data_i = json.loads(emulators.read_bytes())
            check("gpu integrated 解析为核显设备名",
                  rc_i == 0 and data_i["emulators"][0].get("gpu") == integrated.get("name"),
                  f"rc={rc_i} {out_i.strip()}")
            rc_z, out_z, _ = cli("gpu", "emu-test1", "核显")
            check("gpu 核显别名可用", rc_z == 0 and "GPU_SET" in out_z, (out_z + err_s).strip())
        before_gpu = emulators.read_bytes()
        rejected("未知 GPU 被拒绝且不改写登记", ("gpu", "emu-test1", "__no_such_gpu__"), 1,
                 "GPU_FAILED")
        check("未知 GPU 拒绝后登记不变", emulators.read_bytes() == before_gpu)
    else:
        rejected("无可选 GPU 时指定设备名失败", ("gpu", "emu-test1", "integrated"), 1, "GPU_FAILED")
    intel_gpu = next((g for g in gpu_list if g.get("vendor_id") == 0x8086 or
                      "intel" in g.get("name", "").lower()), None)
    if intel_gpu:
        original_gpu_bytes = emulators.read_bytes()
        zmd_rows = json.loads(original_gpu_bytes)["emulators"]
        zmd_rows.append(dict(zmd_rows[0], id="emu-zmd", index=5, port=16489,
                             name="ZMD_TEST", game="endfield", gpu="",
                             vm_uuid="32cf5453-8918-4dd2-8a61-0a1c6de0cf77"))
        emulators.write_text(json.dumps({"emulators": zmd_rows}, ensure_ascii=False), encoding="utf-8")
        before_zmd = emulators.read_bytes()
        rejected("终末地实例禁用 Intel 显卡选项", ("gpu", "emu-zmd", intel_gpu["name"]), 1,
                 "终末地实例不支持 Intel")
        check("终末地 Intel 选项拒绝后登记不变", emulators.read_bytes() == before_zmd)
        if intel_gpu.get("type") == 1:
            rejected("终末地实例禁用 integrated(Intel) 别名", ("gpu", "emu-zmd", "integrated"), 1,
                     "终末地实例不支持 Intel")
        rc_za, out_za, err_za = cli("gpu", "emu-zmd", "auto")
        check("终末地实例 GPU auto 可用", rc_za == 0 and "GPU_SET" in out_za,
              (out_za + err_za).strip())
        emulators.write_bytes(original_gpu_bytes)
    # 随执行器启停：参数校验与持久化
    rejected("follow 拒绝非法开关", ("follow", "emu-test1", "maybe"), 2, "emulators follow")
    rc_fo, out_fo, err_fo = cli("follow", "emu-test1", "on")
    row_fo = json.loads(emulators.read_bytes())["emulators"][0]
    check("follow on 落盘", rc_fo == 0 and "FOLLOW_SET" in out_fo and
          row_fo.get("follow_executor") is True, (out_fo + err_fo).strip())
    rc_ff, out_ff, _ = cli("follow", "emu-test1", "off")
    row_ff = json.loads(emulators.read_bytes())["emulators"][0]
    check("follow off 清除标记", rc_ff == 0 and "FOLLOW_SET" in out_ff and
          row_ff.get("follow_executor", False) is False, (out_ff).strip())
    # 基础镜像冻结/隐藏/解绑/禁止调用回归
    rc_f, out_f, err_f = cli("freeze", "emu-test1")
    row_f = json.loads(emulators.read_bytes())["emulators"][0]
    check("freeze 设置 is_base/frozen", rc_f == 0 and "FROZEN" in out_f and
          row_f.get("is_base") is True and row_f.get("frozen") is True,
          (out_f + err_f).strip())
    rc_l, out_l, _ = cli("list")
    check("默认模拟器列表隐藏冻结基础镜像", "emu-test1" not in out_l and "instances=0" in out_l,
          out_l.strip()[:120])
    rc_la, out_la, _ = cli("list", "--all")
    check("--all 显示冻结基础镜像与 frozen=1", "emu-test1" in out_la and "frozen=1" in out_la,
          out_la.strip()[:160])
    rejected("冻结基础镜像不可启动", ("start", "emu-test1"), 1, "基础镜像已冻结")
    rejected("冻结基础镜像不可修改 GPU", ("gpu", "emu-test1", "auto"), 1, "基础镜像已冻结")
    rejected("冻结基础镜像不可绑定执行器", ("bind", "exec-maa1", "emu-test1"), 1, "冻结")
    rejected("冻结基础镜像不可设置随执行器启停", ("follow", "emu-test1", "on"), 1, "基础镜像已冻结")
    rc_u, out_u, err_u = cli("unfreeze", "emu-test1")
    row_u = json.loads(emulators.read_bytes())["emulators"][0]
    check("unfreeze 清除基础镜像标记", rc_u == 0 and "UNFROZEN" in out_u and
          not row_u.get("is_base", False) and not row_u.get("frozen", False),
          (out_u + err_u).strip())
    before_mig = emulators.read_bytes()
    rejected("migrate 缺少参数", ("migrate",), 2, "emulators migrate")
    rejected("无 VM 文件的旧实例迁移被安全拒绝", ("migrate", "emu-test1"), 1, "MIGRATE_FAILED")
    check("迁移失败不改写登记", emulators.read_bytes() == before_mig)
    rc_auto, _, _ = cli("gpu", "emu-test1", "auto")
    check("GPU 恢复 auto 不影响后续删除测试", rc_auto == 0)

    vm = emus / "mumu-core" / "vms" / "AutoHub-MuMu-3"
    vm.mkdir(parents=True)
    witness = vm / "do-not-delete.txt"
    witness.write_bytes(sentinel)
    # 性能分配：落盘 JSON 并同步 .nemu 的 CPU/RAM；非法值不改写登记或配置。
    nemu = vm / "AutoHub-MuMu-3.nemu"
    nemu.write_text('<Hardware><CPU count="4"/><Memory RAMSize="5120"/></Hardware>', encoding="utf-8")
    rc_p, out_p, err_p = cli("perf", "emu-test1", "8", "8192")
    data_p = json.loads(emulators.read_bytes())["emulators"][0]
    nemu_p = nemu.read_text(encoding="utf-8")
    check("perf 原子落盘并同步 .nemu",
          rc_p == 0 and "PERF_SET" in out_p and data_p.get("cpu_cores") == 8 and
          data_p.get("ram_mb") == 8192 and '<CPU count="8"' in nemu_p and 'RAMSize="8192"' in nemu_p,
          f"rc={rc_p} {(out_p + err_p).strip()}")
    before_perf = (emulators.read_bytes(), nemu.read_bytes())
    rejected("拒绝越界 CPU 核数", ("perf", "emu-test1", "0", "8192"), 1, "PERF_FAILED")
    rejected("拒绝越界内存", ("perf", "emu-test1", "4", "100"), 1, "PERF_FAILED")
    rejected("拒绝非数字性能参数", ("perf", "emu-test1", "cpu", "8192"), 2, "emulators perf")
    check("性能拒绝后登记与 .nemu 均保留",
          (emulators.read_bytes(), nemu.read_bytes()) == before_perf)
    fixture = json.loads(executors.read_bytes())
    fixture["executors"][0]["emulator_id"] = "emu-test1"
    executors.write_text(json.dumps(fixture), encoding="utf-8")

    def reject_delete(name, args, code, marker):
        before = (emulators.read_bytes(), executors.read_bytes())
        rejected(name, args, code, marker)
        check(f"{name}：登记、绑定、目录见证文件均保留",
              emulators.is_file() and executors.is_file() and
              (emulators.read_bytes(), executors.read_bytes()) == before and
              witness.is_file() and witness.read_bytes() == sentinel)

    for args in (("delete", "emu-test1"), ("delete", "emu-test1", "--confirm=no"),
                 ("delete", "emu-test1", "--confirm", "unexpected")):
        reject_delete(f"拒绝未精确确认的删除 {args!r}", args, 2, "--confirm")
    reject_delete("已确认仍不可删除已绑定实例", ("delete", "emu-test1", "--confirm"), 1, "已绑定")
    reject_delete("拒绝删除不存在的 id", ("delete", "emu-unknown", "--confirm"), 1, "DELETE_FAILED")
    del fixture["executors"][0]["emulator_id"]
    executors.write_text(json.dumps(fixture), encoding="utf-8")
    reject_delete("未绑定但文件不完整也不可删除", ("delete", "emu-test1", "--confirm"), 1, "VM 目录缺失或不安全")

    legacy_rows = json.loads(emulators.read_bytes())
    del legacy_rows["emulators"][0]["vm_uuid"]
    emulators.write_text(json.dumps(legacy_rows), encoding="utf-8")
    reject_delete("旧登记缺少 UUID 不可删除", ("delete", "emu-test1", "--confirm"), 1, "旧登记未绑定 VM UUID")

    # Duplicate validation precedes provisioning; no vendor installation or VM is needed.
    names = ("测试机甲 中文 空格", "测试机乙 中文 空格")
    rows = json.loads(emulators.read_bytes())["emulators"]
    rows[0]["name"] = names[0]
    rows.append(dict(rows[0], id="emu-test2", index=4, port=16488, name=names[1]))
    emulators.write_text(json.dumps({"emulators": rows}, ensure_ascii=False), encoding="utf-8")
    before = emulators.read_bytes()
    for name in names:
        rejected(f"中文名称精确匹配 {name}", ("create", "endfield", name), 1,
                 f"实例名称重复: {name}")
    check("中文重复检查不改写登记", emulators.read_bytes() == before)

    # An old image containing the original instance is a parent only, not a clone source.
    rejected("拒绝非法基础镜像构建调用", ("build-base", "unknown"), 2, "emulators build-base")
    original = json.loads(emulators.read_bytes())["emulators"]
    contaminated = dict(original[0], index=0, port=16484, game="arknights", is_base=True, frozen=True)
    child = dict(contaminated, id="existing-child", index=9, port=16493, name="existing-child",
                 vm_uuid="32cf5453-8918-4dd2-8a61-0a1c6de0cf79", is_base=False, frozen=False,
                 base_image_id=contaminated["id"])
    emulators.write_text(json.dumps({"emulators": [contaminated, child]}), encoding="utf-8")
    before = emulators.read_bytes()
    rejected("旧方舟基础镜像不可用于新克隆", ("create", "arknights", "new-clone"), 1, "无账号")
    rejected("仍有子实例的旧父盘不可解冻", ("unfreeze", contaminated["id"]), 1, "副本")
    rejected("仍有子实例的旧父盘不可删除", ("delete", contaminated["id"], "--confirm"), 1, "冻结")
    check("旧父盘和子实例引用未变", emulators.read_bytes() == before and witness.read_bytes() == sentinel)
    emulators.write_text(json.dumps({"emulators": original}), encoding="utf-8")

    # The intentionally missing DLL causes the probe to echo the full CLI path.
    missing_core = sandbox / "不存在的 核心目录"
    rc_c, _, err_c = run(exe, ["--core-version", "maa", str(missing_core)])
    check("中文核心路径完整传入", rc_c == 1 and str(missing_core / "MaaCore.dll") in err_c, err_c.strip())

    png_path = sandbox / "emulators_page.png"
    rc_r, _, err_r = run(exe, ["--dump-render", str(png_path), "emulators"], timeout=120)
    png_ok = png_path.exists() and png_path.stat().st_size > 1000 and png_path.read_bytes()[:4] == b"\x89PNG"
    check("--dump-render emulators 成功", rc_r == 0 and png_ok,
          f"rc={rc_r} size={png_path.stat().st_size if png_path.exists() else 0} {err_r.strip()}")


def main() -> int:
    source = artifact(__doc__)
    with isolated_directory() as tmp:
        sandbox = Path(tmp)
        exe = sandbox / "AutoHub.exe"
        shutil.copy2(source, exe)
        run_suite(sandbox, exe)
    failed = [name for name, ok in results if not ok]
    print(f"\n总结: {len(results) - len(failed)}/{len(results)} 通过")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
