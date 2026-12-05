#!/usr/bin/env bash
set -euo pipefail

# 自动从上游 tag v${pkgver} 的 lito.lock 中同步所有 git 依赖 commit 哈希到 PKGBUILD

pkgver="$(sed -n 's/^pkgver=//p' PKGBUILD)"
if [[ -z "$pkgver" ]]; then
  echo "error: failed to read pkgver from PKGBUILD" >&2
  exit 1
fi

auth_args=()
if [[ -n "${GITHUB_TOKEN:-}" ]]; then
  auth_args+=(-H "Authorization: Bearer ${GITHUB_TOKEN}")
fi

lock_content="$(
  curl -fsSL --retry 3 "${auth_args[@]}" \
    "https://api.github.com/repos/waywallen/waywallen/contents/lito.lock?ref=v${pkgver}" \
  | python3 -c 'import sys, json, base64; print(base64.b64decode(json.load(sys.stdin)["content"]).decode("utf-8"))'
)"

LOCK_CONTENT="$lock_content" python3 - <<'PY'
import os
import re
import sys
import tomllib
from pathlib import Path

lock = tomllib.loads(os.environ["LOCK_CONTENT"])

# 映射 lito.lock 中的包名 -> PKGBUILD 中的变量名
mapping = {
    "luato": "_luato_commit",
    "wavsen": "_wavsen_commit",
    "qextra": "_qextra_commit",
    "qml-material": "_qml_material_commit",
    "vecgltf": "_vecgltf_commit",
    "vrento": "_vrento_commit",
}

found: dict[str, str] = {}

def record_source(name: str, source: str):
    if name not in mapping or not source:
        return
    m = re.search(r"#([0-9a-f]{7,40})$", source)
    if m:
        found[mapping[name]] = m.group(1)

for pkg in lock.get("packages", []):
    record_source(pkg.get("name", ""), pkg.get("source", ""))
    for ext in pkg.get("externals", []):
        record_source(ext.get("name", ""), ext.get("source", ""))

missing = [var for var in mapping.values() if var not in found]
if missing:
    print(f"error: missing locked git commits in lito.lock: {missing}", file=sys.stderr)
    sys.exit(1)

pb = Path("PKGBUILD")
text = pb.read_text(encoding="utf-8")
for var, commit in found.items():
    text, n = re.subn(rf"^{re.escape(var)}=.*$", f"{var}={commit}", text, count=1, flags=re.M)
    if n != 1:
        print(f"error: failed to update {var} in PKGBUILD", file=sys.stderr)
        sys.exit(1)
    print(f"同步 {var}={commit}")

pb.write_text(text, encoding="utf-8")
PY
