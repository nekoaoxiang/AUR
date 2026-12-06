#!/usr/bin/env bash
set -euo pipefail

# 自动检测 pkgs/*/.nvchecker.toml 的上游新版本并更新 PKGBUILD + 校验和
# 在 Arch Linux 容器内运行（需要 nvchecker, pacman-contrib, python, git, curl）

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PKGS_DIR="${PKGS_DIR:-$ROOT_DIR/pkgs}"
cd "$ROOT_DIR"

WORK_DIR="$(mktemp -d)"
STAGE_ROOT="$(mktemp -d /tmp/auto-update-stage.XXXXXX)"
chmod 755 "$STAGE_ROOT"
trap 'rm -rf "$WORK_DIR" "$STAGE_ROOT"' EXIT

# 1. 加速 pacman 并安装依赖、准备非 root 构建用户（updpkgsums 禁止 root 运行）
sed -i 's/^#ParallelDownloads/ParallelDownloads/' /etc/pacman.conf || true
pacman -Syu --noconfirm --needed nvchecker pacman-contrib python python-packaging git curl sudo
if ! id -u builder >/dev/null 2>&1; then
  useradd -m builder
fi

# 2. 动态汇总 pkgs/*/.nvchecker.toml，并直接从 PKGBUILD 读取当前 pkgver 生成 old_ver.json
CONFIG_TOML="$WORK_DIR/nvchecker.toml"
OLD_VER_JSON="$WORK_DIR/old_ver.json"
NEW_VER_JSON="$WORK_DIR/new_ver.json"
KEYFILE_TOML="$WORK_DIR/keyfile.toml"

HAS_CONFIG="$(
  PKGS_DIR="$PKGS_DIR" \
  CONFIG_TOML="$CONFIG_TOML" \
  OLD_VER_JSON="$OLD_VER_JSON" \
  NEW_VER_JSON="$NEW_VER_JSON" \
  python3 - <<'PY'
import json
import os
import subprocess
import tomllib
from pathlib import Path

pkgs_dir = Path(os.environ["PKGS_DIR"])
config_toml = Path(os.environ["CONFIG_TOML"])
old_ver_json = Path(os.environ["OLD_VER_JSON"])
new_ver_json = Path(os.environ["NEW_VER_JSON"])

def toml_escape(val):
    if isinstance(val, bool):
        return "true" if val else "false"
    if isinstance(val, (int, float)):
        return str(val)
    if isinstance(val, list):
        return "[" + ", ".join(toml_escape(x) for x in val) + "]"
    return json.dumps(str(val))

lines = [
    "[__config__]",
    f'oldver = {json.dumps(str(old_ver_json))}',
    f'newver = {json.dumps(str(new_ver_json))}',
    "max_concurrency = 10",
    "",
]
old_data = {}

if pkgs_dir.is_dir():
    for pkg_dir in sorted(p for p in pkgs_dir.iterdir() if p.is_dir() and not p.name.startswith(".")):
        nv_file = pkg_dir / ".nvchecker.toml"
        pb_file = pkg_dir / "PKGBUILD"
        if not (nv_file.is_file() and pb_file.is_file()):
            continue

        cfg = tomllib.loads(nv_file.read_text(encoding="utf-8"))
        sections = [k for k in cfg.keys() if k != "__config__"]
        if not sections:
            continue

        sec_name = pkg_dir.name if pkg_dir.name in cfg else sections[0]
        sec_cfg = cfg[sec_name]

        cur_ver = subprocess.run(
            ["bash", "-c", 'set -e; source ./PKGBUILD >/dev/null 2>&1; printf "%s" "$pkgver"'],
            cwd=str(pkg_dir),
            capture_output=True,
            text=True,
            check=True,
        ).stdout.strip()

        old_data[pkg_dir.name] = {"version": cur_ver}
        lines.append(f"[{json.dumps(pkg_dir.name)}]")
        nested_tables = []
        for k, v in sec_cfg.items():
            if isinstance(v, dict):
                nested_tables.append((k, v))
            else:
                lines.append(f"{k} = {toml_escape(v)}")
        for k, v in nested_tables:
            lines.append(f"[{json.dumps(pkg_dir.name)}.{k}]")
            for nk, nv in v.items():
                lines.append(f"{nk} = {toml_escape(nv)}")
        lines.append("")

if not old_data:
    print("false")
else:
    config_toml.write_text("\n".join(lines), encoding="utf-8")
    old_ver_json.write_text(
        json.dumps({"version": 2, "data": old_data}, indent=2),
        encoding="utf-8",
    )
    print("true")
PY
)"

if [[ "$HAS_CONFIG" != "true" ]]; then
  echo "未发现任何 ${PKGS_DIR}/*/.nvchecker.toml，跳过自动更新。"
  if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
    echo "has_updates=false" >> "$GITHUB_OUTPUT"
    echo "updated_packages=" >> "$GITHUB_OUTPUT"
    echo "failed_packages=" >> "$GITHUB_OUTPUT"
  fi
  exit 0
