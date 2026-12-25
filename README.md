# GkmI18n

> [!IMPORTANT]
> 本项目是由 [GkmSuite](https://github.com/yumiaomaio/GkmSuite) 维护的 **`chinosk/gkms-localify-dmm` & `chihya72/gkms-localify-dmm`** 的 **GkmSuite 兼容适配版**。
>
> - **仅保留上游汉化相关功能**（UI / 词库 / 主表 / ADV 剧情本地化、技能描述重排、语音气泡字幕、字体与贴图替换）。
> - **翻译数据使用上游同地址**，翻译能力随上游版本同步更新适配。

## 前置要求

- 已安装 [**GkmSuite 最新版本**](https://github.com/yumiaomaio/GkmSuite/releases)（游戏根目录已正确部署 `winmm.dll` / `version.dll` 与 `_GkmSuite/`）。

## 兼容性说明

> [!WARNING]
> **使用时请临时移除原版 `gkms-localify-dmm`**，避免与原版注入入口或 Hook 冲突导致汉化异常或游戏崩溃。

## 安装与使用

1. 前往 [Releases](https://github.com/yumiaomaio/GkmI18n/releases) 下载最新的 `GkmI18n-<version>.zip`。
2. **解压到游戏目录下的 `_GkmSuite/plugins/`**，确保最终目录结构如下：

```text
<游戏根目录>/
├── gakumas.exe
├── winmm.dll
└── _GkmSuite/
    └── plugins/
        └── gkms-localization/
            ├── gkms-localization.dll
            └── plugin.json
```

3. 启动游戏后，按 **`Ctrl + F11`** 打开 GkmSuite 插件面板：
   - 在面板中点击更新即可自动拉取上游同地址汉化词库与字体包。
   - 插件本体的后续版本更新由 GkmSuite 自动校验并在下次启动时生效，不会影响已有配置与词库。

> [!TIP]
> 详细安装说明与常见问题请查阅：[使用指南 (doc/USER_GUIDE.md)](doc/USER_GUIDE.md)。
