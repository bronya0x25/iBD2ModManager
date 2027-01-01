<p align="center"><b>English</b> · <a href="README.ko.md">한국어</a> · <a href="README.ja.md">日本語</a> · <a href="README.zh-Hans.md">简体中文</a> · <a href="README.zh-Hant.md">繁體中文</a></p>

<p align="center">
  <img src="assets/mockup-mods.png" alt="Mods" width="180">
  <img src="assets/mockup-import.png" alt="Import Mods" width="180">
  <img src="assets/mockup-characters.png" alt="Characters" width="180">
  <br>
  <img src="assets/mockup-preview.png" alt="A mod's live preview" width="180">
  <img src="assets/mockup-settings.png" alt="Settings" width="180">
</p>

**Brown Dust 2 mods on iPhone, iPad and Mac (via PlayCover).** Every mod you love and enjoy on PC/Android works out-of-the-box on your iDevices! iBD2ModManager loads and helps you to manage them through a feature-packed in-game mod manager. It's made for Apple devices, keeping the game smooth even with hundreds of mods installed.

Free forever. No jailbreak. Fully local. Nothing about your account, progress or purchases is touched: a mod only changes how a character looks on your screen.

## What you get

* **PC mods, ready to use.** Mods made for BrownDustX (the PC mod loader) work out of the box. Bring your PC's whole `mods/` folder over to your phone as it is, and game on!
* **Feature-packed mod manager.** Browse your mods by character, switch between several mods of the same character, preview them, and easily manage duplicates and errors.
* **Built for iDevices.** Textures are efficiently compressed into the game's native format and cached. Paired with adaptive memory management, they let full-quality PC mods load in a flash on your iDevices.
* **Switch mods while you play.** Switch a mod on or off any time you'd like, no restart needed. Want a break from mods? Pause Mods keeps every mod off, even after the game restarts, until you turn it off again.
* **Settings › Game Tweaks.** Under **Level of Expression**, choose **Default** or **R18** for art and voice. The change takes effect when you return to the title screen or restart the game. R18 is available only when the game includes those files. Turn on **Show Voice Actor Names** to keep the usual credits at either level.
* **Your language.** Supports: English, 한국어, 日本語, 简体中文, 繁體中文.

## Install

If you're unsure, ask your friendly AI to read this page and help!

### iPhone and iPad

