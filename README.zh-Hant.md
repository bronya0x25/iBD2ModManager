<p align="center"><a href="README.md">English</a> · <a href="README.ko.md">한국어</a> · <a href="README.ja.md">日本語</a> · <a href="README.zh-Hans.md">简体中文</a> · <b>繁體中文</b></p>

<p align="center">
  <img src="assets/mockup-mods.png" alt="模組" width="180">
  <img src="assets/mockup-import.png" alt="匯入模組" width="180">
  <img src="assets/mockup-characters.png" alt="角色" width="180">
  <br>
  <img src="assets/mockup-preview.png" alt="模組的即時預覽" width="180">
  <img src="assets/mockup-settings.png" alt="設定" width="180">
</p>

**在 iPhone、iPad 和 Mac（透過 PlayCover）上玩《棕色塵埃2》模組。** 你在 PC 或 Android 上喜愛的每一個模組，都能直接在你的 Apple 裝置上使用！iBD2ModManager 會載入這些模組，並透過功能豐富的遊戲內模組管理器幫你輕鬆管理。它專為 Apple 裝置打造，就算裝了上百個模組，遊戲依然流暢。

永久免費。不需越獄。完全在本機執行。完全不會動到你的帳號、遊戲進度或購買內容：模組只會改變角色在你螢幕上的樣子。

## 功能特色

* **PC 模組，直接就能用。** 為 BrownDustX（PC 版模組載入器）製作的模組都能直接使用。把電腦上的整個 `mods/` 資料夾原封不動搬到手機上，就可以開玩了！
* **功能豐富的模組管理器。** 依角色瀏覽模組、在同一個角色的多個模組之間切換、預覽效果，還能輕鬆處理重複的模組和錯誤。
* **專為 Apple 裝置打造。** 紋理會被高效壓縮成遊戲原生的格式並存入快取。搭配自動調節的記憶體管理，即使是完整畫質的 PC 模組，也能在你的 Apple 裝置上瞬間載入。
* **遊戲中隨時切換模組。** 隨時都能開啟或關閉模組，不需要重新啟動。想暫時不用模組？「暫停模組」會讓所有模組保持關閉，即使遊戲重新啟動也一樣，直到你再次把它關掉為止。
* **設定 › 遊戲調整** 中的 **內容表現尺度** 可以切換立繪和語音的版本。選擇 **預設** 或 **R18** 後，回到標題畫面或重新啟動遊戲即可生效。只有遊戲包含相應資源時才能選擇 R18。開啟 **顯示聲優姓名** 後，兩種尺度下都會顯示原版聲優姓名。
* **支援你的語言。** 支援：English、한국어、日本語、简体中文、繁體中文。

## 安裝

如果不確定該怎麼做，可以請你的 AI 助手讀讀這一頁，幫你一把！

### iPhone 和 iPad

