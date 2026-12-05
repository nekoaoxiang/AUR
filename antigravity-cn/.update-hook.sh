#!/usr/bin/env bash
set -euo pipefail

# 根据 PKGBUILD 中的 pkgver（可能为 2.38.0 或汉化修订版如 2.36.0.1），
# 自动匹配 Google 官方 Antigravity 的版本号与 execution_id，并校验汉化 app.asar 资产可访问。

pkgver="$(sed -n 's/^pkgver=//p' PKGBUILD)"
if [[ -z "$pkgver" ]]; then
  echo "error: failed to read pkgver from PKGBUILD" >&2
  exit 1
fi

# 1. 先校验对应版本的汉化 app.asar 已上传到 Release
l10n_url="https://github.com/antigravity-cn-community/Antigravity-Chinese-Localization/releases/download/v${pkgver}/app.asar"
if ! curl -fsIL "$l10n_url" >/dev/null; then
  echo "error: localization asset not ready yet: $l10n_url" >&2
  exit 1
fi

# 2. 从官方 auto-updater 接口反查对应版本的 execution_id
releases_json="$(curl -fsSL https://antigravity-hub-auto-updater-974169037036.us-central1.run.app/releases)"

read -r upstream_ver build_id < <(
  RELEASES_JSON="$releases_json" PKGVER="$pkgver" python3 - <<'PY'
import json
import os
import sys

releases = json.loads(os.environ["RELEASES_JSON"])
pkgver = os.environ["PKGVER"].strip()

candidates = [pkgver]
parts = pkgver.split(".")
if len(parts) > 3:
    candidates.append(".".join(parts[:3]))

by_ver = {item.get("version"): str(item.get("execution_id", "")) for item in releases if isinstance(item, dict)}

for cand in candidates:
    eid = by_ver.get(cand, "")
    if eid.isdigit():
        print(cand, eid)
        sys.exit(0)

print(f"error: no official antigravity build id found for {pkgver} (tried {candidates})", file=sys.stderr)
sys.exit(1)
PY
)

echo "匹配官方版本: _upstream_ver=${upstream_ver}, _build=${build_id}"

python3 - "$upstream_ver" "$build_id" <<'PY'
import re
import sys
from pathlib import Path

upstream_ver, build_id = sys.argv[1], sys.argv[2]
pb = Path("PKGBUILD")
text = pb.read_text(encoding="utf-8")
text, n1 = re.subn(r"^_upstream_ver=.*$", f"_upstream_ver={upstream_ver}", text, count=1, flags=re.M)
text, n2 = re.subn(r"^_build=.*$", f"_build={build_id}", text, count=1, flags=re.M)
if n1 != 1 or n2 != 1:
    raise RuntimeError("PKGBUILD 缺少 _upstream_ver= 或 _build= 字段")
pb.write_text(text, encoding="utf-8")
PY
