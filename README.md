# Phono Fcitx5 addon

Phono 是 Linux 上的 Fcitx5 中文输入法，并提供实验性 macOS ARM64 分发，提供「Phono - 拼音输入」和「Phono - 双拼输入」。它结合 Phono 模型的整句候选与 libime 词典候选，根据上文生成中文，并支持逐词选择。

Phono is a Chinese input method for Fcitx5 on Linux, with experimental macOS ARM64 distribution, with “Phono - Pinyin Input” and “Phono - Shuangpin Input”. It combines sentence candidates from the Phono model with libime dictionary candidates, using preceding text to generate Chinese and supporting word-by-word selection.

## 安装 / Installation

从 [GitHub Releases](https://github.com/phono-project/phono-fcitx5-addon/releases) 下载对应发行版的 **x86-64 或实验性 aarch64（ARM64）二进制包**。测试包位于 [Actions](https://github.com/phono-project/phono-fcitx5-addon/actions/workflows/build-packages.yml) 成功运行的 `phono-fcitx5-addon-<arch>-<version>-<platform>` artifact 中，下载后先解压。

Download an **x86-64 or experimental aarch64 (ARM64) binary package** for your distribution from [GitHub Releases](https://github.com/phono-project/phono-fcitx5-addon/releases). Test builds are available in the `phono-fcitx5-addon-<arch>-<version>-<platform>` artifacts of successful [Actions runs](https://github.com/phono-project/phono-fcitx5-addon/actions/workflows/build-packages.yml); extract the downloaded artifact first.

| 发行版 / Distribution | Actions artifact | 安装命令 / Install command |
| --- | --- | --- |
| Ubuntu 24.04 | `phono-fcitx5-addon-x86_64-<version>-ubuntu2404` | `sudo apt install ./phono-fcitx5-addon-x86_64-*.deb` |
| Debian 13 | `phono-fcitx5-addon-x86_64-<version>-debian13` | `sudo apt install ./phono-fcitx5-addon-x86_64-*.deb` |
| Fedora 43 | `phono-fcitx5-addon-x86_64-<version>-fedora43` | `sudo dnf install ./phono-fcitx5-addon-x86_64-*.rpm` |
| openSUSE Tumbleweed | `phono-fcitx5-addon-x86_64-<version>-opensuse-tumbleweed` | `sudo zypper install ./phono-fcitx5-addon-x86_64-*.rpm` |
| Arch Linux | `phono-fcitx5-addon-x86_64-<version>-arch` | `sudo pacman -U ./phono-fcitx5-addon-x86_64-*.pkg.tar.zst` |

ARM64 用户将表中包名的 `x86_64` 换成 `aarch64`；Arch 对应社区 Arch Linux ARM。所有 Linux ARM64 分发目前均为实验性。

For ARM64, replace `x86_64` in the table with `aarch64`; Arch targets community Arch Linux ARM. All Linux ARM64 distributions are experimental.

包名格式为 `phono-fcitx5-addon-<arch>-<version>-<platform>.<ext>`，例如 `phono-fcitx5-addon-x86_64-0.1.0-fedora43.rpm`。Actions artifact 使用同一名称，不带扩展名；`<version>` 为实际版本号。

Package filenames follow `phono-fcitx5-addon-<arch>-<version>-<platform>.<ext>`, for example `phono-fcitx5-addon-x86_64-0.1.0-fedora43.rpm`. Actions artifacts use the same name without an extension; replace `<version>` with the actual version.

在下载目录运行对应命令。即使扩展名相同，也应选择为当前发行版构建的包。安装包包含私有的 phono-core 运行库及许可证，模型需单独下载；所用 core 版本、上游提交与 SDK 摘要固定在 [ci/core-sdk.json](ci/core-sdk.json)。

Run the corresponding command in the download directory. Choose the package built for your distribution, even when another package has the same extension. Packages include a private phono-core runtime and its licenses; download the model separately. The core version, upstream commit, and SDK digests are pinned in [ci/core-sdk.json](ci/core-sdk.json).

macOS ARM64 用户请参阅[实验性 macOS 安装说明](docs/macos.md)，使用 `.tar.bz2` 插件归档。

For macOS ARM64, follow the [experimental macOS installation guide](docs/macos.md) using the `.tar.bz2` plugin archive.

### 下载模型并启用 / Download a model and enable Phono

1. 从 [ModelScope](https://modelscope.cn/models/afirelily/Phono-P2C) 或 [Hugging Face](https://huggingface.co/afirelily/Phono-P2C) 下载下列两个包，使用支持 ZIP/Zstandard 的工具分别解压到独立目录。旧版 v2.2 模型需继续使用旧版插件。

   Download both packages from either mirror above and extract each into its own directory with a ZIP/Zstandard-capable tool. Keep the previous addon for v2.2 models.

   - 模型 / Model (3.0) — `models/phono-model-beta01-rvq96-3.zip`
   - 基础词典 / Base dictionary (1.0) — `dictionaries/phono-dict-base-v3-3.zip`

2. 重新启动 Fcitx5，打开桌面的 Fcitx5 配置工具，添加「Phono - 拼音输入」或「Phono - 双拼输入」。KDE Wayland 下建议注销并重新登录。

   Restart Fcitx5, open your desktop’s Fcitx5 configuration tool, and add “Phono - Pinyin Input” or “Phono - Shuangpin Input”. On KDE Wayland, logging out and back in is recommended.

3. 在 Phono 配置中填写「模型包目录」，并将基础词典目录加入「词典包目录列表」。每个目录的根部都应包含 `manifest.json`。可添加多个兼容词典，也可留空列表关闭静态召回。模型候选数默认为 3，可调范围为 1–256。模型或词典加载失败时保留传统候选。

   Set “Model package directory” and add the base dictionary under “Dictionary package directories”. Each directory must directly contain `manifest.json`. Add more compatible dictionaries or leave the list empty to disable static retrieval. Model beam size defaults to 3 and accepts 1–256. Traditional candidates remain available if loading fails.

Linux 上的 Phono 配置通常保存在 `~/.config/fcitx5/conf/phono.conf`，用户词典和历史在 `~/.local/share/fcitx5/phono/`；设置了 `XDG_CONFIG_HOME` 或 `XDG_DATA_HOME` 时使用对应目录。模型目录由用户选择，不属于这些配置目录，也不会随安装包更新。

On Linux, Phono settings normally live in `~/.config/fcitx5/conf/phono.conf`, with the user dictionary and history under `~/.local/share/fcitx5/phono/`. `XDG_CONFIG_HOME` and `XDG_DATA_HOME` override these locations. The model directory is selected by the user, is separate from these settings, and is not replaced by package updates.

## 使用 / Usage

「显示预编辑框」默认关闭，不在应用输入框中显示尚未提交的文字；候选窗仍显示拼音。开启后，支持内嵌预编辑的应用会在输入框中显示预编辑文本，拼音不再重复显示在候选窗；不支持的应用仍在候选窗中显示拼音。

“Show preedit” is disabled by default, hiding uncommitted text in the application input field while keeping pinyin in the candidate window. When enabled, applications that support embedded preedit display the text in the input field instead of duplicating the pinyin in the candidate window; other applications continue to show it in the candidate window.

「屏蔽鼠标选择候选」默认关闭。开启后，鼠标点击候选不会上屏或改变组合区；数字键、Space、Enter 和键盘候选导航不受影响。

“Block mouse candidate selection” is disabled by default. When enabled, clicking a candidate does not commit it or change the composition; number keys, Space, Enter, and keyboard candidate navigation remain available.

输入拼音后先显示传统候选，模型结果就绪后合并。默认权重为模型 100、用户词 40、英文 20、传统词典 0。相同上屏文本且消耗相同输入的候选按来源累加权重，同分时依次比较用户词频序、模型序、英文序及传统词典序。翻页或移动光标时冻结列表。

Traditional candidates appear first while the model runs. Default weights are 100 for model results, 40 for user words, 20 for English and 0 for the traditional dictionary. Matches with identical committed text and input consumption combine their source weights. Ties follow user frequency, model, English and traditional order. Navigation freezes the list.

拆词时，模型默认将已选文字接在上文之后，只为剩余拼音生成候选。选择模型候选后，整句一次上屏。关闭「拆词时继续使用模型」可逐词使用词典候选。拼音光标位于中间时仍只使用词典。

By default, the model uses the selected prefix as additional context and generates candidates for the remaining pinyin. Selecting a model completion commits the whole phrase once. Turn off “Use the model during segmentation” for dictionary-only segmentation. Editing in the middle still uses dictionary candidates.

| 按键 / Key | 操作 / Action |
| --- | --- |
| 数字键 / Number keys | 选择对应候选<br>Select the corresponding candidate |
| Space | 确认当前候选<br>Confirm the current candidate |
| `=`、`+`、Tab、PageDown | 下一页<br>Next page |
| `-`、`_`、Shift+Tab、PageUp | 上一页<br>Previous page |
| ↑ / ↓ | 移动候选光标<br>Move the candidate cursor |
| ← / →、Home / End | 移动拼音光标<br>Move the pinyin cursor |
| Backspace / Delete | 删除拼音<br>Delete pinyin |
| Delete（高亮用户词时） | 删除该用户词并重新生成候选<br>Forget the highlighted user word and regenerate candidates |
| Enter | 提交已选文字及剩余原始输入<br>Commit selected text and the remaining raw input |
| Escape | 取消当前输入<br>Cancel the composition |

双拼支持自然码、微软、紫光、智能 ABC、中文之星、拼音加加和小鹤，按所选方案转换音节，不自动猜测或纠正误键。无法组成合法双拼的两键会拆开，保留可识别的音节或简拼；无法识别的字符按「非法输入」配置处理：默认原样保留，也可选择以删除线标出并在提交时去除。

Shuangpin supports Natural Code, Microsoft, Purple Light, Smart ABC, Chinese Star, Pinyin Jiajia, and Xiaohe. It converts syllables using the selected scheme without guessing or correcting mistyped keys. Invalid two-key pairs are split to retain recognizable syllables or initials. Unrecognized characters follow the “Invalid input” setting: pass through unchanged by default, or show struck-out text that is removed on commit.

中文标点和全角字符通过 Fcitx5 的原生功能处理。开启词典选词学习时，「将拆词完成的整句加入用户词典」默认开启。用模型补全也可学习读音明确的整句。直接选择整句模型候选、或在等待模型时选择了任意一段，都只上屏、不学习。翻页或移动候选光标不会改变当前列表的学习资格。

Chinese punctuation and full-width characters use native Fcitx5 features. With dictionary learning enabled, “Learn phrases completed during segmentation” defaults to on. A model completion can finish a learned phrase when its reading is known. Direct model selections and phrases containing any selection made while waiting for the model commit without learning. Paging and cursor navigation preserve the displayed list’s learning eligibility.

### 用户词 / User words

首次使用时将 `learning.json`（缺失时读取旧 `user.dict`）迁移到同目录的 `user.sqlite3`，保留原文件。升级时沿用旧版显式排序偏好。关闭用户词召回会停止学习，保留记录。仅规则模式使用 libime，仅模型模式使用编码索引，混合模式默认同时使用两者。关闭选词学习仍可召回已有词条。高亮规则命中的用户词按 Delete 只删除用户记录，即使该词也来自模型。

On first use, Phono imports `learning.json` or the older `user.dict` into `user.sqlite3` in the same directory, leaving the original untouched. Explicit legacy ordering preferences carry over. Disabled mode stops learning and recall without erasing records. Rules only uses libime, Model only uses the encoded index, and Hybrid (default) uses both. Turning off learning still permits recall. Delete removes a highlighted rule match from the user lexicon even when the model also predicted it.

规则候选立即更新，词库更改由工作线程依次保存。保存失败会提示并恢复该词最后成功保存的状态。正常退出会等待保存完成，异常退出可能丢失尚未写入的更改。

Rule candidates update immediately. The worker saves edits in order. If a write fails, Phono reports the error and restores the last saved state for that entry. Normal shutdown waits for pending writes. A crash can lose unsaved edits.

首次模型推理时绑定词库。切换到不兼容的模型后自动重新编码，期间仍可用规则召回。输入面板显示编码进度，重新打开配置可查看最新计数，勾选「暂停用户词编码」可中断，取消勾选后续编。无法编码的记录保留原文和读音。字音数量不对应等无法加入 libime 的记录可用完整拼音精确匹配，例如 `ai'zhu'shou` 输入 `aizhushou` 选出「AI助手」。不自动推测字母读音。RVQ96 的输出字表不含 ASCII 字母和数字，即使编码成功，也需要规则召回来输入原样混排的词。

The first model request binds the lexicon. Switching to an incompatible model triggers background re-encoding while rule matches remain available. The candidate panel shows progress. Reopen settings to see updated counts or toggle “Pause user word encoding” to stop and resume. Unsupported entries retain their text and readings. Records that cannot enter libime, such as mismatched syllable and character counts, support exact full-pinyin lookup. For example, type `aizhushou` for “AI助手” stored with `ai'zhu'shou`. Letter pronunciations are never guessed. RVQ96 cannot output ASCII letters or digits, so mixed words need rule recall even if encoding succeeds.

英文模式切换会提交已选文字和剩余原文。离线英文匹配默认要求输入和候选均至少 6 个字母，最大编辑距离为 1。详见[英文词典](docs/english.md)。

Switching to English commits selected text and remaining raw input. Offline English matching defaults to at least six letters in both input and candidate, with edit distance up to one. See the [English dictionary guide](docs/english.md).

## 上文与隐私 / Context and privacy

Phono 优先读取应用提供的光标前文本，以生成符合上文的候选；可在配置中关闭「使用应用提供的上文」或调整读取字符数。应用不提供有效上文时，只使用当前输入上下文中连续提交的历史。

Phono prefers text before the cursor supplied by the application to generate context-aware candidates. You can disable “Use surrounding text from applications” or change the character limit in settings. When the application provides no valid surrounding text, Phono uses the history of consecutive commits in the current input context.

部分应用不报告鼠标移动后的光标位置，Phono 因而无法获取新位置的上文，候选可能与实际内容不符。密码及敏感输入框中禁用模型推理、上文记录和词典学习。诊断日志不记录输入文本。

Some applications do not report the cursor position after mouse navigation, so Phono cannot obtain the preceding text at the new position and candidates may reflect stale context. Model inference, context recording, and dictionary learning are disabled in password and sensitive fields. Diagnostic logs do not record input text.

## 卸载 / Uninstallation

使用对应包管理器卸载 `fcitx5-phono`：

Remove `fcitx5-phono` with your distribution’s package manager:

```sh
sudo apt remove fcitx5-phono       # Ubuntu / Debian
sudo dnf remove fcitx5-phono       # Fedora
sudo zypper remove fcitx5-phono    # openSUSE
sudo pacman -R fcitx5-phono        # Arch Linux
```

卸载后重新启动 Fcitx5。模型、个人配置和用户词典会保留。

Restart Fcitx5 after removal. Models, personal settings, and the user dictionary are retained.

## 开发 / Development

本地构建需要 Linux、Pixi ≥ 0.81、支持 C++20 的宿主编译器、与宿主匹配的 Fcitx5 ≥ 5.1.7 / libime ≥ 1.1.5 开发包，以及 Fcitx5 标点、全角模块。本仓库独立构建，使用 `ci/core-sdk.json` 固定的 phono-core Release SDK，不需要 core 源码或相邻仓库。

Local builds require Linux, Pixi ≥ 0.81, a host compiler with C++20 support, Fcitx5 ≥ 5.1.7 / libime ≥ 1.1.5 development packages matching the host, and the Fcitx5 punctuation and full-width modules. This repository builds independently against the phono-core Release SDK pinned in `ci/core-sdk.json`, without core sources or adjacent repositories.

在本项目目录执行：

Run these commands in this project’s directory:

```sh
pixi install --locked
pixi run fetch-core
pixi run test
# 使用显式模型目录验证推理 / Test inference with an explicit model directory
PHONO_TEST_MODEL_DIR=/absolute/path/to/model PHONO_TEST_DICTIONARY_DIR=/absolute/path/to/base pixi run test
```

SDK 下载到 `.sdk/phono-core`，下载程序校验 SDK 的 SHA-256、版本、构建提交、库摘要与架构。测试的配置和用户词典写入构建目录内的隔离环境，日常测试无需模型。使用其他已安装 SDK 时可执行 `PHONO_SDK_PREFIX=/absolute/path/to/sdk pixi run test`；直接调用 CMake 时使用 `-DPHONO_SDK_PREFIX=...` 或 `CMAKE_PREFIX_PATH`。

The SDK is downloaded to `.sdk/phono-core`. The downloader verifies the SDK SHA-256, version, source commit, library digest, and architecture. Tests write settings and user dictionaries to isolated environments inside the build directory; routine tests need no model. To use another installed SDK, run `PHONO_SDK_PREFIX=/absolute/path/to/sdk pixi run test`. Direct CMake builds accept `-DPHONO_SDK_PREFIX=...` or `CMAKE_PREFIX_PATH`.

显式本地覆盖仍支持 `PHONO_CORE_INCLUDE_DIR`、`PHONO_CORE_LIBRARY` 和打包所需的 `PHONO_CORE_LICENSE_ROOT`，通过 `tools/configure.py` 的 `-D` 参数传入。二进制包构建、Release 规则和安装验证见 [CI 文档](docs/ci.md)。贡献代码前请运行适合改动的测试；涉及发行版打包时，可手动运行完整矩阵。

Explicit local overrides still accept `PHONO_CORE_INCLUDE_DIR`, `PHONO_CORE_LIBRARY`, and `PHONO_CORE_LICENSE_ROOT` for packaging, passed as `-D` arguments to `tools/configure.py`. See the [CI documentation](docs/ci.md) for package builds, Release rules, and installation checks. Run tests relevant to your contribution; packaging changes can be checked with a manual full-matrix run.

## 许可证 / License

本项目使用 [Apache License 2.0](LICENSE)。

This project is licensed under the [Apache License 2.0](LICENSE).
