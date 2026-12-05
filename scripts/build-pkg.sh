#!/usr/bin/env bash
set -euo pipefail

# 在 Arch Linux 容器内以非 root 用户构建单个包
# 用法: scripts/build-pkg.sh <pkg_dir_name> <output_dir>

if [[ $# -lt 2 ]]; then
  echo "用法: $0 <pkg_dir_name> <output_dir>" >&2
  exit 1
fi

PKG_NAME="$1"
OUT_DIR="$(mkdir -p "$2" && cd "$2" && pwd)"
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PKG_SRC_DIR="$ROOT_DIR/pkgs/$PKG_NAME"

# shellcheck source=../repo.conf
source "$ROOT_DIR/repo.conf"

if [[ ! -f "$PKG_SRC_DIR/PKGBUILD" ]]; then
  echo "错误: 找不到 $PKG_SRC_DIR/PKGBUILD" >&2
  exit 1
fi

# 1. 可选：将自身已发布的源接入 pacman.conf，支持源内包间依赖
SELF_REPO_URL="${SELF_REPO_URL:-}"
if [[ -z "$SELF_REPO_URL" && -n "${GITHUB_REPOSITORY:-}" ]]; then
  SELF_REPO_URL="https://github.com/${GITHUB_REPOSITORY}/releases/download/${RELEASE_TAG}"
fi

if [[ -n "$SELF_REPO_URL" ]]; then
  if curl -fsIL "${SELF_REPO_URL}/${REPO_NAME}.db" >/dev/null 2>&1; then
    if ! grep -q "^\[${REPO_NAME}\]" /etc/pacman.conf; then
      printf '\n[%s]\nSigLevel = Optional TrustAll\nServer = %s\n' \
        "$REPO_NAME" "$SELF_REPO_URL" >> /etc/pacman.conf
      echo "已接入自有源 [${REPO_NAME}] 作为构建依赖源"
    fi
  fi
fi

# 2. 更新系统与基础构建工具
pacman -Syu --noconfirm --needed base-devel sudo

# 3. 准备非 root 构建用户（makepkg 禁止 root 运行）
if ! id -u builder >/dev/null 2>&1; then
  useradd -m -G wheel builder
fi
echo "builder ALL=(ALL) NOPASSWD: /usr/bin/pacman" > /etc/sudoers.d/builder
chmod 0440 /etc/sudoers.d/builder

# 4. 在隔离临时目录构建，避免污染 git 工作区
BUILD_DIR="/tmp/build/${PKG_NAME}"
rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"
cp -a "$PKG_SRC_DIR/." "$BUILD_DIR/"
chown -R builder:builder "$BUILD_DIR"

echo "开始构建包: ${PKG_NAME}"
su - builder -c "cd '$BUILD_DIR' && PKGEXT='.pkg.tar.zst' makepkg -s --noconfirm --needed"

# 5. 收集产物（排除 -debug 包）
shopt -s nullglob
FOUND=0
for pkg in "$BUILD_DIR"/*.pkg.tar.zst; do
  base="$(basename "$pkg")"
  if [[ "$base" == *-debug-* ]]; then
    echo "跳过 debug 包: $base"
    continue
  fi
  cp -v "$pkg" "$OUT_DIR/"
  FOUND=1
done

if [[ "$FOUND" -eq 0 ]]; then
  echo "错误: 未生成任何 .pkg.tar.zst 文件" >&2
  exit 1
fi

echo "构建完成，产物已输出至: $OUT_DIR"
ls -lh "$OUT_DIR"