你需要準備兩樣東西：一份解密過的《棕色塵埃2》App（`.ipa` 檔案），以及裝在你裝置上的 [AltStore](https://altstore.io)。

> 推薦使用 AltStore 來安裝：它能讓修改過的 App 向系統申請更高的記憶體上限（讓遊戲能同時容納許多高畫質模組）。而且只要免費的 Apple ID 就夠了。

1. 取得最新版《棕色塵埃2》的*解密版*（`.ipa` 檔案）。我推薦兩個地方：[decrypt.day](https://decrypt.day) 和 [ArmConverter](https://armconverter.com/decryptedappstore) *（我和這兩個網站都沒有任何關係，也不為它們的可靠性負責）。*

2. 在電腦或 iPhone、iPad 的瀏覽器中開啟 **[iBD2ModManager 修補工具](https://bronya0x25.gitlab.io/iBD2ModManager/)**（[GitHub 鏡像](https://bronya0x25.github.io/iBD2ModManager/)）。選擇 IPA，接著按 **Patch**，再按 **Save**。你會得到一份修補好的檔案，名稱為 `<原始名稱>-ibd2mm.ipa`。

3. 用 AltStore 安裝修補好的 `…-ibd2mm.ipa`。如果你是在電腦上修補的，請先把檔案傳到 iPhone 或 iPad 上。

4. 啟動遊戲。遊戲開啟後，畫面上就會出現浮動按鈕。點一下它即可開啟管理器。

   > **提示：** 第一次啟動時，遊戲會下載資源，可能需要 30 分鐘左右。這正是加入模組庫的好時機（請見下方「加入模組的兩種方式」）。管理器會在背景處理好你的模組，等下載完成時就已全部就緒，可以馬上開玩。

遊戲更新後，用同樣的方式修補新版本，再直接安裝覆蓋舊版即可。你的模組和設定都會保留。如果更新換了新的遊戲圖示，標記也會加在新圖示上。

> 注意：修改過的 App 會和從 App Store 下載的原版同時存在，我建議你**兩個都保留**。因為側載的 App 不支援 App 內購買，需要購買時就得使用原版 App。

<details>
<summary><b>改用命令列修補</b></summary>

你需要一台 Windows 電腦或 Mac，並安裝 [Node.js](https://nodejs.org) 20.12 或更新版本，或是 [Bun](https://bun.sh)。

1. 從本儲存庫的 **Releases** 頁面下載最新版本並解壓縮。裡面包含 iPhone 和 iPad 用的載入器（`libbd2modloader-ios.dylib`），以及修補腳本（`bd2ipa.mjs` 和它的 `lib` 資料夾）。

2. 在該資料夾中開啟終端機，然後修補遊戲。

   在 Mac 上：

   ```bash
   {node|bun} bd2ipa.mjs <path/to/BrownDust2.ipa>
   ```

   在 Windows 上：

   ```powershell
   {node|bun} bd2ipa.mjs <path\to\BrownDust2.ipa>
   ```

   > `node` 或 `bun` 擇一使用即可。

3. 接著從上方的第 3 步繼續。

</details>

### Mac（PlayCover）

1. 照平常的方式在 PlayCover 中安裝《棕色塵埃2》。
2. 從本儲存庫的 **Releases** 頁面下載最新版本並解壓縮。在該資料夾中執行：

   ```bash
   python3 bd2inject.py install
   ```

3. 從 PlayCover 啟動遊戲。用浮動按鈕或 ⌘⇧M 開啟管理器。

PlayCover 更新遊戲後，請再執行一次同樣的指令。若要解除安裝，請執行 `python3 bd2inject.py uninstall`。

## 加入模組的兩種方式

### #1：在遊戲中加入
在管理器的「模組」分頁中：點一下右上角的 **+**。
  * **選擇檔案**可匯入一個或多個模組（zip、7z、rar）。
  * **選擇資料夾**可匯入整個資料夾的模組：zip 檔、解壓縮後的模組資料夾，或兩者混合都可以。

> 想把現有的模組搬過來，只要把模組資料夾壓縮成 zip，傳到 iPhone，在「檔案」App 中解壓縮，再到那裡選擇它即可。

### #2：不用啟動遊戲
從「檔案」App 或 Finder：用《棕色塵埃2》開啟模組壓縮檔，或直接把模組資料夾複製到遊戲的 `mods/` 資料夾（「設定 › 模組資料夾」可以開啟它）。下次開啟管理器或在模組分頁下拉重新整理時，管理器就會讀到它們。

<p align="center">
  <img src="assets/files-on-my-iphone.png" alt="「檔案」App 的「我的 iPhone」：開啟 BrownDust II" height="230">
  <img src="assets/files-mods-folder.png" alt="BrownDust II 裡的 mods 資料夾：把模組放在這裡" height="230">
  <br><sub>在 iPhone 上：打開「檔案」App，前往 <b>我的 iPhone › BrownDust II › mods</b>。</sub>
</p>

<p align="center">
  <img src="assets/apple-devices-mods.gif" alt="在 Windows 的 Apple 裝置 App 中，把 mods 資料夾拖到 BrownDust II 的檔案列表，然後選擇取代" width="600">
  <br><sub>在電腦上：連接 iPhone 後，在 Mac 上用 Finder，或在 Windows 上用 <b>Apple 裝置</b> App 開啟<b>檔案</b>，然後選擇 <b>BrownDust II</b>。<br/> 這兩個 App 都無法把檔案加入已存在的資料夾。要傳輸模組，請把電腦上的整個 <b>mods</b> 資料夾拖進去，然後選擇<b>取代</b>。iPhone 上的 mods 資料夾會被它取代。</sub>
</p>

> 這是把電腦上的模組搬過來最簡單的方法。只要把電腦上整個 `mods` 資料夾拖進 BrownDust II 的檔案中，再選擇**取代**，就大功告成了！

## 遇到問題？

開啟「設定 › **匯出診斷資訊**」，並把 zip 檔附加到[問題回報](https://gitlab.com/bronya0x25/iBD2ModManager/-/issues/new?issuable_template=problem)中。裡面包含載入器的日誌、記憶體記錄、設定和模組列表，不含任何遊戲檔案或帳號資訊。

## 官方版本

只有本儲存庫 Releases 頁面上的檔案和 [GitLab](https://bronya0x25.gitlab.io/iBD2ModManager/) 或 [GitHub](https://bronya0x25.github.io/iBD2ModManager/) 上的修補工具頁面才是官方版本。管理器會在「設定 › 狀態」中顯示它的版本和建置 ID。從其他地方取得的建置版本都不是 iBD2ModManager，不管它叫什麼名字（請參閱 `NOTICE.md`）。

## 支持

如果我的專案讓你的生活更快樂，可以請我喝杯咖啡：

<a href="https://buymeacoffee.com/bronya0x25"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy Me a Coffee" height="50"></a>

## 常見問題

<details>
<summary><b>哪些模組可以用？PC 模組需要轉換嗎？</b></summary>

不需要轉換。模組就是 PC 玩家搭配 BrownDustX 使用的同一個資料夾：資料夾以角色的美術資源命名（例如立繪是 `char000101`，過場動畫是 `cutscene_char000101`），裡面有一個 `.modfile`、骨架檔（`.skel` 或 `.json`）、`.atlas` 和 PNG 圖片。有些模組還附帶 `textures/` 資料夾，用來調整場景。整套模組包連同分類資料夾都能直接使用。不在支援範圍內的有：只替換桌布或載入畫面的模組，以及 `.modfile` 中少見的 `create` 規則。
</details>

<details>
<summary><b>為什麼要用 AltStore？記憶體上限是怎麼回事？</b></summary>

App 用的記憶體一旦超過允許的量，iOS 就會立刻把它關閉，而裝了大量高畫質模組的遊戲非常吃記憶體。修補過的 App 會向 iOS 申請提高上限。不過，這個申請只有在安裝 App 的工具保留它時才算數：AltStore 會保留（TrollStore 也會），而有些其他側載工具則會把它拿掉。提高上限不是必要的，但很值得：有了它，載入器就能讓更多模組紋理留在記憶體中，不必每次重新載入，遊戲也會更流暢。沒有它也一樣能正常運作，只是紋理快取比較小。設定中會顯示「提高記憶體限制：是」或「否」。

手機也需要記憶體給 iOS 和你的其他 App 使用，所以即使 iOS 允許更多，管理器最多也只規劃使用裝置記憶體的一半，例如 8 GB 中的 4 GB。「設定 › 記憶體」會顯示這個上限。當 iOS 警告手機記憶體不足時，管理器會暫時降低上限，並釋放沒有人在看的模組紋理，之後再逐步調回來。
</details>

<details>
<summary><b>浮動按鈕周圍轉動的圓環是什麼？</b></summary>

它代表背景中正在進行的工作：正在解壓縮匯入的檔案，或是載入器正在「烘焙」你的模組。模組圖片是很大的 PNG 檔，許多骨架也是文字檔，如果不先處理，遊戲每次顯示角色時都得重新解開它們。烘焙會把每個模組一次轉換成遊戲本身使用的精簡格式，並把結果存進快取。烘焙過的模組載入速度會快上好幾倍，圖片佔用的記憶體也只剩大約四分之一，讓遊戲保持流暢，也遠離 iOS 會強制關閉遊戲的記憶體上限。只有新增或變更過的模組才會再次烘焙。如果模組在烘焙完成前就出現，仍然會正常顯示，只是會當場轉換。
</details>

<details>
<summary><b>為什麼剛匯入大量模組後，遊戲會有點卡頓？</b></summary>

烘焙一大批新模組會讓裝置忙上一段時間，所以在浮動按鈕周圍的圓環消失之前，遊戲可能會感覺沒那麼流暢。記憶體吃緊時，烘焙會自動暫緩，稍後再繼續，你不需要手動做任何事。完成之後，每個模組都會從快取載入，遊戲也會比之前更流暢。快取（遊戲文件資料夾中的 `cache/`）隨時都可以刪除。它會自動重建。刪除模組時，也會一併移除它在快取中的部分。
</details>

<details>
<summary><b>我的模組和設定存在哪裡？</b></summary>

在遊戲自己的文件資料夾中：`mods/` 存放模組（裡面的每個資料夾都會啟用，除非你把它關閉），`manager.db` 保存你的設定，`bd2modloader.log` 是日誌。在 iPhone 或 iPad 上，「檔案」App 會把這個資料夾顯示為 BrownDust II，而在 Mac 上，「設定 › 模組資料夾」會在 Finder 中開啟它。放進 `mods/` 的壓縮檔會自動解壓縮。你可以隨意用資料夾整理模組，例如每位作者一個資料夾。模組分頁也可以依資料夾顯示，移動過的模組會保留原本的開關狀態。所有內容在遊戲更新後都會保留。
</details>

<details>
<summary><b>更換模組時需要重新啟動遊戲嗎？</b></summary>

不需要。關閉模組後，遊戲原本的美術會立刻恢復，而開啟模組後，它會馬上顯示，或在下次出現該美術時顯示。不過這並非 100% 每次都有效，所以如果過了一會兒變更還是沒有套用，重新啟動一次遊戲就沒問題了。
</details>

<details>
<summary><b>這對我的帳號安全嗎？</b></summary>

載入器會改變本機上的遊戲畫面和語音。它不會傳送任何資料，不會修改任何遊戲檔案，也絕不會動到你的帳號、進度或購買內容。管理器會在啟動時和之後每隔 12 小時讀取一個很小的公開檔案，檢查是否有新版本。它會先連線到 GitLab，只有檢查失敗時才會連線到 GitHub。即便如此，修改遊戲並不是遊戲開發商認可的行為，也可能違反其服務條款。這個風險由你自行承擔，正如下方的使用者協議所述。側載的 App 無法使用 App 內購買：需要購買時，請保留從 App Store 下載的原版 App。
</details>

<details>
<summary><b>要怎麼移除？</b></summary>

在 Mac 上，到發行版資料夾中執行 `python3 bd2inject.py uninstall`。在 iPhone 或 iPad 上，刪除修補過的 App 即可。從 App Store 下載的原版不受影響。如果想暫時不用模組玩，可以啟動原版 App，或在設定中開啟「暫停模組」。所有模組都會保持關閉，即使遊戲重新啟動也一樣，直到你再次把它關掉為止。
</details>

<details>
<summary><b>有些地方看起來不對勁</b></summary>

載入器無法使用的模組，會列在「模組」分頁的「無法載入」底下，並附上原因。其他問題請開啟「設定 › 匯出診斷資訊」，並把 zip 檔附加到 issue 中。
</details>

## 使用者協議

管理器只會在第一次啟動時、載入任何模組之前顯示這份協議一次。你必須接受後遊戲才會繼續，拒絕則會關閉遊戲。之後仍可在「設定 › 關於 › 使用者協議」中查看。

> iBD2ModManager 依「現狀」提供，不附帶任何形式的保證。使用本工具以及透過它載入的模組，風險完全由你自行承擔。
>
> 對於使用本工具所導致的任何後果，作者概不負責：遊戲帳號遭停權或封鎖、遊戲資料或購買內容遺失或損毀、閃退，或任何其他損失或損害。
>
> 《棕色塵埃2》是 Neowiz 的產品。本專案與 Neowiz 沒有任何關聯，對遊戲進行模組修改可能違反其服務條款。
>
> 選擇「我同意」即表示你接受這些條款。如果拒絕，遊戲將會關閉。

## 授權條款

iBD2ModManager 依 Creative Commons Attribution-NonCommercial-ShareAlike 4.0 授權條款（`LICENSE`）免費提供使用與分享。你可以修改它，並在相同條款下、註明出處後分享你的修改。任何人都不得販售它或它的任何版本。第三方元件保留各自的授權條款（`NOTICE.md`）。

* 模組使用 BrownDustX 格式。本專案不包含該專案的任何程式碼。
* Spine 檔案格式是依據 Esoteric Software 的公開文件實作的。Spine 是 Esoteric Software 的產品。《棕色塵埃2》是 Neowiz 的產品。

本專案與上述兩者皆無關聯。