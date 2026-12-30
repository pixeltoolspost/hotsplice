# Your first fix

Every finished master has one frame somebody wishes they'd caught. In this guide the frame has a name on it. The lower third says "Jonh Rivera," and it made it all the way through approvals.

We'll fix it together with Hot/Splice™, using a ten-second practice master, so nothing you care about is at risk. The text in the gray boxes comes from real runs of Hot/Splice 0.10.0 on a Mac. You don't need FFmpeg, your own footage or any experience with a terminal.

1. [Get the practice files](#1-get-the-practice-files)
2. [Open a terminal in the folder](#2-open-a-terminal-in-the-folder)
3. [Look at the master](#3-look-at-the-master)
4. [Try a fix that doesn't match](#4-try-a-fix-that-doesnt-match)
5. [Check the right one](#5-check-the-right-one)
6. [Make the fix](#6-make-the-fix)
7. [Watch both joins](#7-watch-both-joins)
8. [Fix the other two problems](#8-fix-the-other-two-problems)

## 1. Get the practice files

First [install Hot/Splice](INSTALL.md), including the step that lets you type `hotsplice` in a terminal.

Then download [hotsplice-practice.zip](https://github.com/pixeltoolspost/hotsplice/raw/main/docs/samples/hotsplice-practice.zip) (4 MB) and extract it. You get a folder called `hotsplice-practice`:

| File | What it is |
| --- | --- |
| `master.mov` | The finished master. ProRes 422, 1280 × 720, 24 fps, starting at `01:00:00:00`. |
| `title.mov` | The corrected title, one second long |
| `title-wrong.mov` | The same correction, exported as ProRes 422 LT |
| `shot.mov` | A shot that was offline in the master, 12 frames |
| `dialogue.wav` | One second of clean sound |
| `fixes.json` | A list of all three fixes, for step 8 |

The timecode is drawn into the picture, so you can always see which frame you're on.

## 2. Open a terminal in the folder

A terminal is a window where you type a command and press Return.

- **Mac:** open **Terminal** from Applications > Utilities. Type `cd` and a space, drag the `hotsplice-practice` folder into the window and press Return.
- **Windows:** open the folder in File Explorer until you can see `master.mov`. Click the address bar, type `powershell` and press Enter.
- **Linux:** open a terminal, type `cd` and a space, then the path to the folder, and press Enter.

`cd` means "go to this folder." It prints nothing when it works.

## 3. Look at the master

Type this and press Return:

```sh
hotsplice describe master.mov
```

The answer starts like this:

```text
ProRes 422 in MOV
1280 × 720 pixels, 24 fps, Progressive
240 picture frames
Picture timecode starts at 01:00:00:00
```

After that come the camera and color details stored in the file, then the audio tracks. On a real job, this is the recipe for your export. Match the codec, the size and the rate, and most refusals never happen.

If you see `command not found` instead, or Windows says `hotsplice` isn't recognized, go back to [the last steps of the install guide](INSTALL.md).

## 4. Try a fix that doesn't match

Let's get a refusal out of the way while it's harmless. `title-wrong.mov` has the right title in the wrong flavor of ProRes.

```sh
hotsplice check-donor master.mov title-wrong.mov
```

```text
The fix doesn't match the master.
Your master: ProRes 422.
Your fix: ProRes 422 LT.
To fix it: Set the codec to ProRes 422. Then export the fix again.
Export settings: https://github.com/pixeltoolspost/hotsplice/blob/main/docs/MATCH-YOUR-EXPORT.md
```

No file was written and nothing was changed. A refusal names what differs and what to set in your export. "Donor" is the command's word for your fix.

## 5. Check the right one

```sh
hotsplice check-donor master.mov title.mov
```

```text
The picture settings match. The patch fits from frame 0 through frame 216.
```

The fix can go anywhere from frame 0 to frame 216, because it's 24 frames long and the master has 240. Hot/Splice doesn't know where the title belongs. That part is yours.

## 6. Make the fix

Run `hotsplice` with nothing after it. This is guided mode. It asks for one thing at a time.

```sh
hotsplice
```

| It asks | You do |
| --- | --- |
| `Drop the finished master here and press Enter.` | Drag in `master.mov`, press Return |
| `Drop the picture fix or audio file here and press Enter.` | Drag in `title.mov`, press Return |
| `What should this fix change?` | Press Return for picture |
| `Where does the picture fix start?` | Type `01:00:04:00`, press Return |
| `Where should the new movie go?` | Press Return to save it as `master-fixed.mov` |

Then it shows you the edit before it does anything. Find these lines at the end:

```text
Would replace master frames 96 through 119 from donor frame 0.
  Starts at 01:00:04:00. Last affected frame: 01:00:04:23.
```

Below them are the full path of the new file and `Preview only.` This is the moment to compare the first and last timecode with your timeline. They're right, so type `yes`.

```text
Write this new movie? Type yes to confirm.
> yes
Fixed 24 frames starting at 01:00:04:00. Verified the rest of the picture and sound.
Watch and listen to both joins, then check the new file in your own editing and QC tools before delivery.
```

`master-fixed.mov` is now next to the original. `master.mov` still says "Jonh," because Hot/Splice never changes the file you give it.

**The same fix in one line.** Once you know the timecode, you can skip the questions. This command writes the file without stopping to ask.

```sh
hotsplice -i master.mov -patch title.mov -at 01:00:04:00 title-fixed.mov
```

Put `--dry-run` after `hotsplice` to see the preview without writing. If you run the same line twice, the second one stops with `The destination already exists. Choose a new output filename.`

## 7. Watch both joins

![Four frames from the practice master above the same four frames from the new file. The title reads Jonh Rivera in the master and John Rivera in the new file. The frames before and after it are the same.](art/first-fix.png)

Open `master-fixed.mov` in your editing app, or in QuickTime Player on a Mac. Step from `01:00:03:23` to `01:00:04:00`, then from `01:00:04:23` to `01:00:05:00`. The circle should keep moving at the same pace through both cuts.

**What Hot/Splice can't tell you.** "Verified" means the frames around the fix came from your master and the new ones came from your export. It can't tell whether you picked the right shot, spelled the name correctly or met the delivery spec. Watch the joins on every job and run your usual QC.

## 8. Fix the other two problems

The practice master has a red "MEDIA OFFLINE" card at `01:00:06:00` and a buzz in the sound at `01:00:03:00`. `fixes.json` lists those two and the title. Preview all three:

```sh
hotsplice splice-many --dry-run master.mov fixes.json all-fixed.mov
```

You'll see one entry for each fix, with its frames and timecode. Then write them all into one new master:

```sh
hotsplice splice-many master.mov fixes.json all-fixed.mov
```

```text
Wrote and verified the new master.
Watch and listen to both joins, then check the new file in your own editing and QC tools before delivery.
```

Open `all-fixed.mov`. The title, the shot and the sound are fixed. [Fix lists](FIX-LISTS.md) shows how to write a list for your own job.

## Now do it with your own master

- [Export a matching fix](MATCH-YOUR-EXPORT.md) from DaVinci Resolve, Premiere Pro, Media Composer or Final Cut Pro.
- Find your job in [common tasks](COMMON-TASKS.md).
- Have Claude [prepare the fix for you](AGENT-SETUP.md#new-to-claude-start-here). The practice files work for that too.
- If something stops you, look up the message in [troubleshooting](TROUBLESHOOTING.md).

The practice files are drawn by [a small script](samples/make-samples.py), so there's no client footage in them.
