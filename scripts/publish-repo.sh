#!/usr/bin/env bash
set -euo pipefail

# 增量更新 Arch 软件源索引并发布到 GitHub Release
# 用法: scripts/publish-repo.sh <artifacts_dir>
# 环境变量:
#   PRUNE_REMOVED=true  可选，清理线上存在但 pkgs/ 中已删除的孤儿包
#   GPG_PRIVATE_KEY     可选，提供后自动对包与索引进行 GPG 签名

if [[ $# -lt 1 ]]; then
  echo "用法: $0 <artifacts_dir>" >&2
  exit 1
fi

ARTIFACTS_DIR="$(mkdir -p "$1" && cd "$1" && pwd)"
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PKGS_DIR="${PKGS_DIR:-$ROOT_DIR/pkgs}"
PRUNE_REMOVED="${PRUNE_REMOVED:-false}"

# shellcheck source=../repo.conf
source "$ROOT_DIR/repo.conf"

REPO_OWNER_NAME="${REPO_OWNER_NAME:-${GITHUB_REPOSITORY:?必须提供 GITHUB_REPOSITORY}}"

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT

# 收集本次新编译出的所有 .pkg.tar.zst
mapfile -t NEW_PKGS < <(find "$ARTIFACTS_DIR" -type f -name '*.pkg.tar.zst' | sort)
if [[ "${#NEW_PKGS[@]}" -eq 0 && "$PRUNE_REMOVED" != "true" ]]; then
  echo "没有需要发布的新包，退出。"
  exit 0
fi

for pkg in "${NEW_PKGS[@]}"; do
  cp -v "$pkg" "$WORK_DIR/"
done

# 1. 确保目标 Release 存在
if ! gh release view "$RELEASE_TAG" --repo "$REPO_OWNER_NAME" >/dev/null 2>&1; then
  echo "创建软件源 Release: $RELEASE_TAG"
  gh release create "$RELEASE_TAG" \
    --repo "$REPO_OWNER_NAME" \
    --title "Arch Linux Repository (${REPO_NAME} - ${ARCH})" \
    --notes "自动化维护的 Arch Linux 个人软件源。请参考仓库 README 配置 \`/etc/pacman.conf\`。"
fi

# 2. 下载线上现有的 .db.tar.gz 与 .files.tar.gz（增量更新，不下载历史安装包）
for ext in db.tar.gz files.tar.gz; do
  if gh release download "$RELEASE_TAG" \
    --repo "$REPO_OWNER_NAME" \
    --pattern "${REPO_NAME}.${ext}" \
    --dir "$WORK_DIR" >/dev/null 2>&1; then
    echo "已拉取线上索引: ${REPO_NAME}.${ext}"
  else
    echo "线上尚无 ${REPO_NAME}.${ext}，将自动初始化"
  fi
done

# 3. 可选：GPG 签名配置
GPG_ENABLED="false"
GPG_KEY_ID=""
if [[ -n "${GPG_PRIVATE_KEY:-}" ]]; then
  echo "检测到 GPG_PRIVATE_KEY，启用软件包与数据库签名"
  export GNUPGHOME="$WORK_DIR/gnupg"
  mkdir -p "$GNUPGHOME"
  chmod 700 "$GNUPGHOME"
  printf '%s\n' "$GPG_PRIVATE_KEY" | gpg --batch --import
  GPG_KEY_ID="$(gpg --list-secret-keys --with-colons | awk -F: '/^sec:/ {print $5; exit}')"
  if [[ -z "$GPG_KEY_ID" ]]; then
    echo "错误: 无法解析导入的 GPG 私钥 ID" >&2
    exit 1
  fi
  GPG_ENABLED="true"
fi

sign_file() {
  local target="$1"
  local gpg_args=(--batch --yes --detach-sign --pinentry-mode loopback --local-user "$GPG_KEY_ID")
  if [[ -n "${GPG_PASSPHRASE:-}" ]]; then
    gpg_args+=(--passphrase "$GPG_PASSPHRASE")
  fi
  gpg "${gpg_args[@]}" "$target"
}

NEW_BASENAMES=()
for pkg in "${NEW_PKGS[@]}"; do
  base="$(basename "$pkg")"
  NEW_BASENAMES+=("$base")
  if [[ "$GPG_ENABLED" == "true" ]]; then
    echo "签名包: $base"
    sign_file "$WORK_DIR/$base"
  fi
done

# 4. 增量 repo-add
DB_CHANGED="false"
if [[ "${#NEW_BASENAMES[@]}" -gt 0 ]]; then
  echo "执行增量 repo-add..."
  docker run --rm \
    -v "$WORK_DIR:/repo" \
    -w /repo \
    quay.io/archlinux/archlinux:base-devel \
    repo-add -R "${REPO_NAME}.db.tar.gz" "${NEW_BASENAMES[@]}"
  DB_CHANGED="true"
fi

# 5. 可选：清理 pkgs/ 中已移除的孤儿包（PRUNE_REMOVED=true）
PRUNED_PKGNAMES=()
if [[ "$PRUNE_REMOVED" == "true" && -f "$WORK_DIR/${REPO_NAME}.db.tar.gz" && -d "$PKGS_DIR" ]]; then
  mapfile -t PRUNED_PKGNAMES < <(
    PKGS_DIR="$PKGS_DIR" \
    DB_FILE="$WORK_DIR/${REPO_NAME}.db.tar.gz" \
    python3 - <<'PY'
import os, re, subprocess, tarfile
from pathlib import Path

pkgs_dir = Path(os.environ["PKGS_DIR"])
db_file = Path(os.environ["DB_FILE"])

expected: set[str] = set()
for p in sorted(pkgs_dir.iterdir()):
    if not (p.is_dir() and not p.name.startswith(".") and (p / "PKGBUILD").is_file()):
        continue
    res = subprocess.run(
        ["bash", "-c", 'set -e; source ./PKGBUILD >/dev/null 2>&1; if declare -p pkgname 2>/dev/null | grep -q "declare -a"; then printf "%s\n" "${pkgname[@]}"; else printf "%s\n" "$pkgname"; fi'],
        cwd=str(p), capture_output=True, text=True, check=True,
    )
    for line in res.stdout.splitlines():
        if line.strip():
            expected.add(line.strip())

in_db: set[str] = set()
with tarfile.open(db_file, "r:*") as tf:
    for m in tf.getmembers():
        if not (m.isfile() and m.name.endswith("/desc")):
            continue
        f = tf.extractfile(m)
        if not f:
            continue
        match = re.search(r"%NAME%\n([^\n]+)", f.read().decode("utf-8", errors="replace"))
        if match:
            in_db.add(match.group(1).strip())

for orphan in sorted(in_db - expected):
    print(orphan)
PY
  )

  if [[ "${#PRUNED_PKGNAMES[@]}" -gt 0 ]]; then
    echo "清理已从仓库移除的包: ${PRUNED_PKGNAMES[*]}"
    docker run --rm \
      -v "$WORK_DIR:/repo" \
      -w /repo \
      quay.io/archlinux/archlinux:base-devel \
      repo-remove "${REPO_NAME}.db.tar.gz" "${PRUNED_PKGNAMES[@]}"
    DB_CHANGED="true"
  else
    echo "未发现需要清理的孤儿包。"
  fi
fi

if [[ "$DB_CHANGED" != "true" ]]; then
  echo "软件源索引无变化，无需上传。"
  exit 0
fi

# 6. GitHub Releases 不支持软链接，将 .db / .files 替换为实体副本
rm -f "$WORK_DIR/${REPO_NAME}.db" "$WORK_DIR/${REPO_NAME}.files"
cp -L "$WORK_DIR/${REPO_NAME}.db.tar.gz" "$WORK_DIR/${REPO_NAME}.db"
cp -L "$WORK_DIR/${REPO_NAME}.files.tar.gz" "$WORK_DIR/${REPO_NAME}.files"

# 7. 可选：签名索引文件
UPLOAD_FILES=()
for base in "${NEW_BASENAMES[@]}"; do
  UPLOAD_FILES+=("$WORK_DIR/$base")
  if [[ "$GPG_ENABLED" == "true" ]]; then
    UPLOAD_FILES+=("$WORK_DIR/${base}.sig")
  fi
done

DB_FILES=(
  "${REPO_NAME}.db.tar.gz"
  "${REPO_NAME}.db"
  "${REPO_NAME}.files.tar.gz"
  "${REPO_NAME}.files"
)

if [[ "$GPG_ENABLED" == "true" ]]; then
  sign_file "$WORK_DIR/${REPO_NAME}.db.tar.gz"
  sign_file "$WORK_DIR/${REPO_NAME}.files.tar.gz"
  cp "$WORK_DIR/${REPO_NAME}.db.tar.gz.sig" "$WORK_DIR/${REPO_NAME}.db.sig"
  cp "$WORK_DIR/${REPO_NAME}.files.tar.gz.sig" "$WORK_DIR/${REPO_NAME}.files.sig"
  DB_FILES+=(
    "${REPO_NAME}.db.tar.gz.sig"
    "${REPO_NAME}.db.sig"
    "${REPO_NAME}.files.tar.gz.sig"
    "${REPO_NAME}.files.sig"
  )
fi

# 8. 先上传新包（避免 DB 指向尚未上传的资产），再覆盖上传新索引
if [[ "${#UPLOAD_FILES[@]}" -gt 0 ]]; then
  echo "上传新软件包到 Release ${RELEASE_TAG}..."
  gh release upload "$RELEASE_TAG" "${UPLOAD_FILES[@]}" \
    --repo "$REPO_OWNER_NAME" \
    --clobber
fi

DB_UPLOAD_PATHS=()
for f in "${DB_FILES[@]}"; do
  DB_UPLOAD_PATHS+=("$WORK_DIR/$f")
done

echo "更新软件源索引文件..."
gh release upload "$RELEASE_TAG" "${DB_UPLOAD_PATHS[@]}" \
  --repo "$REPO_OWNER_NAME" \
  --clobber

# 9. 清理本次更新所替代的同包名旧版本资产 & 被 prune 的孤儿包资产
echo "检查并清理被替代或已移除的旧版本资产..."
EXISTING_ASSETS="$(gh release view "$RELEASE_TAG" --repo "$REPO_OWNER_NAME" --json assets --jq '.assets[].name')"

mapfile -t OBSOLETE_ASSETS < <(
  EXISTING_ASSETS="$EXISTING_ASSETS" \
  NEW_FILES="$(printf '%s\n' "${NEW_BASENAMES[@]}")" \
  PRUNED_NAMES="$(printf '%s\n' "${PRUNED_PKGNAMES[@]}")" \
  python3 - <<'PY'
import os

def parse_pkgname(filename: str):
    """从 <pkgname>-<pkgver>-<pkgrel>-<arch>.pkg.tar.zst[.sig] 提取精确的 pkgname。"""
    s = filename
    if s.endswith(".sig"):
        s = s[:-4]
    if not s.endswith(".pkg.tar.zst"):
        return None
    stem = s[:-len(".pkg.tar.zst")]
    parts = stem.rsplit("-", 3)
    if len(parts) != 4:
        return None
    return parts[0]

new_files = {x.strip() for x in os.environ.get("NEW_FILES", "").splitlines() if x.strip()}
new_keep = set(new_files) | {f"{x}.sig" for x in new_files}
updated_pkgnames = {p for f in new_files if (p := parse_pkgname(f))}
pruned_pkgnames = {x.strip() for x in os.environ.get("PRUNED_NAMES", "").splitlines() if x.strip()}
target_cleanup = updated_pkgnames | pruned_pkgnames

for asset in os.environ.get("EXISTING_ASSETS", "").splitlines():
    asset = asset.strip()
    if not asset or asset in new_keep:
        continue
    pkg = parse_pkgname(asset)
    if pkg and pkg in target_cleanup:
        print(asset)
PY
)

for old_asset in "${OBSOLETE_ASSETS[@]}"; do
  echo "删除旧资产: $old_asset"
  gh release delete-asset "$RELEASE_TAG" "$old_asset" --repo "$REPO_OWNER_NAME" --yes || true
done

# 10. 输出发布摘要到 GitHub Actions Step Summary
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  DB_FILE="$WORK_DIR/${REPO_NAME}.db.tar.gz" \
  NEW_FILES="$(printf '%s\n' "${NEW_BASENAMES[@]}")" \
  DELETED_FILES="$(printf '%s\n' "${OBSOLETE_ASSETS[@]}")" \
  REPO_NAME="$REPO_NAME" \
  RELEASE_TAG="$RELEASE_TAG" \
  GPG_ENABLED="$GPG_ENABLED" \
  python3 - <<'PY' >> "$GITHUB_STEP_SUMMARY"
import os, re, tarfile
from pathlib import Path

new_files = [x for x in os.environ.get("NEW_FILES", "").splitlines() if x.strip()]
deleted_files = [x for x in os.environ.get("DELETED_FILES", "").splitlines() if x.strip()]
db_file = Path(os.environ["DB_FILE"])

print(f"### 📦 软件源发布摘要 (`{os.environ['REPO_NAME']}` / `{os.environ['RELEASE_TAG']}`)\n")
print(f"- **GPG 签名**: {'已启用' if os.environ['GPG_ENABLED'] == 'true' else '未启用'}")
if new_files:
    print("- **本次发布包**: " + ", ".join(f"`{f}`" for f in new_files))
if deleted_files:
    print("- **已清理旧资产**: " + ", ".join(f"`{f}`" for f in deleted_files))
print()

if db_file.is_file():
    entries = []
    with tarfile.open(db_file, "r:*") as tf:
        for m in tf.getmembers():
            if not (m.isfile() and m.name.endswith("/desc")):
                continue
            f = tf.extractfile(m)
            if not f:
                continue
            content = f.read().decode("utf-8", errors="replace")
            nm = re.search(r"%NAME%\n([^\n]+)", content)
            vm = re.search(r"%VERSION%\n([^\n]+)", content)
            sm = re.search(r"%CSIZE%\n([^\n]+)", content)
            if nm and vm:
                size_mb = f"{int(sm.group(1)) / 1048576:.2f} MiB" if sm else "-"
                entries.append((nm.group(1).strip(), vm.group(1).strip(), size_mb))
    if entries:
        print("#### 当前源内全部软件包\n")
        print("| 包名 | 版本 | 压缩大小 |")
        print("| :--- | :--- | ---: |")
        for name, ver, sz in sorted(entries):
            print(f"| `{name}` | `{ver}` | {sz} |")
        print()
PY
fi

echo "发布完成！"
