# Releasing

A release is an annotated Git tag `v<version>` on the commit that sets that version, plus a GitLab release on that tag. The files attached to the release are built from the tag by `tools/release.sh`, so every download traces back to one commit.

GitLab is the primary host.

- **The project** has the repository, the issues and the releases: https://gitlab.com/bronya0x25/iBD2ModManager
- **GitLab Pages** has the patcher page, with the newest release's iOS loader and `versions.json` beside it: https://bronya0x25.gitlab.io/iBD2ModManager/

The manager checks GitLab Pages first. If it cannot fetch or read `versions.json`, it tries [GitHub Pages](https://bronya0x25.github.io/iBD2ModManager/). It opens the patcher on the site that supplied the update, or the corresponding release on Mac. Settings › About links to both repositories. The URLs live in `ui/Sources/ProjectSite.swift`. Keep the GitLab Pages redirects in `web/_redirects` working for installed builds.

The pipeline in `.gitlab-ci.yml` builds GitLab Pages with `tools/site.sh`. The [GitHub mirror](https://github.com/bronya0x25/iBD2ModManager) is published separately. When mirroring a release, copy the same tag, release notes and three attached files, then update the patcher on the `gh-pages` branch. Check that both sites report the same loader version and SHA-256 in `versions.json`.

## Once

- **GitLab:** protect the tags `v*` under Settings › Repository › Protected tags, with Maintainers allowed to create. A release tag then cannot be moved or deleted by a push.
- **GitLab Pages:** under Settings › General › Visibility, set Pages to Everyone. Under Deploy › Pages, turn "Use unique domain" off, so the page gets the address above.
- **Tools:** the GitLab CLI, signed in with `glab auth login`, and Node.js 20.12 or newer.

## Each release

1. **Set the version** in both places: `BD2ML_LOADER_VERSION` in `core/internal.h` and `BD2UIInfo.version` in `ui/Sources/Entry.swift`. Raise the last number for fixes (0.6.15) and the middle one for new features (0.7.0).
2. **Commit** everything that belongs to the release. `git status` should show nothing left over.
3. **Tag** the commit with `git tag -a v0.6.15`. The editor that opens takes the release notes: a short first line, then what changed for players. GitLab shows that text on the release page, and the manager shows it in its update sheet to everyone on an older version. Write each change as a `- ` item. A short line ending in `:`, such as `New:` or `Fixed:`, becomes a heading. Other lines are paragraphs. For a beta, add a line that says only `Beta`. The page and the manager then mark that version as a beta.
4. **Build** with `tools/release.sh`. It finds the tag from the version, checks it, builds from the tagged commit and prints the commands for steps 7 and 8.
5. **Test the public build.** In `release/iBD2ModManager-0.6.15/`, `python3 bd2inject.py install` puts it into PlayCover. Settings › Status must show the build id listed in `BUILD_IDS.txt`. For a phone, patch an IPA with that folder's `bd2ipa.mjs` (`node bd2ipa.mjs GAME.ipa`, Node.js 20.12 or newer). To see the page with this loader, run `tools/site.sh v0.6.15 --local` and open the folder it names. Afterwards, put the development build back with `python3 tools/bd2inject.py install --dylib out/macabi/libbd2modloader.dylib`.
6. **Push** the commit and the tag. Nothing is public before this step.

   ```bash
   git push origin main v0.6.15
   ```

7. **Publish the release** with the `glab release create` command the script printed. It attaches the zip, `SHA256SUMS` and `BUILD_IDS.txt` and takes the notes from the tag. GitLab has no drafts, so the release is public at once.
8. **Publish the page** by starting the pipeline. A release appears after its tag is pushed, so no push starts this run.

   ```bash
   glab ci run --branch main
   ```

   It downloads the release's zip from GitLab, checks the iOS loader against the release's `SHA256SUMS`, puts it beside the patcher and rewrites `versions.json` (`tools/versions_json.mjs`): every release with its notes, which the manager checks to offer the update. When the run is done, patch an IPA on the page once.

## When only the page changed

Commit the change in `web/` and push it. The pipeline then publishes the page again, with the newest release's loader.

## When the build is wrong

Until the tag is pushed, it can be thrown away:

```bash
git tag -d v0.6.15
```

Then fix, commit and continue at step 3. A mistake found after publishing needs a new version.

## Checking a download

In the unpacked zip, `shasum -a 256 -c SHA256SUMS` checks every file against the list, and that list is also attached to the release by itself. `versions.json` on the page names the SHA-256 of the loader the page serves, which is the release's `libbd2modloader-ios.dylib`.

## Trying a public build without a tag

`tools/release.sh --working-tree` builds the working folder, without anything `.gitignore` lists, into `release/iBD2ModManager-<version>-untagged/`. It is for testing only and is never uploaded.
