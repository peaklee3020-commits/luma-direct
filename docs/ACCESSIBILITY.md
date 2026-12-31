# 无障碍使用说明 · Accessibility

我们希望用户能用键盘完成常用操作，在不同大小的屏幕上阅读说明，并清楚知道自己正在控制哪台设备。以下内容以 0.4.16 为基准。

## 可用的操作

- **原生客户端**。远控窗口中用 F11 切换全屏，F6 查看原始像素，F7 切换远端输入法。键盘将功能键用于亮度或音量时，可能需要同时按 Fn。详见[快捷键和鼠标](GUIDE.zh-CN.md#快捷键和鼠标)。
- **手机浏览器**。双指捏合缩放，双指滑动滚动。工具栏提供左右键、滚轮和虚拟键盘。详见[浏览器操作](GUIDE.zh-CN.md#在浏览器里操作桌面)。
- **文档网站**。按 Tab 可找到「跳到正文」。用 Ctrl+K、⌘K 或斜杠打开搜索，方向键选择结果，回车打开，Esc 关闭。窄屏下可以展开文档导航，宽表格可以单独横向滚动。

## 已知边界

远程画面以图像传输。控制端的读屏软件不能直接从视频帧取得远端窗口的控件名称、角色或焦点结构。若依赖语音反馈，可先在远端启用读屏工具，再测试当前会话能否传送所需的系统声音。请留意周围人员可能听到的隐私内容。

缩放会改变可见范围。锁屏、安全桌面或系统暂停采集时，一些输入和画面可能不可用。尚未全面验证读屏软件、全键盘导航、高对比度模式与所有辅助设备的组合。当前版本未声明通过完整的 WCAG 符合性评估。

## 反馈使用障碍

请[提交无障碍反馈](https://github.com/peaklee3020-commits/luma-direct/issues/new?template=bug_report.yml&labels=accessibility&title=%5BAccessibility%5D%20)，说明系统、使用端、可选的辅助技术、预期操作和实际遇到的障碍。文字描述即可，无需提供医疗信息、截图、设备地址或访问凭据。涉及越权或信息泄露时，请按[安全说明](../SECURITY.md#报告安全问题)私下报告。

## English

In native sessions, F11 toggles full screen, F6 shows original pixels and F7 changes the remote input source. On the documentation site, Tab reaches the skip link. Use Ctrl+K, Command+K or / to search, arrow keys to choose a result, Enter to open it and Escape to close search.

A video stream does not convey the remote accessibility tree to a local screen reader. Assistive technology combinations have not been exhaustively tested. No full WCAG conformance claim is made. [Report a barrier](https://github.com/peaklee3020-commits/luma-direct/issues/new?template=bug_report.yml&labels=accessibility) with the platform, task, expected result and what happened. Please omit sensitive personal details, addresses and credentials.
