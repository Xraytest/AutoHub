#!/usr/bin/env python3
"""AutoHub/MaaHub release helper with version-number guard.

Enforces docs/maa/auto-hub-cpp/README.md 版本号规则 (REQ-271 / DEC-301):
  - new tags after v1.2.4 must end with a 3-digit segment: vX.Y.ZZZ
  - pre-release base version also 3 digits: vX.Y.ZZZ-beta.N
  - release notes must be 1-3 short lines
  - asset sha256 is verified after upload

Usage:
  python tools/release.py v1.4.001 --notes-file notes.md
  python tools/release.py v1.4.001 --notes-file notes.md --dry-run
"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_REPO = "Xraytest/AutoHub"
NEW_TAG_RE = re.compile(r"^v(\d+)\.(\d+)\.(\d{3})(?:-(beta|dev|nightly)\.(\d+))?$")
LEGACY_MAX = (1, 2, 4)


def run(cmd, check=True, capture=True):
    p = subprocess.run(cmd, cwd=str(REPO_ROOT), text=True,
                       capture_output=capture, encoding="utf-8", errors="replace")
    if check and p.returncode != 0:
        raise SystemExit("command failed: %s\n%s%s" % (" ".join(cmd), p.stdout or "", p.stderr or ""))
    return p


def gh_api_json(path):
    p = run(["gh", "api", path], check=False)
    if p.returncode != 0:
        return None
    try:
        return json.loads(p.stdout)
    except Exception:
        return None


def validate_tag(tag, allow_legacy=False):
    """Return (ok, message)."""
    m = NEW_TAG_RE.match(tag)
    if not m:
        return False, ("版本号格式不合规：%s。自 v1.2.4 之后必须为 vX.Y.ZZZ（末段三位，如 v1.4.000、v1.4.001；"
                       "预发布形如 v1.4.001-beta.1）。规则见 docs/maa/auto-hub-cpp/README.md「版本号规则」。" % tag)
    ver = (int(m.group(1)), int(m.group(2)), int(m.group(3)))
    if ver <= LEGACY_MAX and not allow_legacy:
        return False, "版本号 %s 不高于历史版本 v1.2.4；请递增。" % tag
    return True, ""


def read_notes(path):
    text = Path(path).read_text(encoding="utf-8")
    lines = [ln.strip() for ln in text.splitlines() if ln.strip()]
    if not lines:
        raise SystemExit("发行说明为空：%s" % path)
    if len(lines) > 3:
        raise SystemExit("发行说明最多三条（当前 %d 条）：%s" % (len(lines), path))
    for ln in lines:
        if len(ln) > 160:
            raise SystemExit("发行说明每条应简短（<=160 字）：%s" % ln[:60])
    return lines, text


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description="AutoHub release helper (version guard + publish + verify)")
    ap.add_argument("tag", help="release tag, e.g. v1.4.001")
    ap.add_argument("--notes-file", required=True, help="release notes file (1-3 lines)")
    ap.add_argument("--asset", default=str(REPO_ROOT / "build" / "AutoHub.exe"))
    ap.add_argument("--repo", default=DEFAULT_REPO)
    ap.add_argument("--title", default="")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    ok, msg = validate_tag(args.tag)
    if not ok:
        raise SystemExit("[VERSION REJECTED] " + msg)

    notes_lines, notes_text = read_notes(args.notes_file)
    asset = Path(args.asset)
    if not asset.is_file():
        raise SystemExit("资产不存在：%s" % asset)
    digest = sha256_file(asset)

    head = run(["git", "rev-parse", "HEAD"]).stdout.strip()
    remote_main = gh_api_json("repos/%s/git/ref/heads/main" % args.repo)
    remote_sha = (remote_main or {}).get("object", {}).get("sha", "")
    if not remote_sha:
        raise SystemExit("无法读取远端 main（gh api 失败）：%s" % args.repo)
    if remote_sha != head:
        raise SystemExit("本地 HEAD %s 与远端 main %s 不一致，请先提交并推送。" % (head[:8], remote_sha[:8]))
    existing = gh_api_json("repos/%s/git/matching-refs/tags/%s" % (args.repo, args.tag))
    if existing:
        raise SystemExit("标签已存在：%s（如需重发请先删除旧 Release/标签或换新版本号）" % args.tag)

    title = args.title or ("AutoHub " + args.tag)
    print("tag=%s title=%s" % (args.tag, title))
    print("commit=%s asset=%s (%d bytes) sha256=%s" % (head, asset, asset.stat().st_size, digest))
    print("notes=%d 条" % len(notes_lines))
    for ln in notes_lines:
        print("  " + ln)
    if args.dry_run:
        print("DRY-RUN OK")
        return 0

    run(["gh", "release", "create", args.tag, str(asset), "--repo", args.repo,
         "--title", title, "--notes-file", args.notes_file], capture=False)

    latest = gh_api_json("repos/%s/releases/latest" % args.repo) or {}
    if latest.get("tag_name") != args.tag:
        raise SystemExit("发布后校验失败：latest=%s，期望 %s" % (latest.get("tag_name"), args.tag))
    with tempfile.TemporaryDirectory() as td:
        run(["gh", "release", "download", args.tag, "--repo", args.repo,
             "--pattern", asset.name, "--dir", td, "--clobber"])
        got = sha256_file(Path(td) / asset.name)
    if got != digest:
        raise SystemExit("资产校验失败：远端 %s，本地 %s" % (got, digest))
    print("RELEASE OK %s latest asset sha256=%s" % (args.tag, got))
    return 0


if __name__ == "__main__":
    sys.exit(main())
