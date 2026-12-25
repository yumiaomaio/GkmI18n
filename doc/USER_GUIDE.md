# GkmI18n 使用指南

## 1. 安装

> [!WARNING]
> 安装前请先确认已部署最新版 [GkmSuite](https://github.com/yumiaomaio/GkmSuite/releases)，并**临时移除原版 `gkms-localify-dmm`**，避免冲突。

将 `GkmI18n-<version>.zip` 解压到游戏根目录的 `_GkmSuite/plugins/` 下，目录结构如下：

```text
<游戏根目录>/_GkmSuite/plugins/gkms-localization/
├── gkms-localization.dll    # 汉化插件本体
├── plugin.json              # 插件清单（请勿手动修改）
├── config.json              # 首次运行自动生成的配置
├── gkms-localization.log    # 汉化插件日志
├── local-files.zip          # 汉化词库包（在面板内点击更新后自动下载）
├── local-files/             # 字体资源目录
├── texture2d/               # 可选：汉化贴图包
└── overrides/               # 可选：手动放入自改翻译文件，更新词库时不会被覆盖
```

## 2. 快捷键与面板

- **`Ctrl + F11`**：打开 / 关闭 GkmSuite 插件面板（汉化设置与更新）。
- **`Ctrl + F12`**：打开 / 关闭 GkmSuite 主体设置面板（横屏、画质、录制等）。

在 `Ctrl + F11` 面板中可以：
- 开关汉化总开关、字体替换、词库 / 主表 / 剧情翻译、技能描述排版优化等；
- 开关语音气泡字幕与 2D 贴图替换；
- 查看当前词库 / 贴图版本，一键下载或更新汉化数据；
- 点击右上角 **`i`** 查看插件信息与手动检查插件本体更新。

## 3. 自动更新

- **插件本体**：由 GkmSuite 在后台自动检测并下载新版本，下次启动游戏时自动生效，不会清空你的配置与汉化数据。
- **汉化词库与贴图**：在 `Ctrl + F11` 面板内点击更新即可从上游同地址拉取最新数据。

## 4. 常见问题

### 按 `Ctrl + F11` 看不到汉化插件
1. 确认路径为 `<游戏根目录>/_GkmSuite/plugins/gkms-localization/gkms-localization.dll`，且同目录有 `plugin.json`。
2. 确认已更新至最新版 GkmSuite，并检查 `_GkmSuite/gkmhook.log` 是否有报错或版本不兼容提示。

### 游戏内仍是日文 / 部分文本未翻译
1. 打开 `Ctrl + F11` 确认汉化总开关已开启，且已点击下载过汉化词库。
2. 新活动或新卡面需等待上游词库更新后，在面板中重新点击更新词库。

### 反馈问题
提交 Issue 时请一并附上以下两个日志文件：
- `<游戏根目录>/_GkmSuite/plugins/gkms-localization/gkms-localization.log`
- `<游戏根目录>/_GkmSuite/gkmhook.log`
