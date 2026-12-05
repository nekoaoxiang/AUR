# Arch Linux Personal Repository (`neko-arch`)

基于 **GitHub Actions + GitHub Releases + nvchecker** 的全自动、增量构建 Arch Linux 个人软件源，采用 **双分支隔离架构**（`main` 基建分支 + `packages` 纯软件包分支）。

## 特性

- **双分支解耦**：
  - `main` 分支仅存放配置、构建/发布脚本与完整 Workflow，记录纯净的基建变更历史。
  - `packages` 孤立分支仅存放各软件包目录（`PKGBUILD`、`.nvchecker.toml`、`.update-hook.sh` 等）和一个 15 行薄触发器，bot 自动更新只提交到此分支，绝不污染 `main`。
- **增量构建与增量发布**：每次推送到 `packages` 分支自动对比所有 `PKGBUILD` 与线上 `${REPO_NAME}.db.tar.gz`，仅编译新增或版本变更的包；发布时仅增量更新 `.db/.files` 并自动清理被替代的旧版本资产，且支持按需清理已删除的孤儿包（`prune_removed`）。
- **定时全自动更新**：每天北京时间 **06:00 与 18:00**（UTC `22:00` 与 `10:00`）运行 `nvchecker`，发现上游新版后自动更新 `pkgver`、`pkgrel=1`、执行可选 `.update-hook.sh`、调用 `updpkgsums`、提交至 `packages` 分支并直连触发增量构建发布（无需配置额外 PAT）；单包失败自动隔离并发送告警，不影响其余包正常发布。
- **自动解析源内跨包依赖**：`build-pkg.sh` 自动接入已发布的自有源；若某依赖尚未首次发布到线上但存在于 `packages` 分支（如 `waywallen` 依赖 `lito-bin`），会在容器内自动先构建并安装该前置包。
- **开箱即用 + 可选 GPG 签名**：默认零密钥即可跑通，后续随时在 Secrets 中填入 `GPG_PRIVATE_KEY` 自动升级为签名源。

---

## 打包原则

1. **优先复用系统依赖，禁止重复捆绑**：凡是 Arch Linux 官方仓库或本源已经提供的运行库、解释器与工具（如 Qt6、FFmpeg、SQLite、OpenSSL、zstd、Lua、Vulkan 等），一律通过 `depends` / `makedepends` / `optdepends` 声明依赖，不捆绑进单个软件包中（如 `waywallen` 从源码原生构建，替代捆绑全套运行库的上游 AppImage）。
2. **独立组件与工具链拆包维护**：非官方仓库提供的构建工具或可选桌面后端（如 `lito-bin`、`waywallen-display` 及其 Plasma/GNOME 子包）独立拆分为单独的包目录维护，由用户按需组合安装。
3. **仅在闭源二进制无源码时使用上游预编译包**：如 `antigravity-cn`（Google 官方闭源 Electron 应用），仅打包必要运行时并尽量声明系统库依赖。

---

## 分支与目录结构

### `main` 分支（基建与工作流）
```text
.
├── repo.conf                           # 全局源名称、架构与分支配置
├── .github/workflows/
│   ├── build-and-publish.yml           # 增量检测 -> 矩阵并行构建 -> 增量发布到 Release
│   └── auto-update.yml                 # 每天 06:00/18:00 (UTC+8) 自动检查更新并推送至 packages
└── scripts/
    ├── detect-updates.sh               # 对比 PKGBUILD 与线上 .db.tar.gz 生成增量构建列表
    ├── build-pkg.sh                    # 容器内非 root makepkg 构建（多核优化 + 源内跨包依赖）
    ├── publish-repo.sh                 # 增量 repo-add、实体化 .db/.files、上传并清理旧/孤儿包
    └── auto-update.sh                  # 动态聚合 .nvchecker.toml 并执行版本与校验和更新
```

### `packages` 分支（软件包配方）
```text
.
├── .github/workflows/
│   └── build.yml                       # 极简触发器：push 后调用 main 分支的 build-and-publish.yml
├── antigravity-cn/                     # Google Antigravity + 社区深度汉化
├── clevo-ec-dkms/                      # 蓝天/七彩虹笔记本 EC DKMS 内核驱动与用户态工具
├── lito-bin/                           # Lito C++ 构建工具（waywallen 构建依赖）
├── open-wallpaper-engine/              # Wallpaper Engine 场景/网页渲染插件（链接系统 FFmpeg/CEF）
├── waywallen/                          # Waywallen 壁纸管理器（原生源码构建，非 AppImage）
└── waywallen-display/                  # Waywallen 桌面集成（layer-shell / Plasma 6 / GNOME）
```

---

## 本机 Arch Linux 启用软件源

编辑 `/etc/pacman.conf`，在末尾添加：

```ini
[neko-arch]
SigLevel = Optional TrustAll
Server = https://github.com/nekoaoxiang/AUR/releases/download/$arch
```

然后同步并按需安装：
```bash
sudo pacman -Syu
sudo pacman -S antigravity-cn
sudo pacman -S clevo-ec-dkms
sudo pacman -S waywallen waywallen-display open-wallpaper-engine # 如需 KDE/GNOME 可选装 plasma-wallpaper-waywallen 或 gnome-shell-extension-waywallen
```

---

## 日常维护方式

### 推荐：使用 `git worktree` 同时编辑两个分支（无需频繁切换）
在仓库根目录（`main` 分支）执行一次：
```bash
git worktree add pkgs packages
```
此后：
- 修改脚本 / Workflow：直接在当前目录提交并 `git push origin main`。
- 新增 / 修改软件包：直接编辑 `pkgs/<包名>/`，进入 `cd pkgs` 提交并 `git push origin packages`，即刻触发增量构建发布（`pkgs/` 已在 `main` 的 `.gitignore` 中忽略，互不干扰）。

### 如何新增一个软件包
1. 在 `packages` 分支根目录新建目录（如 `my-tool/`），放入 `PKGBUILD`。
2. （可选）新增 `.nvchecker.toml` 开启每天两次的自动更新，例如跟踪 GitHub Release：
   ```toml
   [my-tool]
   source = "github"
   github = "owner/my-tool"
   use_latest_release = true
   prefix = "v"
   ```
   或跟踪 AUR：
   ```toml
   [my-tool]
   source = "aur"
   aur = "my-tool"
   ```
3. （可选）若更新版本号后还需更新其他变量（如反查 build ID 或同步 lockfile），在同目录放入 `.update-hook.sh`。
4. 提交并 `git push origin packages`，Actions 会**仅增量编译**这个新包并发布。

### 如何下架/删除一个软件包
1. 在 `packages` 分支删除对应目录并 `git push origin packages`。
2. 在 GitHub Actions 中手动触发 `main` 分支的 **Build and Publish Repo**，勾选 **`prune_removed`** 即可自动从源索引与 Release 中清理对应包。

---

## 可选：开启 GPG 签名

1. 在本地生成专用签名密钥并导出私钥（ASCII Armored）：
   ```bash
   gpg --export-secret-keys --armor <KEY_ID>
   ```
2. 在 GitHub 仓库 **Settings -> Secrets and variables -> Actions** 添加：
   - `GPG_PRIVATE_KEY`：导出的私钥内容
   - `GPG_PASSPHRASE`（可选）：若私钥设置了口令则填入
3. 在本机导入并信任公钥：
   ```bash
   sudo pacman-key --add public.gpg
   sudo pacman-key --lsign-key <KEY_ID>
   ```
4. 将 `/etc/pacman.conf` 中该源的 `SigLevel` 改为 `Required DatabaseOptional`（或 `Required`）。
