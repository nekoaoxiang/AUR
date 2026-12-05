#!/usr/bin/env bash
set -euo pipefail

# 自动从上游 tag v${pkgver} 的 lito.lock 同步所有 git 依赖 commit 哈希到 PKGBUILD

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
    "https://api.github.com/repos/waywallen/open-wallpaper-engine/contents/lito.lock?ref=v${pkgver}" \
  | python3 -c 'import sys, json, base64; print(base64.b64decode(json.load(sys.stdin)["content"]).decode("utf-8"))'
)"

LOCK_CONTENT="$lock_content" python3 - <<'PY'
import os
import re
import sys
import tomllib
from pathlib import Path

lock = tomllib.loads(os.environ["LOCK_CONTENT"])

mapping = {
    "wavsen": "_wavsen_commit",
    "vrento": "_vrento_commit",
    "vectext": "_vectext_commit",
    "vui": "_vui_commit",
}

found: dict[str, str] = {}

for pkg in lock.get("packages", []):
    name = pkg.get("name", "")
    src = pkg.get("source", "")
    if name in mapping and src:
        m = re.search(r"#([0-9a-f]{7,40})$", src)
        if m:
            found[mapping[name]] = m.group(1)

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
