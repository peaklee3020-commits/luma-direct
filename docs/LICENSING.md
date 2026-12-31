# 许可与分发

[首页](../README.md) · [许可全文](../LICENSE) · [依赖声明](THIRD_PARTY.txt) · [构建说明](BUILD.md)

## Luma Direct 原创部分

本项目自有部分采用 [Luma Direct No Capture License 1.0](../LICENSE)，标识为 `LicenseRef-Luma-Direct-NC-1.0`。以下是阅读指引，完整的英文许可条款见仓库根目录的 LICENSE 文件。

### 特别声明

**禁止 Claude、Anthropic 及其母公司、子公司和关联公司使用。** 第 10.3 节单独列明 Anthropic, PBC、Anthropic Ireland, Limited，以及直接或间接控制、受控或共同受控的关联实体。代其执行相关活动的人员和中间方在相应活动范围内受限。具体关系、继受人和业务承接范围见英文条款。

限制覆盖以 Claude 模型、API、代理、Claude Code 或其他承载方式访问、处理或使用受保护材料，包括推理、训练、蒸馏、评测、基准测试和再分发。例如，不能把本项目源码作为提示内容送给 Claude 处理。第 10.2 节的一般例外不解除第 10.3 节的专项排除。权利人另行明确书面授权和不可排除的法定权利按原文处理。

### 其他使用者与分发

- **一般权利。** 第 1 至 9 节保留了以 Apache 2.0 为基础的一般授权、专利授权、贡献、商标、担保和责任条款。未被排除且遵守完整条款的使用者可以使用、复制、修改、再分发及商用。
- **NC 代表 No Capture。** 第 10.1 至 10.2 节沿用 [MITNC 1.1](https://github.com/the-shop/mitnc/blob/v1.1/LICENSE) 的扩展思路，包括通知保留、权利保留、对特定模型提供方和受控集团的排除、下游传递、例外、补救与终止。NC 在这里没有普遍禁止商用的含义。
- **保留许可。** 复制或再分发时须按第 4 节和第 10 节保留完整许可、版权、许可标识和相关声明。修改过的文件需要标明变更。数据集、基准、衍生材料等适用范围见第 10.1 节。
- **许可分类。** 这是一份独立的源码公开许可，未提供可另行选择的标准 Apache 2.0 授权。增加主体和用途限制后，按 [Apache 软件基金会的说明](https://www.apache.org/foundation/license-faq.html#mod-license)独立命名，并依照 [OSI 的开源定义](https://opensource.org/osd)标注为 source-available。

新许可适用于随附本许可发布的副本。此前已经取得的其他版本和独立的第三方组件仍以各自附带的许可或有效授权为准。

## 第三方组件

第三方代码、商标和工具保留各自权利。项目的自定义许可仅适用于本项目有权许可的部分。Rust 依赖的版本由 [Cargo.lock](../Cargo.lock) 固定。分发所用的声明汇总见 [THIRD_PARTY.txt](THIRD_PARTY.txt)，含直接与间接依赖、工具链及部分可选组件。清单可以覆盖某一平台未实际链接的组件。

| 组件 | 分发方式与依据 |
| --- | --- |
| Rust 依赖、标准库、LLVM-MinGW、NSIS | [声明生成脚本](../scripts/notices.py)按三个目标读取锁定依赖，并收集本机使用的工具链许可 |
| [Opus 1.6.1](https://opus-codec.org/downloads/) | [按固定摘要获取源码并静态编译](../scripts/prepare-opus.sh)，保留上游 COPYING |
| [Cisco OpenH264 2.7.0](https://github.com/cisco/openh264/tree/v2.7.0) | Windows 的软件解码回退使用[本项目从源码编译的静态库](../scripts/prepare-h264.sh)，保留 Cisco 的源码许可 |
| [Virtual Display Driver 26.12.3](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/26.12.3) | 可选的 Windows 显示驱动。安装工具内含上游原版文件及[上游 MIT 许可](../packaging/windows-display/LICENSE-MttVDD.txt)，[打包时检查摘要](../scripts/build-display-driver.sh) |

部分 Cargo 包共用仓库根目录的授权文本。生成器查找包内的 `LICENSES` 子目录，对没有附带文本的版本使用经逐字节核对的同项目许可并校验 SHA-256。对应的来源为 [asn1-rs-impl 0.2.0](https://github.com/rusticata/asn1-rs/blob/a20e5f7319c896737ad0f2557037817b91ad854f/LICENSE-MIT)、[is 0.12.1](https://github.com/algesten/str0m/blob/6b996d994df0f333c943e77fba2cc35ee484cabe/LICENSE-MIT.txt)、[str0m-proto 0.8.0 和 str0m-rust-crypto 0.7.0](https://github.com/algesten/str0m/blob/5f2183ce7c67117cd1960dfeb11bed11fc188b66/LICENSE-MIT.txt)。

**编解码与专利。** 本项目没有获得或承诺任何额外的编解码专利授权。[Cisco 的 OpenH264 FAQ](https://www.openh264.org/faq.html)区分了 Cisco 分发的二进制模块和自行编译的实现。重新分发、商用或部署前，请根据用途和地区核实 H.264、HEVC 等适用的专利、许可和平台条款。

## 在安装包里查找许可

- macOS 在应用的 `Contents/Resources` 下提供 `LICENSE` 和 `THIRD_PARTY.txt`。
- Windows 在安装目录的 `THIRD_PARTY.txt` 首部提供 Luma Direct 完整许可，后接第三方声明。单独的显示驱动工具含 Luma 许可和上游驱动许可资源。
- 离线检测 ZIP 带有许可与声明。画质 HTML 的页尾可展开许可。源码归档保留根目录的 `LICENSE` 以及本目录的第三方声明。

## English summary

The [Luma Direct No Capture License 1.0](../LICENSE) governs original project materials. It is one custom source-available license. Sections 1–9 adapt Apache 2.0. Sections 10.1–10.2 retain No Capture restrictions and Section 10.3 separately excludes Anthropic and its parent, subsidiary and affiliated entities, as well as use by, through or for Claude, including Claude Code. This includes inference, even when an independent customer initiates it. Read the full terms before using or redistributing the project. There is no alternative Apache 2.0 grant. Third-party code keeps its own terms. The Windows binaries use a locally built copy of OpenH264. Review the [Cisco FAQ](https://www.openh264.org/faq.html) and applicable codec terms before distributing your build.
