#!/usr/bin/env bash
set -euo pipefail

# 增量检测需要编译的包目录，输出 JSON 数组（如 ["antigravity-cn"]）
# 支持：
#   1. FORCE_REBUILD_ALL=true         -> 全量重建 pkgs/ 下所有包
#   2. MANUAL_PACKAGES="pkg1,pkg2"    -> 仅构建指定包目录
#   3. 默认增量模式                   -> 对比 pkgs/*/PKGBUILD 与线上 Release 的 .db.tar.gz 版本

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=../repo.conf
source "$ROOT_DIR/repo.conf"

PKGS_DIR="${PKGS_DIR:-$ROOT_DIR/pkgs}"
MANUAL_PACKAGES="${MANUAL_PACKAGES:-}"
FORCE_REBUILD_ALL="${FORCE_REBUILD_ALL:-false}"
REPO_OWNER_NAME="${REPO_OWNER_NAME:-${GITHUB_REPOSITORY:-}}"

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT

DB_FILE="$WORK_DIR/${REPO_NAME}.db.tar.gz"

download_existing_db() {
  if [[ -z "$REPO_OWNER_NAME" ]]; then
    echo "::notice::未提供 REPO_OWNER_NAME，跳过拉取线上数据库（按首次全量构建处理）" >&2
    return 0
  fi

  if command -v gh >/dev/null 2>&1 && [[ -n "${GH_TOKEN:-${GITHUB_TOKEN:-}}" ]]; then
    if gh release download "$RELEASE_TAG" \
      --repo "$REPO_OWNER_NAME" \
      --pattern "${REPO_NAME}.db.tar.gz" \
      --dir "$WORK_DIR" >/dev/null 2>&1; then
      echo "已通过 gh 拉取线上数据库 ${REPO_NAME}.db.tar.gz" >&2
      return 0
    fi
  fi

  local url="https://github.com/${REPO_OWNER_NAME}/releases/download/${RELEASE_TAG}/${REPO_NAME}.db.tar.gz"
  if curl -fsSL --retry 3 "$url" -o "$DB_FILE" 2>/dev/null; then
    echo "已通过 HTTPS 拉取线上数据库 ${REPO_NAME}.db.tar.gz" >&2
  else
    rm -f "$DB_FILE"
    echo "线上尚无 ${RELEASE_TAG}/${REPO_NAME}.db.tar.gz，按首次发布处理" >&2
  fi
}

if [[ "$FORCE_REBUILD_ALL" != "true" && -z "$MANUAL_PACKAGES" ]]; then
  download_existing_db
fi

RESULT_JSON="$(
  PKGS_DIR="$PKGS_DIR" \
  DB_FILE="$DB_FILE" \
  ARCH="$ARCH" \
  MANUAL_PACKAGES="$MANUAL_PACKAGES" \
  FORCE_REBUILD_ALL="$FORCE_REBUILD_ALL" \
  GITHUB_STEP_SUMMARY="${GITHUB_STEP_SUMMARY:-}" \
  python3 - <<'PY'
import json
import os
import re
import subprocess
import sys
import tarfile
from pathlib import Path

pkgs_dir = Path(os.environ["PKGS_DIR"])
db_file = Path(os.environ["DB_FILE"])
target_arch = os.environ["ARCH"]
manual_raw = os.environ.get("MANUAL_PACKAGES", "").strip()
force_all = os.environ.get("FORCE_REBUILD_ALL", "false").lower() == "true"
summary_path = os.environ.get("GITHUB_STEP_SUMMARY", "")

if not pkgs_dir.is_dir():
    print("[]")
    sys.exit(0)

all_dirs = sorted(
    p.name for p in pkgs_dir.iterdir()
    if p.is_dir() and not p.name.startswith(".") and (p / "PKGBUILD").is_file()
)

