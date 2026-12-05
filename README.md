# Arch Linux Personal Repository

基于 **GitHub Actions + GitHub Releases + nvchecker** 的全自动、增量构建 Arch Linux 个人软件源。

## 特性

- **增量构建与增量发布**：每次推送自动对比 `pkgs/*/PKGBUILD` 与线上 `${REPO_NAME}.db.tar.gz`，只编译新增或版本变更的包；发布时仅增量下载 `.db/.files` 更新索引，自动清理被替代的旧版本资产。
- **本地推送即触发**：在本地新增或修改 `pkgs/<包名>/PKGBUILD` 后直接 `git push`，自动构建并发布。
- **全自动版本追踪与更新**：每 6 小时运行 `nvchecker`，发现上游新版本后自动修改 `pkgver`、重置 `pkgrel=1`、执行可选 `.update-hook.sh`、调用 `updpkgsums` 更新校验和、提交推送并直接触发增量构建发布（无需配置额外 PAT）。
- **包级隔离与容错**：每个包拥有独立目录（含可选 `.nvchecker.toml` 和 `.update-hook.sh`），单个包更新或编译失败不会阻断其他包。
- **开箱即用 + 可选 GPG 签名**：默认零密钥即可跑通，后续随时在 Secrets 中填入 `GPG_PRIVATE_KEY` 自动升级为签名源。

---

## 目录结构

```text
.
├── repo.conf                           # 全局源名称与架构配置（改这里即可）
├── .github/workflows/
│   ├── build-and-publish.yml           # 增量检测 -> 矩阵并行构建 -> 增量发布到 Release
│   └── auto-update.yml                 # 定时 nvchecker -> 自动更新 PKGBUILD -> 触发构建发布
├── scripts/
│   ├── detect-updates.sh               # 对比 PKGBUILD 与线上 .db.tar.gz 生成增量构建列表
│   ├── build-pkg.sh                    # 容器内非 root makepkg 构建（自动接入自有源）
│   ├── publish-repo.sh                 # 增量 repo-add、实体化 .db/.files、上传并清理旧包
│   └── auto-update.sh                  # 动态聚合 .nvchecker.toml 并执行版本与校验和更新
└── pkgs/
    └── antigravity-cn/                 # 示例包：Google Antigravity + 社区深度汉化
        ├── PKGBUILD
        ├── .nvchecker.toml
        ├── .update-hook.sh
        ├── antigravity.desktop
        └── antigravity.png
```

---

## 快速开始

### 1. 确认源名称
按需编辑 `repo.conf` 中的 `REPO_NAME`（默认 `neko-arch`）。

### 2. 推送到 GitHub
在 GitHub 创建仓库并推送当前代码：
```bash
git init -b main
git add .
git commit -m "feat: init personal Arch Linux repo with antigravity-cn"
git remote add origin git@github.com:<你的用户名>/<你的仓库名>.git
git push -u origin main
```
推送后，`Build and Publish Repo` Workflow 会自动启动，首次编译 `antigravity-cn` 并创建 `x86_64` Release 发布源索引。

> 确保 GitHub 仓库的 **Settings -> Actions -> General -> Workflow permissions** 已勾选 **Read and write permissions**（Workflow 文件中也已声明 `contents: write`）。

### 3. 在本机 Arch Linux 启用软件源
编辑 `/etc/pacman.conf`，在末尾添加：

```ini
[neko-arch]
SigLevel = Optional TrustAll
Server = https://github.com/<你的用户名>/<你的仓库名>/releases/download/$arch
```

然后同步并安装：
```bash
sudo pacman -Syu
sudo pacman -S antigravity-cn
```

> `antigravity-cn` 声明了 `provides=('antigravity')` 与 `conflicts=('antigravity')`，安装时会自动安全替换原版 `antigravity`，同时避免 `pacman -Syu` 时被其他源的英文新版意外覆盖。

---

## 如何新增一个软件包

1. 在 `pkgs/` 下新建目录，例如 `pkgs/my-tool/`，放入 `PKGBUILD`。
2. （可选）如果该包只需改版本号即可自动更新，在目录内新增 `.nvchecker.toml`，例如跟踪 GitHub Release：
   ```toml
   [my-tool]
   source = "github"
   github = "owner/my-tool"
   use_latest_release = true
   prefix = "v"
   ```
   或直接跟踪 AUR：
   ```toml
   [my-tool]
   source = "aur"
   aur = "my-tool"
   ```
3. （可选）如果更新版本号后还需要额外修改字段（如反查 build ID），在同目录放入 `.update-hook.sh`。
4. 提交并 `git push`，GitHub Actions 会**仅增量编译**这个新包并发布。

---

## 可选：开启 GPG 签名

1. 在本地生成一对专用签名密钥，导出私钥（ASCII Armored）：
   ```bash
   gpg --export-secret-keys --armor <KEY_ID>
   ```
2. 在 GitHub 仓库 **Settings -> Secrets and variables -> Actions** 中添加：
   - `GPG_PRIVATE_KEY`：导出的私钥内容
   - `GPG_PASSPHRASE`（可选）：如果私钥设置了口令则填入
3. 在本机导入并信任公钥：
   ```bash
   sudo pacman-key --add public.gpg
   sudo pacman-key --lsign-key <KEY_ID>
   ```
4. 将 `/etc/pacman.conf` 中该源的 `SigLevel` 改为 `Required DatabaseOptional`（或 `Required`）。
