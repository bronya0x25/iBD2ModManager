# Notices

iBD2ModManager. Copyright (c) 2026 the iBD2ModManager author.

Licensed under the Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International Public License: see `LICENSE`, or https://creativecommons.org/licenses/by-nc-sa/4.0/. In short: use it, fork it, change it and share your changes under the same terms, with credit. Nobody may sell it or any version of it.

## Name and official builds

"iBD2ModManager", the project icon and this repository's Releases page identify this project. The license grants no trademark rights (section 2(b)(2) of the license), and the name and icon are not part of the licensed material, so:

* Official builds are only the files published on this repository's Releases page. Every release lists the SHA-256 of each file (`SHA256SUMS`) and each dylib's build id (`BUILD_IDS.txt`: its Mach-O UUID, which stays the same when a sideloading tool re-signs the dylib). The manager shows the build id of what is running in its log's session header and under Settings › Status.
* You may fork and modify this software under the license. A modified version must not be called iBD2ModManager, must not use the project icon, and must not be presented as an official build or as coming from this project. Give it another name and say what it is based on and what was changed.
* An unmodified copy may keep the name only if it is byte-identical to an official release and says which release it is.
* Nobody may sell copies, modified or not: that is the NonCommercial term of the license. The author accepts voluntary support only, through the link in `README.md`.

## Third-party components

* **UnRAR** (`core/unrar/`): the UnRAR source by Alexander Roshal, used unmodified to read RAR archives, under its own license (`core/unrar/license.txt`), which is not the project license. As that license requires, its terms of use are:

  > UnRAR source code may be used in any software to handle RAR archives without limitations free of charge, but cannot be used to develop RAR (WinRAR) compatible archiver and to re-create RAR compression algorithm, which is proprietary. Distribution of modified UnRAR source code in separate form or as a part of other software is permitted, provided that full text of this paragraph, starting from "UnRAR source code" words, is included in license, or in documentation if license is not available, and in source code comments of resulting package.

* **LZMA SDK** (`core/lzma/`): 7z archive reading, by Igor Pavlov, public domain (`core/lzma/LZMA-SDK.txt`).
* **Spine formats**: `core/skelconv.c` and `tools/spine_json2skel.py` are an original implementation of the Spine 4.1 JSON and binary skeleton formats as documented by Esoteric Software. They contain no Spine Runtimes code. Spine is a product of Esoteric Software, and this project is not affiliated with it.
* **BrownDustX mod format**: mods use the BrownDustX folder and `.modfile` layout so that packs made for it load here. No code of that project is included.
* **Brown Dust 2** is a product of Neowiz. This project is not affiliated with Neowiz and ships no game content.
