#!/usr/bin/env bash
set -euo pipefail

# 增量更新 Arch 软件源索引并发布到 GitHub Release
# 用法: scripts/publish-repo.sh <artifacts_dir>
# 依赖环境: gh CLI, docker (archlinux:base-devel), python3, 可选 gpg (若提供 GPG_PRIVATE_KEY)

if [[ $# -lt 1 ]]; then
  echo "用法: $0 <artifacts_dir>" >&2
  exit 1
fi

ARTIFACTS_DIR="$(cd "$1" && pwd)"
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=../repo.conf
source "$ROOT_DIR/repo.conf"

REPO_OWNER_NAME="${REPO_OWNER_NAME:-${GITHUB_REPOSITORY:?必须提供 GITHUB_REPOSITORY}}"

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT

# 收集本次新编译出的所有 .pkg.tar.zst
mapfile -t NEW_PKGS < <(find "$ARTIFACTS_DIR" -type f -name '*.pkg.tar.zst' | sort)
if [[ "${#NEW_PKGS[@]}" -eq 0 ]]; then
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

# 4. 在 Arch 容器内执行增量 repo-add（-R 会自动从 DB 中移除同包名的旧版本记录）
echo "执行增量 repo-add..."
docker run --rm \
  -v "$WORK_DIR:/repo" \
  -w /repo \
  archlinux:base-devel \
  repo-add -R "${REPO_NAME}.db.tar.gz" "${NEW_BASENAMES[@]}"

# 5. GitHub Releases 不支持软链接，将 .db / .files 替换为实体副本
rm -f "$WORK_DIR/${REPO_NAME}.db" "$WORK_DIR/${REPO_NAME}.files"
cp -L "$WORK_DIR/${REPO_NAME}.db.tar.gz" "$WORK_DIR/${REPO_NAME}.db"
cp -L "$WORK_DIR/${REPO_NAME}.files.tar.gz" "$WORK_DIR/${REPO_NAME}.files"

# 6. 可选：签名索引文件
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

# 7. 先上传新包（避免 DB 指向尚未上传的资产），再覆盖上传新索引
echo "上传新软件包到 Release ${RELEASE_TAG}..."
gh release upload "$RELEASE_TAG" "${UPLOAD_FILES[@]}" \
  --repo "$REPO_OWNER_NAME" \
  --clobber

DB_UPLOAD_PATHS=()
for f in "${DB_FILES[@]}"; do
  DB_UPLOAD_PATHS+=("$WORK_DIR/$f")
done

echo "更新软件源索引文件..."
gh release upload "$RELEASE_TAG" "${DB_UPLOAD_PATHS[@]}" \
  --repo "$REPO_OWNER_NAME" \
  --clobber

# 8. 清理本次更新所替代的同包名旧版本资产，避免 Release 无限膨胀
echo "检查并清理被替代的旧版本资产..."
EXISTING_ASSETS="$(gh release view "$RELEASE_TAG" --repo "$REPO_OWNER_NAME" --json assets --jq '.assets[].name')"

mapfile -t OBSOLETE_ASSETS < <(
  EXISTING_ASSETS="$EXISTING_ASSETS" \
  NEW_FILES="$(printf '%s\n' "${NEW_BASENAMES[@]}")" \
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

for asset in os.environ.get("EXISTING_ASSETS", "").splitlines():
    asset = asset.strip()
    if not asset or asset in new_keep:
        continue
    pkg = parse_pkgname(asset)
    if pkg and pkg in updated_pkgnames:
        print(asset)
PY
)

for old_asset in "${OBSOLETE_ASSETS[@]}"; do
  echo "删除旧版本资产: $old_asset"
  gh release delete-asset "$RELEASE_TAG" "$old_asset" --repo "$REPO_OWNER_NAME" --yes || true
done

echo "发布完成！"