fi

# 3. 写入 GitHub Token 到 nvchecker keyfile，避免触发 GitHub API 匿名限流
NVCHECKER_ARGS=(-c "$CONFIG_TOML")
if [[ -n "${GITHUB_TOKEN:-}" ]]; then
  cat > "$KEYFILE_TOML" <<EOF
[keys]
github = "${GITHUB_TOKEN}"
EOF
  chmod 600 "$KEYFILE_TOML"
  NVCHECKER_ARGS+=(-k "$KEYFILE_TOML")
fi

echo "正在运行 nvchecker 检查上游版本..."
nvchecker "${NVCHECKER_ARGS[@]}"

# 4. 提取所有发生版本变更的包
mapfile -t UPDATES < <(
  OLD_VER_JSON="$OLD_VER_JSON" \
  NEW_VER_JSON="$NEW_VER_JSON" \
  python3 - <<'PY'
import json
import os
from pathlib import Path

def load_versions(path: Path) -> dict[str, str]:
    if not path.is_file():
        return {}
    raw = json.loads(path.read_text(encoding="utf-8"))
    data = raw.get("data", raw) if isinstance(raw, dict) and raw.get("version") == 2 else raw
    out = {}
    for k, v in data.items():
        ver = v.get("version") if isinstance(v, dict) else v
        if ver is not None:
            out[k] = str(ver)
    return out

old_v = load_versions(Path(os.environ["OLD_VER_JSON"]))
new_v = load_versions(Path(os.environ["NEW_VER_JSON"]))

for pkg, nv in sorted(new_v.items()):
    ov = old_v.get(pkg, "")
    if nv and nv != ov:
        print(f"{pkg}\t{ov}\t{nv}")
PY
)

UPDATED_PKGS=()
COMMIT_LINES=()
FAILED_PKGS=()
SUMMARY_ROWS=()

for entry in "${UPDATES[@]}"; do
  IFS=$'\t' read -r pkg old_ver new_ver <<< "$entry"
  echo "=== 发现更新: ${pkg} (${old_ver} -> ${new_ver}) ==="

  pkg_dir="$PKGS_DIR/$pkg"
  stage_dir="$STAGE_ROOT/$pkg"
  rm -rf "$stage_dir"
  mkdir -p "$stage_dir"
  cp -a "$pkg_dir/." "$stage_dir/"

  # 注意：不可把 subshell 直接放在 `if ( set -e ... ); then` 条件里，
  # 因为 Bash 规范会在 if 条件上下文中完全屏蔽内部 set -e！
  # 改用独立的 bash -euo pipefail 子进程，确保任一步失败立即中止。
  set +e
  STAGE_DIR="$stage_dir" PKG_NAME="$pkg" OLD_VER="$old_ver" NEW_VER="$new_ver" \
    bash -euo pipefail <<'SUBEOF'
    cd "$STAGE_DIR"

    # 更新 pkgver 并重置 pkgrel=1
    python3 - "$NEW_VER" <<'PY'
import re, sys
from pathlib import Path

new_ver = sys.argv[1]
pb = Path("PKGBUILD")
text = pb.read_text(encoding="utf-8")
text, n1 = re.subn(r"^pkgver=.*$", f"pkgver={new_ver}", text, count=1, flags=re.M)
text, n2 = re.subn(r"^pkgrel=.*$", "pkgrel=1", text, count=1, flags=re.M)
if n1 != 1:
    raise RuntimeError("PKGBUILD 中未找到 pkgver= 行")
if n2 != 1:
    raise RuntimeError("PKGBUILD 中未找到 pkgrel= 行")
pb.write_text(text, encoding="utf-8")
PY

    # 若存在自定义更新钩子则执行（例如反查官方 build id 或同步 lockfile）
    if [[ -f ".update-hook.sh" ]]; then
      echo "执行 ${PKG_NAME}/.update-hook.sh..."
      bash ".update-hook.sh"
    fi

    # 记录更新前显式标记为 SKIP 的校验和位置（例如带固定 commit 的 Git LFS 仓库），
    # 防止 updpkgsums 因容器是否安装 git-lfs 产生不同归档哈希而覆盖 SKIP。
    SKIP_SNAPSHOT="$(
      python3 - <<'PY'
