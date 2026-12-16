#!/usr/bin/env bash
set -euo pipefail

# 在 Arch Linux 容器内以非 root 用户构建单个包
# 特性：
#   - 启用 ParallelDownloads、多核 MAKEFLAGS / CARGO_BUILD_JOBS 与多线程 zstd 压缩
#   - 自动接入自有源（若已发布）以解析跨包依赖
#   - 若某依赖尚未发布到线上源、但存在于本仓库 pkgs/ 中，会自动在容器内先构建并安装该依赖
# 用法: scripts/build-pkg.sh <pkg_dir_name> <output_dir>

if [[ $# -lt 2 ]]; then
  echo "用法: $0 <pkg_dir_name> <output_dir>" >&2
  exit 1
fi

PKG_NAME="$1"
OUT_DIR="$(mkdir -p "$2" && cd "$2" && pwd)"
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PKGS_DIR="${PKGS_DIR:-$ROOT_DIR/pkgs}"

# shellcheck source=../repo.conf
source "$ROOT_DIR/repo.conf"

if [[ ! -f "$PKGS_DIR/$PKG_NAME/PKGBUILD" ]]; then
  echo "错误: 找不到 $PKGS_DIR/$PKG_NAME/PKGBUILD" >&2
  exit 1
fi

# 1. 加速 pacman 下载与多核编译/压缩配置
sed -i 's/^#ParallelDownloads/ParallelDownloads/' /etc/pacman.conf || true

NPROC="$(nproc)"
if [[ -f /etc/makepkg.conf ]]; then
  sed -i "s/^#MAKEFLAGS=.*/MAKEFLAGS=\"-j${NPROC}\"/" /etc/makepkg.conf || true
  if ! grep -q '^MAKEFLAGS=' /etc/makepkg.conf; then
    echo "MAKEFLAGS=\"-j${NPROC}\"" >> /etc/makepkg.conf
  fi
  sed -i 's/^COMPRESSZST=.*/COMPRESSZST=(zstd -c -T0 -q -)/' /etc/makepkg.conf || true
fi

# 2. 可选：将自身已发布的源接入 pacman.conf，支持源内包间依赖
SELF_REPO_URL="${SELF_REPO_URL:-}"
if [[ -z "$SELF_REPO_URL" && -n "${GITHUB_REPOSITORY:-}" ]]; then
  SELF_REPO_URL="https://github.com/${GITHUB_REPOSITORY}/releases/download/${RELEASE_TAG}"
fi

if [[ -n "$SELF_REPO_URL" ]]; then
  if curl -fsIL --retry 2 "${SELF_REPO_URL}/${REPO_NAME}.db" >/dev/null 2>&1; then
    if ! grep -q "^\[${REPO_NAME}\]" /etc/pacman.conf; then
      printf '\n[%s]\nSigLevel = Optional TrustAll\nServer = %s\n' \
        "$REPO_NAME" "$SELF_REPO_URL" >> /etc/pacman.conf
      echo "已接入自有源 [${REPO_NAME}] 作为构建依赖源"
    fi
  fi
fi

# 3. 更新系统与基础构建工具
pacman -Syu --noconfirm --needed base-devel sudo python

# 4. 准备非 root 构建用户（makepkg 禁止 root 运行）
if ! id -u builder >/dev/null 2>&1; then
  useradd -m -G wheel builder
fi
echo "builder ALL=(ALL) NOPASSWD: /usr/bin/pacman" > /etc/sudoers.d/builder
chmod 0440 /etc/sudoers.d/builder

# 记录容器内已经作为本地前置依赖构建过的包目录，防止循环依赖
declare -A LOCAL_DEP_VISITED=()

find_local_missing_deps() {
  local target_dir="$1"
  PKGS_DIR="$PKGS_DIR" TARGET_DIR="$target_dir" python3 - <<'PY'
import os
import re
import subprocess
from pathlib import Path

pkgs_dir = Path(os.environ["PKGS_DIR"])
target_dir = os.environ["TARGET_DIR"]

def parse_pkg_meta(pkg_dir: Path):
    script = r'''
set -e
source ./PKGBUILD >/dev/null 2>&1
emit_arr() {
  local key="$1"; shift
  for item in "$@"; do
    printf '%s=%s\n' "$key" "$item"
  done
}
if declare -p pkgname 2>/dev/null | grep -q 'declare -a'; then
  emit_arr PKGNAME "${pkgname[@]}"
else
  emit_arr PKGNAME "$pkgname"
fi
emit_arr PROVIDES "${provides[@]}"
emit_arr DEP "${depends[@]}" "${makedepends[@]}" "${checkdepends[@]}"
'''
    res = subprocess.run(
        ["bash", "-c", script],
        cwd=str(pkg_dir),
        capture_output=True,
        text=True,
        check=True,
    )
    pkgnames, provides, deps = [], [], []
    for line in res.stdout.splitlines():
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        if not v:
            continue
        if k == "PKGNAME":
            pkgnames.append(v)
        elif k == "PROVIDES":
            provides.append(v)
        elif k == "DEP":
            deps.append(v)
    return pkgnames, provides, deps

def strip_ver(spec: str) -> str:
    return re.split(r"(>=|<=|=|>|<)", spec, maxsplit=1)[0].strip()

local_provider: dict[str, str] = {}
target_deps: list[str] = []

for p in sorted(pkgs_dir.iterdir()):
    if not (p.is_dir() and not p.name.startswith(".") and (p / "PKGBUILD").is_file()):
        continue
    names, provs, deps = parse_pkg_meta(p)
    for n in names:
        local_provider.setdefault(n, p.name)
    for pr in provs:
        local_provider.setdefault(strip_ver(pr), p.name)
    if p.name == target_dir:
        target_deps = deps

seen_dirs: set[str] = set()
for dep in target_deps:
    if subprocess.run(["pacman", "-T", dep], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
        continue
    if subprocess.run(["pacman", "-Sp", dep], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
        continue
    base = strip_ver(dep)
    provider_dir = local_provider.get(base)
    if provider_dir and provider_dir != target_dir and provider_dir not in seen_dirs:
        seen_dirs.add(provider_dir)
        print(f"{dep}\t{provider_dir}")
PY
}

build_single_pkg() {
  local pkg_dir_name="$1"
  local dest_dir="$2"
  local pkg_src_dir="$PKGS_DIR/$pkg_dir_name"

  if [[ -n "${LOCAL_DEP_VISITED[$pkg_dir_name]:-}" ]]; then
    return 0
  fi
  LOCAL_DEP_VISITED["$pkg_dir_name"]=1

  # 先解析并安装尚未发布到线上源的本仓库前置依赖
  mapfile -t missing_local < <(find_local_missing_deps "$pkg_dir_name")
  for entry in "${missing_local[@]}"; do
    IFS=$'\t' read -r dep_spec dep_dir <<< "$entry"
    echo "发现未发布的源内依赖: ${dep_spec} -> 由本地 ${dep_dir} 提供，先构建并安装..."
    local dep_out="/tmp/build-deps/${dep_dir}"
    rm -rf "$dep_out"
    mkdir -p "$dep_out"
    build_single_pkg "$dep_dir" "$dep_out"
    pacman -U --noconfirm --needed "$dep_out"/*.pkg.tar.zst
    rm -rf "/tmp/build/${dep_dir}" "$dep_out"
  done

  # 在隔离临时目录构建，避免污染 git 工作区
  local build_dir="/tmp/build/${pkg_dir_name}"
  rm -rf "$build_dir"
  mkdir -p "$build_dir"
  cp -a "$pkg_src_dir/." "$build_dir/"
  chown -R builder:builder "$build_dir"

  # 先预装所有依赖（depends / makedepends），再对版本化 LLVM SDK（如 clang22/llvm22）做兼容处理
  echo "预装构建依赖: ${pkg_dir_name}"
  su - builder -c "cd '$build_dir' && makepkg -s -o -e --noprepare --noconfirm --needed"

  # Arch 的 clang22/llvm22 会把 libclang-cpp.so.22.1 / libLLVM*.so 放到 /usr/lib/ 再从 /usr/lib/llvm22/lib/ 软链过去，
  # 而 lito 的 SDK 校验要求所有库文件 canonicalize 后必须位于 /usr/lib/llvm22 前缀内。
  # 在一次性构建容器内将跳出前缀的软链接实体化即可兼容，且不影响任何产出包内容。
  shopt -s nullglob
  for llvm_lib_dir in /usr/lib/llvm*/lib; do
    [[ -d "$llvm_lib_dir" ]] || continue
    for link in "$llvm_lib_dir"/lib*.so*; do
      if [[ -L "$link" ]]; then
        raw_target="$(readlink "$link")"
        if [[ "$raw_target" == ../* ]]; then
          real_target="$(readlink -f "$link")"
          if [[ -f "$real_target" ]]; then
            rm -f "$link"
            cp -a "$real_target" "$link"
            echo "已实体化 LLVM SDK 软链接以兼容 lito: $link"
          fi
        fi
      fi
    done
  done
  shopt -u nullglob

  # 清理 pacman 下载缓存以腾出磁盘空间给大型 Rust/C++ 构建
  rm -rf /var/cache/pacman/pkg/*

  echo "开始构建包: ${pkg_dir_name} (并行核心数: ${NPROC})"
  su - builder -c "cd '$build_dir' && CARGO_BUILD_JOBS='${NPROC}' PKGEXT='.pkg.tar.zst' makepkg -s --noconfirm --needed"

  # 收集产物（排除 -debug 包）
  shopt -s nullglob
  local found=0
  for pkg in "$build_dir"/*.pkg.tar.zst; do
    local base
    base="$(basename "$pkg")"
    if [[ "$base" == *-debug-* ]]; then
      echo "跳过 debug 包: $base"
      continue
    fi
    cp -v "$pkg" "$dest_dir/"
    found=1
  done
  shopt -u nullglob

  if [[ "$found" -eq 0 ]]; then
    echo "错误: ${pkg_dir_name} 未生成任何 .pkg.tar.zst 文件" >&2
    exit 1
  fi
}

build_single_pkg "$PKG_NAME" "$OUT_DIR"

echo "构建完成，产物已输出至: $OUT_DIR"
ls -lh "$OUT_DIR"
