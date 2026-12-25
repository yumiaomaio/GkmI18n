# 打包工程说明 (`packaging/`)

用于一键构建 `gkms-localization.dll`（Release）、生成可直接解压安装也可供 GkmSuite 自动更新器消费的发行包 `GkmI18n-<version>.zip`，并支持自动同步公开源码与更新仓库根目录的 `manifest.json`。

## 输出产物（位于 `packaging/dist/`，不进 Git）

1. **`GkmI18n-<version>.zip`**（单一顶层目录封装，**安装与自动更新通用**）

```text
gkms-localization/
├── gkms-localization.dll
├── plugin.json
├── LICENSE
└── README.txt
```

- **新用户手动安装**：直接解压至 `<游戏根目录>/_GkmSuite/plugins/` 即可得到 `_GkmSuite/plugins/gkms-localization/...`。
- **老用户静默自更新**：GkmSuite `PluginUpdater` 下载同一个 zip 并校验 SHA-256 后，会自动识别并剥离顶层 `gkms-localization/` 目录，将新文件原子覆盖到插件目录中（保留用户的 `config.json`、`local-files.zip`、`overrides/` 等数据）。

2. **`GkmI18n-<version>.zip.sha256`**（对应的 SHA-256 校验值文本文件）

## 使用方法

```powershell
# 1. 构建 Release DLL 并打包（自动查找 plugin/ 或同级 ../GkmI18n_internal/）
python packaging\pack.py --version 2.0.0

# 2. 构建、运行全部 CTest、打包，并自动把 version/urls/sha256 写入 manifest.json
python packaging\pack.py --version 2.0.0 --with-tests --update-manifest

# 3. 复用已编译好的 gkms-localization.dll 与 plugin.json，仅重新打包
python packaging\pack.py --version 2.0.0 --skip-build

# 4. 从同级私有开发仓 ../GkmI18n_internal 同步公开源码到 plugin/ 及 abi.h 到 sdk/
python packaging\pack.py --sync-source --skip-build --version 2.0.0
```

## 常用参数

| 参数 | 说明 |
| --- | --- |
| `--version <ver>` | 发布版本号（如 `2.0.0`），会写入 `plugin.json`、zip 文件名及 `manifest.json` |
| `--source-dir <dir>` | 手动指定插件源码目录（默认优先 `GkmI18n/plugin/`，其次 `../GkmI18n_internal/`） |
| `--sdk-include-dir <dir>` | 手动指定包含 `gkm_plugin/abi.h` 的目录 |
| `--nlohmann-include-dir <dir>` | 手动指定包含 `nlohmann/json.hpp` 的目录 |
| `--manifest-url <url>` | 写入 `plugin.json` 的远程清单 URL（默认指向本仓库 `main/manifest.json`） |
| `--with-tests` | 构建并运行 `ctest` 全量测试，通过后才打包 |
| `--skip-build` | 跳过 CMake 编译，复用已存在的 Release 产物 |
| `--update-manifest` | 自动更新仓库根目录 `manifest.json`（填充 `version`、`sha256`、`urls` 并置 `"enabled": true`） |
| `--mirror-url <url>` | 追加备用下载镜像 URL（可重复传入，与 `--update-manifest` 配合使用） |
| `--sync-source` | 将 `../GkmI18n_internal` 的源码镜像同步到 `plugin/`，并将 `abi.h` 同步到 `sdk/` |