def parse_pkgbuild(pkg_dir: Path):
    script = r'''
set -e
source ./PKGBUILD >/dev/null 2>&1
if declare -p pkgname 2>/dev/null | grep -q 'declare -a'; then
  printf 'PKGNAMES=%s\n' "$(IFS=,; echo "${pkgname[*]}")"
else
  printf 'PKGNAMES=%s\n' "$pkgname"
fi
ver="${epoch:+${epoch}:}${pkgver}-${pkgrel}"
printf 'VERSION=%s\n' "$ver"
printf 'ARCH=%s\n' "$(IFS=,; echo "${arch[*]}")"
'''
    res = subprocess.run(
        ["bash", "-c", script],
        cwd=str(pkg_dir),
        capture_output=True,
        text=True,
        check=True,
    )
    info = {}
    for line in res.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            info[k] = v
    names = [x for x in info.get("PKGNAMES", "").split(",") if x]
    arches = [x for x in info.get("ARCH", "").split(",") if x]
    return names, info.get("VERSION", ""), arches

def read_db_versions(path: Path) -> dict[str, str]:
    versions: dict[str, str] = {}
    if not path.is_file():
        return versions
    with tarfile.open(path, "r:*") as tf:
        for member in tf.getmembers():
            if not member.isfile() or not member.name.endswith("/desc"):
                continue
            f = tf.extractfile(member)
            if f is None:
                continue
            content = f.read().decode("utf-8", errors="replace")
            name_m = re.search(r"%NAME%\n([^\n]+)", content)
            ver_m = re.search(r"%VERSION%\n([^\n]+)", content)
            if name_m and ver_m:
                versions[name_m.group(1).strip()] = ver_m.group(1).strip()
    return versions

selected: list[str] = []
rows: list[tuple[str, str, str]] = []

if force_all:
    selected = all_dirs
    for name in all_dirs:
        rows.append((name, "🔨 强制重建", "force_rebuild_all=true"))
    print(f"[force] 全量重建: {selected}", file=sys.stderr)
elif manual_raw:
    requested = [x.strip() for x in re.split(r"[,\s]+", manual_raw) if x.strip()]
    for name in requested:
        if name not in all_dirs:
            print(f"错误: 指定的包目录不存在或缺少 PKGBUILD: {pkgs_dir / name}", file=sys.stderr)
            sys.exit(1)
        if name not in selected:
            selected.append(name)
            rows.append((name, "🔨 指定构建", "manual / auto-update"))
    print(f"[manual] 指定构建: {selected}", file=sys.stderr)
else:
    db_versions = read_db_versions(db_file)
    for name in all_dirs:
        pkg_dir = pkgs_dir / name
        pkgnames, version, arches = parse_pkgbuild(pkg_dir)
        if target_arch not in arches and "any" not in arches:
            msg = f"不支持架构 {target_arch} (arch={arches})"
            print(f"[skip] {name}: {msg}", file=sys.stderr)
            rows.append((name, "⏭️ 跳过", msg))
            continue

        reasons = []
        for p in pkgnames:
            cur = db_versions.get(p)
            if cur is None:
                reasons.append(f"{p}: 新包 -> {version}")
            elif cur != version:
                reasons.append(f"{p}: {cur} -> {version}")

        if reasons:
            selected.append(name)
            detail = "; ".join(reasons)
            print(f"[build] {name} ({detail})", file=sys.stderr)
            rows.append((name, "🔨 待构建", detail))
        else:
            msg = f"线上已是 {version}"
            print(f"[skip]  {name} ({msg}；若需强制重编请递增 pkgrel 或手动触发)", file=sys.stderr)
            rows.append((name, "✅ 已最新", msg))

if summary_path and rows:
    with open(summary_path, "a", encoding="utf-8") as sf:
        sf.write("### 🔍 增量构建检测结果\n\n")
        sf.write("| 包目录 | 状态 | 说明 |\n| :--- | :--- | :--- |\n")
        for name, status, detail in rows:
            sf.write(f"| `{name}` | {status} | {detail} |\n")
        sf.write("\n")

print(json.dumps(selected, separators=(",", ":")))
PY
)"

HAS_PACKAGES="false"
if [[ "$RESULT_JSON" != "[]" ]]; then
  HAS_PACKAGES="true"
fi

echo "待构建包列表: $RESULT_JSON" >&2
echo "$RESULT_JSON"

if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
  {
    echo "packages=${RESULT_JSON}"
    echo "has_packages=${HAS_PACKAGES}"
  } >> "$GITHUB_OUTPUT"
fi
