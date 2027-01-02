# PlaidBox 工具箱卡片

在 PlaidBox「工具箱 → 自定义工坊」里检查、重连和恢复 AllPlay。只在 CN 2026.26.300.12、PlaidBox 2.10.0 的一台 Model Y 上用过。

| 按钮 | 作用 | 条件 |
| --- | --- | --- |
| 检查状态 | 逐项列出程序、图标、蓝牙、配对、热点、信道和画面，并给出结论和建议。只读 | 任何挡位 |
| 重新连接手机 | 关闭再打开「CarPlay 蓝牙」和热点，屏幕不重启 | P 挡 |
| 启动 / 恢复 | 启动 AllPlay。车机重启后先从保存的安装包恢复。中控屏会重启一次 | P 挡并拉起驻车制动 |

卡片不会开机自动运行。PlaidBox 读不到挡位时会当作 P 挡，所以启动前脚本会自己再检查一次。

## 安装

1. 在车机上建立 `/home/thirdparty/allplay`，权限 700。
2. 放入 `allplay_card.sh`，再把构建产物 `allplay-tesla-300.12.tar.gz` 放进去并改名为 `allplay.tar.gz`。压缩包里要有 `SHA256SUMS`，恢复时会逐个核对。
3. 在自定义工坊导入 `allplay-plaidbox-card.json`。

更新 AllPlay 后要同时更换 `allplay.tar.gz`，否则车机重启后会恢复成旧版本。

## 测试

`sh test_card.sh` 用假的车机命令和临时目录模拟各种状态，不会改动车机。电脑和车机自带的工具都要跑一遍，两边的 `timeout` 行为不同。
