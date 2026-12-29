# Quick start

[Download Hot/Splice](https://github.com/pixeltoolspost/hotsplice/releases/tag/v0.10.0) or [build it from source](INSTALL.md), then run this in a terminal. You can also [make sample files](#try-it-without-your-own-footage) to try a repair.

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

Choose a new plan filename. The `>` in this command replaces an existing file of the same name without asking. In Bash or Zsh, run this first and read the proposed range.

```sh
hotsplice plan master.mov fix.mov 72 96 0 > patch.json && cat patch.json
```

On Windows, use this command from PowerShell instead. It lets the Windows command prompt save the plan without older PowerShell versions converting it to UTF-16. Open `patch.json` to check the range before continuing.

```powershell
cmd /c ".\hotsplice.exe plan master.mov fix.mov 72 96 0 > patch.json"
```

If the range is right, choose a fresh output name and write and verify the movie. In PowerShell, run each command separately and continue to verify only if apply succeeds. Use `.\hotsplice.exe` if the executable is in your working folder.

```sh
hotsplice apply patch.json reviewed.mov && hotsplice verify --full-decode patch.json reviewed.mov
```

Keep both inputs and watch the corrected file across both joins. For a fix made up of exactly the desired frames, you can also run the splice in one command. This timecode example assumes a 24 fps master starting at `01:00:00:00`.

```sh
hotsplice -i master.mov -patch fix.mov -at 01:00:03:00 direct.mov
```

## Try it without your own footage

**Prerequisites**

Source checkout, FFmpeg and Bash or Zsh. Run the commands from the source checkout. The script creates a ten-second master and a one-second fix locally in a new practice folder, using synthetic pictures and tones.

```sh
practice=$(mktemp -d)
bash tests/fixtures.sh "$practice" --explicit-color
cd "$practice"
mv donor.mov fix.mov
hotsplice describe master.mov
hotsplice check-donor master.mov fix.mov
```

Use the [review steps above](#review-a-picture-plan-by-hand) to create the plan, inspect it, then write and verify the result.

Full decode checks 240 pictures in this example. The files stay in the practice folder so you can open them and compare the joins.