import json, subprocess
script = r'''
set -e
source ./PKGBUILD >/dev/null 2>&1
for arr in b2sums sha256sums sha512sums sha1sums md5sums; do
  if declare -p "$arr" 2>/dev/null | grep -q 'declare -a'; then
    eval 'vals=("${'"$arr"'[@]}")'
    for i in "${!vals[@]}"; do
      if [[ "${vals[$i]}" == "SKIP" ]]; then
        printf '%s:%d\n' "$arr" "$i"
      fi
    done
  fi
done
'''
res = subprocess.run(["bash", "-c", script], capture_output=True, text=True, check=True)
print(json.dumps([x for x in res.stdout.splitlines() if x]))
PY
    )"

    # 以 builder 身份执行 updpkgsums 自动更新源码校验和
    chown -R builder:builder "$STAGE_DIR"
    echo "执行 updpkgsums..."
    su - builder -c "cd '$STAGE_DIR' && updpkgsums"

    # 还原原先显式标记为 SKIP 的校验和位置
    SKIP_SNAPSHOT="$SKIP_SNAPSHOT" python3 - <<'PY'
import json, os, re
from pathlib import Path

skips = json.loads(os.environ.get("SKIP_SNAPSHOT", "[]"))
if not skips:
    raise SystemExit(0)

by_arr: dict[str, set[int]] = {}
for item in skips:
    arr, idx = item.split(":", 1)
    by_arr.setdefault(arr, set()).add(int(idx))

pb = Path("PKGBUILD")
text = pb.read_text(encoding="utf-8")

for arr, indices in by_arr.items():
    m = re.search(rf"^({re.escape(arr)}=\()([^)]*)(\))", text, flags=re.M)
    if not m:
        continue
    body = m.group(2)
    counter = {"i": 0}
    def repl(tok):
        i = counter["i"]
        counter["i"] += 1
        if i in indices:
            q = tok.group(1) or "'"
            return f"{q}SKIP{q}"
        return tok.group(0)
    new_body = re.sub(r"(['\"]?)([0-9a-fA-F]{32,128}|SKIP)\1", repl, body)
    text = text[:m.start(2)] + new_body + text[m.end(2):]

pb.write_text(text, encoding="utf-8")
PY

    # 基本语法检查
    bash -n "$STAGE_DIR/PKGBUILD"
SUBEOF
  update_rc=$?
  set -e

  if [[ "$update_rc" -eq 0 ]]; then
    diff -u "$pkg_dir/PKGBUILD" "$stage_dir/PKGBUILD" || true
    cp "$stage_dir/PKGBUILD" "$pkg_dir/PKGBUILD"
    UPDATED_PKGS+=("$pkg")
    COMMIT_LINES+=("${pkg}: ${old_ver} -> ${new_ver}")
    SUMMARY_ROWS+=("| \`${pkg}\` | ✅ 已更新 | \`${old_ver}\` -> \`${new_ver}\` |")
    echo "更新成功: ${pkg} (${old_ver} -> ${new_ver})"
  else
    echo "::warning::自动更新 ${pkg} (${old_ver} -> ${new_ver}) 失败（exit=${update_rc}），已跳过此包以不影响其他包"
    FAILED_PKGS+=("${pkg}")
    SUMMARY_ROWS+=("| \`${pkg}\` | ❌ 更新失败 | \`${old_ver}\` -> \`${new_ver}\`（已跳过） |")
  fi
done

# 输出摘要到 GitHub Actions Step Summary
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  {
    echo "### 🔄 自动版本检查摘要"
    echo ""
    if [[ "${#SUMMARY_ROWS[@]}" -eq 0 ]]; then
      echo "所有配置了 \`.nvchecker.toml\` 的包均已是最新版本。"
    else
      echo "| 包目录 | 状态 | 版本变化 |"
      echo "| :--- | :--- | :--- |"
      printf '%s\n' "${SUMMARY_ROWS[@]}"
    fi
    echo ""
  } >> "$GITHUB_STEP_SUMMARY"
fi

FAILED_CSV="$(IFS=,; echo "${FAILED_PKGS[*]}")"
if [[ "${#FAILED_PKGS[@]}" -gt 0 ]]; then
  echo "以下包自动更新失败（可检查上游资产或钩子脚本）: ${FAILED_CSV}"
fi

if [[ "${#UPDATED_PKGS[@]}" -eq 0 ]]; then
  echo "没有成功更新的包。"
  if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
    {
      echo "has_updates=false"
      echo "updated_packages="
      echo "failed_packages=${FAILED_CSV}"
    } >> "$GITHUB_OUTPUT"
  fi
  exit 0
fi

UPDATED_CSV="$(IFS=,; echo "${UPDATED_PKGS[*]}")"
if [[ "${#COMMIT_LINES[@]}" -eq 1 ]]; then
  COMMIT_MSG="chore(auto-update): ${COMMIT_LINES[0]}"
else
  COMMIT_MSG="chore(auto-update): update ${#COMMIT_LINES[@]} packages (${UPDATED_CSV})"
fi

echo "成功更新的包: ${UPDATED_CSV}"
echo "建议提交信息: ${COMMIT_MSG}"

if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
  {
    echo "has_updates=true"
    echo "updated_packages=${UPDATED_CSV}"
    echo "failed_packages=${FAILED_CSV}"
    echo "commit_message=${COMMIT_MSG}"
  } >> "$GITHUB_OUTPUT"
fi