You need two things: a decrypted copy of the Brown Dust 2 app (an `.ipa` file) and [AltStore](https://altstore.io) on your device.

> AltStore is the recommended installer: it allows the modded app to ask for a raised memory limit (which lets the game hold many high-quality mods). And a free Apple ID is enough.

1. Get a *decrypted copy* of the latest version of Brown Dust 2 (an `.ipa` file). Two places I recommend are [decrypt.day](https://decrypt.day) and [ArmConverter](https://armconverter.com/decryptedappstore) *(I'm not affiliated with either, and I take no responsibility for their reliability).*

2. Open the **[iBD2ModManager Patcher](https://bronya0x25.gitlab.io/iBD2ModManager/)** ([GitHub mirror](https://bronya0x25.github.io/iBD2ModManager/)) in the browser of your computer or iDevice. Choose the IPA, then **Patch**, then **Save**. You get a patched copy named `<original name>-ibd2mm.ipa`.

3. Install the patched `…-ibd2mm.ipa` with AltStore. If you patched on your computer, transfer the file to your iDevice first.

4. Start the game. The floating button appears once the game is up. Tap it to open the manager.

   > **Tip:** On its first start, the game downloads its assets, which can take around 30 minutes. That's the perfect time to add your mod library (see "2 ways to add mods" below). The manager prepares your mods in the background, so they're all set by the time the download finishes and you can jump right in.

After a game update, patch the new version the same way and install it over the old one. Your mods and settings stay. If the update brings a new game icon, the tag goes on the new one.

> Note: The modded app will live alongside the original copy from AppStore, and I recommend that you **keep both**. Since sideloaded apps don't support in-app purchases, you'd have to use the original app for that.

<details>
<summary><b>Patch from the command line instead</b></summary>

You need a Windows PC or a Mac with [Node.js](https://nodejs.org) 20.12 or newer, or [Bun](https://bun.sh).

1. Download the latest release from this repository's **Releases** page and unpack it. It contains the loader for iPhone and iPad (`libbd2modloader-ios.dylib`) and the patching script (`bd2ipa.mjs` with its `lib` folder).

2. Open a terminal in that folder and patch the game.

   On a Mac:

   ```bash
   {node|bun} bd2ipa.mjs <path/to/BrownDust2.ipa>
   ```

   On Windows:

   ```powershell
   {node|bun} bd2ipa.mjs <path\to\BrownDust2.ipa>
   ```

   > Use either `node` or `bun`.

3. Continue with step 3 above.

</details>

### Mac (PlayCover)

1. Install Brown Dust 2 in PlayCover as usual.
2. Download the latest release from this repository's **Releases** page and unpack it. In that folder, run:

   ```bash
   python3 bd2inject.py install
   ```

3. Start the game from PlayCover. Open the manager with the floating button or ⌘⇧M.

Run the same command again after PlayCover updates the game. Run `python3 bd2inject.py uninstall` to uninstall.

## 2 ways to add mods

### #1: In-game
In the manager, under Mods tab: tap **+** in the top-right corner.
  * **Choose Files** takes one or more mods (zip, 7z, rar).
  * **Choose Folder** takes a whole folder of mods: zip files, unpacked mod folders or both.

> To bring over the mods you already have, zip your mods folder, send it to your iPhone, unpack it in Files and choose it there.

### #2: Without launching the game
From the Files app or Finder: open a mod archive with Brown Dust 2, or copy mod folders directly into the game's `mods/` folder (Settings › Mods Folder opens it). The manager picks them up when you reopen it or pull down to refresh on the Mods tab.

<p align="center">
  <img src="assets/files-on-my-iphone.png" alt="Files, On My iPhone: open BrownDust II" height="230">
  <img src="assets/files-mods-folder.png" alt="The mods folder inside BrownDust II: drop mods here" height="230">
  <br><sub>On an iPhone: open the Files app and go to <b>On My iPhone › BrownDust II › mods</b>.</sub>
</p>

<p align="center">
  <img src="assets/apple-devices-mods.gif" alt="Dragging a mods folder onto BrownDust II's files in Apple Devices on Windows, then choosing Replace" width="600">
  <br><sub>On a computer: connect your iPhone and open <b>Files</b> in Finder on a Mac or in <b>Apple Devices</b> on Windows, then select <b>BrownDust II</b>. <br/> Neither can add files to a folder that is already there. To copy your mods over, drag your computer's whole <b>mods</b> folder in and choose <b>Replace</b>. It takes the place of the one on the iPhone.</sub>
</p>

> This is the simplest way to bring over the mods on your computer. Just drag its entire `mods` folder onto BrownDust II's files, choose **Replace**, and you're done!

## Something wrong?

Open Settings › **Export Diagnostics** and attach the zip to a [problem report](https://gitlab.com/bronya0x25/iBD2ModManager/-/issues/new?issuable_template=problem). It holds the loader's log, memory figures, settings and mod list, and no game files or account data.

## Official builds

Only the files on this repository's Releases page and the patcher on [GitLab](https://bronya0x25.gitlab.io/iBD2ModManager/) or [GitHub](https://bronya0x25.github.io/iBD2ModManager/) are official. The manager shows its version and build id under Settings › Status. Builds from anywhere else are not iBD2ModManager, whatever they are called (see `NOTICE.md`).

## Support

If my project made your life happier, you can buy me a coffee:

<a href="https://buymeacoffee.com/bronya0x25"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy Me a Coffee" height="50"></a>

## Common questions

<details>
<summary><b>Which mods work? Do I need to convert PC mods?</b></summary>

No conversion. A mod is the same folder PC players use with BrownDustX: it is named after the character's art asset (for example `char000101` for a standing illustration, `cutscene_char000101` for a cutscene) and holds a `.modfile`, the skeleton (`.skel` or `.json`), the `.atlas` and the PNG images. Some also carry a `textures/` folder for scene tweaks. Whole mod packs with their category folders work as they are. Not covered: mods that only replace wallpapers or loading screens, and the rare `create` rules in a `.modfile`.
</details>

<details>
<summary><b>Why AltStore? What is this memory limit about?</b></summary>

iOS closes an app the moment it uses more memory than it is allowed to, and the game with many high-quality mods is memory-hungry. The patched app asks iOS for a raised limit. That request only counts when the tool that installs the app keeps it: AltStore does (and so does TrollStore), while some other sideloading tools drop it. The raised limit is optional but worth having: with it the loader can keep more mod textures loaded instead of loading them again every time, so the game runs smoother. Without it everything still works, with a smaller texture cache. Settings shows "Increased Memory Limit: Yes" or "No".

The phone also needs memory for iOS and your other apps, so the manager plans for at most half of the device's memory, for example 4 GB of 8 GB, even when iOS would allow more. Settings › Memory shows that limit. When iOS warns that the phone is running low, the manager lowers its limit for a while and frees mod textures nobody is looking at, then raises it again step by step.
</details>

<details>
<summary><b>What is the ring spinning around the floating button?</b></summary>

It shows work running in the background: an import being unpacked, or the loader "baking" your mods. Mod images come as large PNG files and many skeletons as text files, which the game would otherwise have to unpack every time a character appears. Baking converts each mod once into the compact formats the game itself uses and keeps the result in a cache. A baked mod then loads several times faster and its images take about a quarter of the memory, which keeps the game smooth and far from the memory limit at which iOS closes it. Baking runs again only for new or changed mods. A mod that appears before it is baked still shows, it is just converted on the spot.
</details>

<details>
<summary><b>Why does the game stutter a little right after I import many mods?</b></summary>

Baking a large batch of new mods keeps the device busy for a while, so the game can feel less smooth until the ring around the floating button is gone. Baking holds back by itself when memory gets tight and continues later, so there is nothing to do by hand. Once it is done, every mod comes from the cache and the game runs smoother than before. The cache (`cache/` in the game's documents) can be deleted at any time. It is simply rebuilt. Deleting a mod also removes its part of the cache.
</details>

<details>
<summary><b>Where are my mods and settings?</b></summary>

In the game's own documents folder: `mods/` holds the mods (every folder in it is on unless you switch it off), `manager.db` keeps your settings, `bd2modloader.log` is the log. On an iPhone or iPad the Files app shows the folder under BrownDust II, and on a Mac, Settings › Mods Folder opens it in Finder. Archives dropped into `mods/` unpack by themselves. You can sort your mods into folders any way you like, for example one folder per creator. The Mods tab shows them by folder too, and a mod you move keeps its on or off setting. Everything survives game updates.
</details>

<details>
<summary><b>Do I have to restart the game when I change mods?</b></summary>

No. Switching a mod off brings the game's own art back at once, and switching one on shows it right away or the next time that art appears. It's not 100% of the time though, so if changes don't apply after a while, give it a restart and you are good again.
</details>

<details>
<summary><b>Is this safe for my account?</b></summary>

The loader changes how the game looks and sounds on your device. It sends nothing anywhere, changes no game files and never touches your account, progress or purchases. To check for updates, the manager reads a small public file at launch and every 12 hours. It tries GitLab first and only contacts GitHub if that check fails. Even so, modding is not something the game's makers endorse and may be against its terms of service. That risk is yours, as the user agreement below says. In-app purchases do not work in a sideloaded app: keep the original App Store app for those.
</details>

<details>
<summary><b>How do I remove it?</b></summary>

On a Mac run `python3 bd2inject.py uninstall` in the release folder. On an iPhone or iPad delete the patched app. The original one from the App Store is untouched. To play without mods for a while, start the original app, or turn on "Pause Mods" in Settings. Every mod stays off, even after the game restarts, until you turn it off again.
</details>

<details>
<summary><b>Something does not look right</b></summary>

Mods the loader could not use are listed in the Mods tab under "Unable to Load" with the reason. For anything else, open Settings › Export Diagnostics and attach the zip to an issue.
</details>

## User agreement

The manager shows this once, at the first launch, before any mod is loaded. The game goes on only after you accept it, and declining closes the game. It stays readable under Settings › About › User Agreement.

> iBD2ModManager is provided "as is", without warranty of any kind. You use it, and the mods you load with it, entirely at your own risk.
>
> The author accepts no liability for anything that results from using it: a suspended or banned game account, lost or corrupted game data or purchases, crashes, or any other loss or damage.
>
> Brown Dust 2 is a product of Neowiz. This project is not affiliated with Neowiz, and modding the game may be against its terms of service.
>
> By choosing "I Agree" you accept these terms. If you decline, the game closes.

## License

iBD2ModManager is free to use and to share under the Creative Commons Attribution-NonCommercial-ShareAlike 4.0 license (`LICENSE`). You may change it and pass your changes on under the same terms, with credit. Nobody may sell it or any version of it. Third-party components keep their own licenses (`NOTICE.md`).

* Mods use the BrownDustX format. No code of that project is included.
* The Spine file formats are implemented from Esoteric Software's public documentation. Spine is a product of Esoteric Software. Brown Dust 2 is a product of Neowiz.

This project is not affiliated with either.