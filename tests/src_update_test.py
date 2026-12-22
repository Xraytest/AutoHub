"""StarRailCopilot 核心更新离线回归（7z 解压、校验、登记、版本复用）。

用法: python -B tests/src_update_test.py --exe <path/to/AutoHub.exe>
需要本机有 7z.exe（用于生成最小 .7z 夹具）；只在临时沙箱运行，不接触真实核心与网络。
"""
import argparse
import hashlib
import http.server
import json
import shutil
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRATCH = ROOT.parents[2] / "scratch" / "_tmp" / "mh258"
results = []


def artifact(description):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--exe", type=Path, required=True, help="AutoHub.exe from an isolated build")
    exe = parser.parse_args().exe.resolve()
    if not exe.is_file() or exe.name.lower() != "autohub.exe":
        parser.error("--exe must point to an existing AutoHub.exe")
    return exe


def run(exe, args, timeout=90):
    r = subprocess.run([exe, *args], capture_output=True, timeout=timeout,
                       cwd=exe.parent, creationflags=subprocess.CREATE_NO_WINDOW)
    out = (r.stdout or b"").decode("utf-8", "replace")
    err = (r.stderr or b"").decode("utf-8", "replace")
    return r.returncode, out, err


def check(name, ok, extra=""):
    results.append((name, ok))
    print(f"  [{'OK' if ok else 'FAIL'}] {name}" + (f" — {extra}" if extra else ""))


def find_7z():
    candidates = [
        Path(r"C:\Program Files\7-Zip\7z.exe"),
        Path(r"C:\Program Files (x86)\7-Zip\7z.exe"),
    ]
    for p in candidates:
        if p.is_file():
            return p
    found = shutil.which("7z")
    return Path(found) if found else None


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def main() -> int:
    source = artifact(__doc__)
    sevenzip = find_7z()
    if not sevenzip:
        print("SKIP: 7z.exe not found; cannot build .7z fixture")
        return 0
    SCRATCH.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="autohub-", dir=SCRATCH) as tmp:
        sandbox = Path(tmp)
        exe = sandbox / "AutoHub.exe"
        shutil.copy2(source, exe)

        fixture = sandbox / "fixture"
        pkg = fixture / "StarRailCopilot_0.5.9_fullcn"
        (pkg / "module").mkdir(parents=True)
        (pkg / "toolkit").mkdir(parents=True)
        (pkg / "config").mkdir(parents=True)
        (pkg / "src.py").write_text("class StarRailCopilot: pass\n", encoding="utf-8")
        (pkg / "module" / "alas.py").write_text("class AzurLaneAutoScript: pass\n", encoding="utf-8")
        (pkg / "toolkit" / "python.exe").write_bytes(b"MZ fixture")
        (pkg / "config" / "template.json").write_text("{}", encoding="utf-8")
        archive = fixture / "StarRailCopilot_0.5.9_fullcn.7z"
        r = subprocess.run([str(sevenzip), "a", "-t7z", str(archive), str(pkg)],
                           capture_output=True, timeout=60)
        check("生成最小 SRC .7z 夹具", r.returncode == 0 and archive.is_file())
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()

        handler = lambda *a, **kw: QuietHandler(*a, directory=str(fixture), **kw)
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        port = server.server_address[1]
        url = f"http://127.0.0.1:{port}/{archive.name}"
        try:
            rc, out, err = run(exe, ["--cli", "core-pull", "src", url, "v2099.01.01", "0" * 64])
            check("SHA-256 不匹配时拒绝安装", rc == 1 and "PULL_FAILED" in out and "哈希校验失败" in out,
                  (out + err).strip()[:200])
            state = sandbox / "AutoHubData" / "state"
            cores = []
            if (state / "cores.json").is_file():
                cores = json.loads((state / "cores.json").read_text(encoding="utf-8")).get("cores", [])
            check("校验失败不登记核心", not any(c.get("kind") == "src" for c in cores))

            rc, out, err = run(exe, ["--cli", "core-pull", "src", url, "v2099.01.01", digest], timeout=120)
            check("本地 HTTP 拉取并解压 .7z 安装 SRC 核心",
                  rc == 0 and "PULLED" in out and "version=0.5.9" in out and "is_default=1" in out,
                  (out + err).strip()[:240])
            cores = json.loads((state / "cores.json").read_text(encoding="utf-8")).get("cores", [])
            src_cores = [c for c in cores if c.get("kind") == "src"]
            ok = len(src_cores) == 1 and src_cores[0].get("version") == "0.5.9" \
                and src_cores[0].get("release_tag") == "v2099.01.01" \
                and src_cores[0].get("is_default") is True
            check("cores.json 登记 SRC 版本/发行 tag/默认核心", ok, str(src_cores[:1]))
            if src_cores:
                dest = Path(src_cores[0]["path"])
                check("解压目录含核心文件与 .autohub-src-version",
                      (dest / "src.py").is_file() and (dest / "module" / "alas.py").is_file()
                      and (dest / "toolkit" / "python.exe").is_file()
                      and (dest / ".autohub-src-version").read_text(encoding="utf-8").strip() == "0.5.9",
                      str(dest))

            rc, out, err = run(exe, ["--cli", "core-pull", "src", url, "v2099.01.01", digest], timeout=120)
            check("同版本重复拉取复用已登记核心",
                  rc == 0 and "PULLED" in out and "unchanged=1" in out,
                  (out + err).strip()[:200])
            cores = json.loads((state / "cores.json").read_text(encoding="utf-8")).get("cores", [])
            src_cores = [c for c in cores if c.get("kind") == "src"]
            check("复用后 SRC 核心仍只有 1 份", len(src_cores) == 1, str(len(src_cores)))
        finally:
            server.shutdown()
            server.server_close()

    failed = [name for name, ok in results if not ok]
    print(f"\n总结: {len(results) - len(failed)}/{len(results)} 通过")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
