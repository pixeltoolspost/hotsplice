# Quick start

New to Hot/Splice™ or to the terminal? [Make your first fix](FIRST-FIX.md) instead. It comes with practice files. This page is the short version for people who already work in a terminal.

[Download Hot/Splice](https://github.com/pixeltoolspost/hotsplice/releases/tag/v0.10.2) or [build it from source](INSTALL.md), then run this in a terminal. You can also [make sample files](#try-it-without-your-own-footage) to try a repair.

```sh
hotsplice
```

Drop in the master and fix when prompted. Check the proposed edit and output path before confirming.

## Review a picture plan by hand

Open a terminal in the folder with your master and fix. This example calls them `master.mov` and `fix.mov`. Start by checking that they match.

```sh
hotsplice describe master.mov
hotsplice check-donor master.mov fix.mov
```

This example replaces 24 frames starting at frame 72, using the first 24 frames of the fix. Frame 96 is the first frame after the fix.

Give the plan a new filename, because `>` replaces an existing file of the same name without asking. On Mac or Linux, run this and read the range it proposes.

```sh
hotsplice plan master.mov fix.mov 72 96 0 > patch.json && cat patch.json
```

On Windows, run this in PowerShell or Command Prompt. If `hotsplice` isn't on your PATH, type the full path to `hotsplice.exe` instead. Open `patch.json` to check the range before you go on.

```powershell
hotsplice plan master.mov fix.mov 72 96 0 > patch.json
```

If the range is right, choose a new output name, then write the movie and verify it. In PowerShell, run the two commands separately, without the `&&`, and verify only if `apply` succeeds.

```sh
hotsplice apply patch.json reviewed.mov && hotsplice verify --full-decode patch.json reviewed.mov
```

Keep the master and the fix, and watch the new file across both joins. If your export has only the frames you need, you can skip the plan and do it in one command. This example uses a 24 fps master that starts at `01:00:00:00`.

```sh
hotsplice -i master.mov -patch fix.mov -at 01:00:03:00 direct.mov
```

## Try it without your own footage

The easy way is to [download the practice files](FIRST-FIX.md#1-get-the-practice-files). If you have the source, you can make a different set that fits the frame numbers on this page.

You need the source, FFmpeg, and Bash or Zsh. Run these from the source folder. The script makes a ten-second master and a one-second fix in a new practice folder, with generated pictures and tones.

```sh
practice=$(mktemp -d)
bash tests/fixtures.sh "$practice" --explicit-color
cd "$practice"
mv donor.mov fix.mov
hotsplice describe master.mov
hotsplice check-donor master.mov fix.mov
```

Then follow the [steps above](#review-a-picture-plan-by-hand) to make a plan, read it, and write and verify the movie. The files stay in the practice folder, so you can open them and compare the joins.
