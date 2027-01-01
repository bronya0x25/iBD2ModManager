<p align="center"><a href="README.md">English</a> · <a href="README.ko.md">한국어</a> · <a href="README.ja.md">日本語</a> · <b>简体中文</b> · <a href="README.zh-Hant.md">繁體中文</a></p>

<p align="center">
  <img src="assets/mockup-mods.png" alt="模组" width="180">
  <img src="assets/mockup-import.png" alt="导入模组" width="180">
  <img src="assets/mockup-characters.png" alt="角色" width="180">
  <br>
  <img src="assets/mockup-preview.png" alt="模组的实时预览" width="180">
  <img src="assets/mockup-settings.png" alt="设置" width="180">
</p>

**在 iPhone、iPad 和 Mac（通过 PlayCover）上畅玩《棕色尘埃2》模组。** 你在 PC/安卓上喜爱的每一个模组，都能在你的苹果设备上开箱即用！iBD2ModManager 负责加载这些模组，并通过一个功能丰富的游戏内模组管理器帮你轻松管理。它专为苹果设备打造，即使装了几百个模组，游戏依然流畅。

永久免费。无需越狱。完全在本地运行。不会碰你的账号、游戏进度或购买内容：模组只会改变角色在你屏幕上的样子。

## 功能亮点

* **PC 模组，拿来就能用。** 为 BrownDustX（PC 端模组加载器）制作的模组可以直接使用。把电脑上的整个 `mods/` 文件夹原样搬到手机上，就可以开玩了！
* **功能丰富的模组管理器。** 按角色浏览模组，在同一角色的多个模组之间切换，预览效果，还能轻松处理重复和出错的模组。
* **为苹果设备打造。** 纹理会被高效压缩成游戏原生格式并缓存起来。配合自适应内存管理，原画质的 PC 模组也能在你的苹果设备上瞬间加载。
* **游戏中随时切换模组。** 随时开启或关闭任意模组，无需重启。想暂时不用模组？开启“暂停模组”后，所有模组都会保持关闭，重启游戏后也是如此，直到你再把它关掉为止。
* **设置 › 游戏调整** 中的 **内容表现尺度** 可以切换立绘和语音的版本。选择 **默认** 或 **R18** 后，返回标题画面或重启游戏即可生效。只有游戏包含相应资源时才能选择 R18。开启 **显示声优姓名** 后，两种尺度下都会显示原版声优姓名。
* **用你熟悉的语言。** 支持：English、한국어、日本語、简体中文、繁體中文。

## 安装

拿不准的话，就请你的 AI 助手读一读这个页面，让它来帮你吧！

### iPhone 和 iPad

你需要准备两样东西：一份已解密的《棕色尘埃2》App（`.ipa` 文件），以及装在你设备上的 [AltStore](https://altstore.io)。

> 推荐用 AltStore 来安装：它能让修补后的 App 申请更高的内存上限（这样游戏就能同时容纳很多高画质模组）。而且一个免费的 Apple ID 就够了。

1. 获取最新版《棕色尘埃2》的*已解密副本*（`.ipa` 文件）。我推荐这两个地方：[decrypt.day](https://decrypt.day) 和 [ArmConverter](https://armconverter.com/decryptedappstore) *（我与两者均无关联，也不对它们的可靠性负责。）*

2. 用电脑或 iPhone/iPad 上的浏览器打开 **[iBD2ModManager Patcher](https://bronya0x25.gitlab.io/iBD2ModManager/)**（[GitHub 镜像](https://bronya0x25.github.io/iBD2ModManager/)）。选择 IPA 文件，然后点 **Patch**，再点 **Save**。你会得到一份修补后的副本，文件名为 `<原文件名>-ibd2mm.ipa`。

3. 用 AltStore 安装修补后的 `…-ibd2mm.ipa`。如果你是在电脑上修补的，要先把文件传到 iPhone 或 iPad 上。

4. 启动游戏。游戏启动完成后会出现悬浮按钮，轻点它即可打开管理器。

   > **提示：** 首次启动时，游戏会下载资源，可能需要 30 分钟左右。这正是添加模组库的好时机（见下方“添加模组的两种方法”）。管理器会在后台处理好你的模组，等下载完成时它们就已准备就绪，可以马上开玩。

游戏更新后，用同样的方法修补新版本，然后覆盖安装到旧版本上即可。你的模组和设置都会保留。如果更新带来了新的游戏图标，标记也会加到新图标上。

> 注意：修补后的 App 会和 App Store 上的原版 App 同时存在，我建议你**两个都保留**。因为侧载的 App 不支持 App 内购买，购买时需要使用原版 App。

<details>
<summary><b>也可以用命令行修补</b></summary>

你需要一台 Windows 电脑或 Mac，并装有 [Node.js](https://nodejs.org) 20.12 或更新版本，或者 [Bun](https://bun.sh)。

1. 从本仓库的 **Releases** 页面下载最新发布版并解压。里面有适用于 iPhone 和 iPad 的加载器（`libbd2modloader-ios.dylib`）和修补脚本（`bd2ipa.mjs` 及其 `lib` 文件夹）。

2. 在该文件夹中打开终端，修补游戏。

   在 Mac 上：

   ```bash
   {node|bun} bd2ipa.mjs <path/to/BrownDust2.ipa>
   ```

   在 Windows 上：

   ```powershell
   {node|bun} bd2ipa.mjs <path\to\BrownDust2.ipa>
   ```

   > `node` 和 `bun` 任选其一即可。

3. 接着按上面的第 3 步继续。

</details>

### Mac（PlayCover）

1. 像平常一样在 PlayCover 中安装《棕色尘埃2》。
2. 从本仓库的 **Releases** 页面下载最新发布版并解压。在该文件夹中运行：

   ```bash
   python3 bd2inject.py install
   ```

3. 从 PlayCover 启动游戏。用悬浮按钮或 ⌘⇧M 打开管理器。

PlayCover 更新游戏后，再运行一次同样的命令即可。要卸载，运行 `python3 bd2inject.py uninstall`。

## 添加模组的两种方法

### #1：在游戏内
在管理器的“模组”标签页中，轻点右上角的 **+**。
  * **选择文件**：导入一个或多个模组（zip、7z、rar）。
  * **选择文件夹**：导入一整个文件夹的模组，可以是 zip 文件、已解压的模组文件夹，或两者都有。

> 想把已有的模组搬过来？把你的模组文件夹压缩成 zip，发到 iPhone 上，在“文件”App 中解压，然后在那里选择它即可。

### #2：不启动游戏
在“文件”App 或访达中：用《棕色尘埃2》打开模组压缩包，或者直接把模组文件夹复制到游戏的 `mods/` 文件夹里（“设置 › 模组文件夹”可以打开它）。下次打开管理器或在模组标签页下拉刷新时，管理器就会识别它们。

<p align="center">
  <img src="assets/files-on-my-iphone.png" alt="“文件”App 的“我的 iPhone”：打开 BrownDust II" height="230">
  <img src="assets/files-mods-folder.png" alt="BrownDust II 里的 mods 文件夹：把模组放在这里" height="230">
  <br><sub>在 iPhone 上：打开“文件”App，前往 <b>我的 iPhone › BrownDust II › mods</b>。</sub>
</p>

<p align="center">
  <img src="assets/apple-devices-mods.gif" alt="在 Windows 的 Apple 设备 App 中，把 mods 文件夹拖到 BrownDust II 的文件列表，然后选择替换" width="600">
  <br><sub>在电脑上：连接 iPhone 后，在 Mac 上用访达，或在 Windows 上用 <b>Apple 设备</b> App 打开<b>文件</b>，然后选择 <b>BrownDust II</b>。<br/> 这两个 App 都不能往已有的文件夹里添加文件。要传输模组，请把电脑上的整个 <b>mods</b> 文件夹拖进去，然后选择<b>替换</b>。iPhone 上的 mods 文件夹会被它替换。</sub>
</p>

> 这是把电脑上的模组搬过来最简单的方法。只要把电脑上整个 `mods` 文件夹拖进 BrownDust II 的文件里，再选择**替换**，就大功告成了！

## 遇到问题？

打开“设置 › **导出诊断信息**”，在[问题报告](https://gitlab.com/bronya0x25/iBD2ModManager/-/issues/new?issuable_template=problem)中附上导出的 zip。里面包含加载器的日志、内存记录、设置和模组列表，不含任何游戏文件或账号数据。

## 官方版本

只有本仓库 Releases 页面上的文件和 [GitLab](https://bronya0x25.gitlab.io/iBD2ModManager/) 或 [GitHub](https://bronya0x25.github.io/iBD2ModManager/) 上的修补页面是官方的。管理器会在“设置 › 状态”中显示它的版本号和构建 ID。来自其他任何地方的版本，不管叫什么名字，都不是 iBD2ModManager（见 `NOTICE.md`）。

## 支持

如果我的项目让你的生活更开心了一点，可以请我喝杯咖啡：

<a href="https://buymeacoffee.com/bronya0x25"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy Me a Coffee" height="50"></a>

## 常见问题

<details>
<summary><b>哪些模组能用？PC 模组需要转换吗？</b></summary>

不需要转换。模组和 PC 玩家配合 BrownDustX 使用的文件夹完全相同：它以角色的美术资源命名（例如立绘是 `char000101`，过场动画是 `cutscene_char000101`），里面有一个 `.modfile`、骨骼文件（`.skel` 或 `.json`）、`.atlas` 和 PNG 图片。有些模组还带有一个 `textures/` 文件夹，用来微调场景。整套模组合集连同其中的分类文件夹，原样放进去就能用。暂不支持的有：只替换壁纸或加载画面的模组，以及 `.modfile` 中少见的 `create` 规则。
</details>

<details>
<summary><b>为什么要用 AltStore？内存上限是怎么回事？</b></summary>

App 一旦使用了超出允许范围的内存，iOS 就会立刻把它关掉，而装了很多高画质模组的游戏非常吃内存。修补后的 App 会向 iOS 申请更高的上限。只有当安装 App 的工具保留了这项申请时，它才会生效：AltStore 会保留（TrollStore 也会），而其他一些侧载工具会把它去掉。更高的上限不是必需的，但很值得拥有：有了它，加载器可以让更多模组纹理留在内存里，而不必每次都重新加载，游戏也就运行得更流畅。没有它，一切照样能用，只是纹理缓存会小一些。设置中会显示“提高内存限制”为“是”或“否”。

手机还要为 iOS 和你的其他 App 留出内存，所以即使 iOS 允许用更多，管理器最多也只规划设备内存的一半，例如 8 GB 中的 4 GB。“设置 › 内存”会显示这个上限。当 iOS 提示手机内存不足时，管理器会暂时降低上限，释放当前没在显示的模组纹理，之后再逐步把上限调回来。
</details>

<details>
<summary><b>悬浮按钮周围转动的圆环是什么？</b></summary>

它表示后台正在进行的任务：正在解压导入的模组，或者加载器正在“烘焙”你的模组。模组图片通常是很大的 PNG 文件，很多骨骼也是文本文件，如果不处理，游戏每次显示角色时都得重新解码一遍。烘焙会把每个模组一次性转换成游戏自己使用的紧凑格式，并把结果保存在缓存里。烘焙过的模组加载速度会快好几倍，图片只占大约四分之一的内存，这样游戏就能保持流畅，离 iOS 关闭游戏的那条内存上限也远得多。只有新增或改动过的模组才会重新烘焙。如果某个模组在烘焙完成前就出现了，它照样会显示，只是会当场转换。
</details>

<details>
<summary><b>为什么刚导入大量模组后，游戏会有点卡？</b></summary>

烘焙一大批新模组会让设备忙上一阵，所以在悬浮按钮周围的圆环消失之前，游戏可能没那么流畅。内存吃紧时，烘焙会自动放缓，稍后再继续，所以你不需要手动做任何事。烘焙完成后，所有模组都会直接从缓存读取，游戏会比之前运行得更流畅。缓存（游戏 Documents 文件夹中的 `cache/`）随时可以删除。它会自动重新生成。删除模组时，也会一并删除它对应的那部分缓存。
</details>

<details>
<summary><b>我的模组和设置存在哪里？</b></summary>

都在游戏自己的 Documents 文件夹中：`mods/` 存放模组（里面的每个文件夹都处于开启状态，除非你把它关掉），`manager.db` 保存你的设置，`bd2modloader.log` 是日志。在 iPhone 或 iPad 上，“文件”App 会在 BrownDust II 下显示这个文件夹，在 Mac 上，“设置 › 模组文件夹”会在访达中打开它。放进 `mods/` 的压缩包会自动解压。你可以随意用文件夹整理模组，比如每位作者一个文件夹。模组标签页也可以按文件夹显示，移动过的模组会保留原来的开关状态。游戏更新后，所有内容都会保留。
</details>

<details>
<summary><b>更换模组后需要重启游戏吗？</b></summary>

不需要。关闭模组后，游戏会立刻恢复原版美术，开启模组后，它会马上显示，或在下次出现对应美术时显示。不过也不是每次都灵，如果过了一会儿改动还没生效，重启一下游戏就好了。
</details>

<details>
<summary><b>这对我的账号安全吗？</b></summary>

加载器会改变本机上的游戏画面和语音。它不会向任何地方发送任何数据，不会修改任何游戏文件，也绝不会碰你的账号、进度或购买内容。管理器会在启动时和之后每隔 12 小时读取一个很小的公开文件，检查是否有新版本。它会先访问 GitLab，只有检查失败时才会访问 GitHub。即便如此，模组修改并未得到游戏开发商的认可，而且可能违反游戏的服务条款。正如下方的用户协议所说，这一风险由你自行承担。侧载的 App 无法使用 App 内购买：请保留 App Store 上的原版 App 用于购买。
</details>

<details>
<summary><b>怎么卸载？</b></summary>

在 Mac 上，在发布包文件夹中运行 `python3 bd2inject.py uninstall`。在 iPhone 或 iPad 上，删除修补后的 App 即可。App Store 上的原版 App 不受影响。如果想暂时不用模组玩游戏，可以启动原版 App，或在设置中开启“暂停模组”。所有模组都会保持关闭，重启游戏后也是如此，直到你再把它关掉为止。
</details>

<details>
<summary><b>有些地方看起来不对劲</b></summary>

加载器无法使用的模组会列在“模组”标签页的“无法加载”下，并附上原因。遇到其他问题，请打开“设置 › 导出诊断信息”，并在提交 issue 时附上导出的 zip。
</details>

## 用户协议

管理器会在首次启动、加载任何模组之前显示一次这份协议。只有接受后游戏才会继续，拒绝则会关闭游戏。之后随时可以在“设置 › 关于 › 用户协议”中查看。

> iBD2ModManager 按“原样”提供，不附带任何形式的保证。使用本工具以及通过它加载的模组，风险完全由你自行承担。
>
> 对于使用本工具所导致的任何后果，作者概不负责：游戏账号被暂停或封禁、游戏数据或购买内容丢失或损坏、崩溃，或任何其他损失或损害。
>
> 《棕色尘埃2》是 Neowiz 的产品。本项目与 Neowiz 没有任何关联，对游戏进行模组修改可能违反其服务条款。
>
> 选择“我同意”即表示你接受这些条款。如果拒绝，游戏将会关闭。

## 许可证

iBD2ModManager 采用 Creative Commons Attribution-NonCommercial-ShareAlike 4.0 许可证（`LICENSE`），可以免费使用和分享。你可以修改它，并在注明出处的前提下，以相同的条款分享你的修改。任何人都不得出售它或它的任何版本。第三方组件沿用各自的许可证（`NOTICE.md`）。

* 模组采用 BrownDustX 格式。本项目不包含该项目的任何代码。
* Spine 文件格式是依据 Esoteric Software 的公开文档实现的。Spine 是 Esoteric Software 的产品。《棕色尘埃2》是 Neowiz 的产品。

本项目与以上两者均无关联。