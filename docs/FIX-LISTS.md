# Fix lists: several fixes in one new master

QC sent notes. There is never just one. With a fix list, Hot/Splice™ puts 2 to 32 picture and sound fixes into one new master in a single run. It checks them all before it starts writing.

Here we'll turn a page of notes into that list. To try it first, `fixes.json` in the [practice files](FIRST-FIX.md#8-fix-the-other-two-problems) is a working example.

**Where it stops.** Fix lists work on MOV masters. An [MXF master](MXF.md) takes one fix at a time, and a CineForm master takes picture fixes only. Every sound fix in a list starts and ends with a hard cut. Hot/Splice doesn't read EDLs, marker exports or QC reports, so you type the list yourself or [have Claude write it](AGENT-SETUP.md#several-fixes-at-once).

## 1. Start from the notes

Say QC sends these:

| Note | Timecode | You export |
| --- | --- | --- |
| Name misspelled in the lower third | `01:00:04:00` to `01:00:04:23` | `title.mov`, 24 frames |
| Media offline | `01:00:06:00` to `01:00:06:11` | `shot.mov`, 12 frames |
| Buzz in the dialogue | `01:00:03:00`, one second | `dialogue.wav`, mono |

Export each fix with the [master's settings](MATCH-YOUR-EXPORT.md). Put them in one folder with a copy of the master, and open a terminal there.

## 2. Write the list

In a plain text editor, save this as `fixes.json` in that folder:

```json
[
  {"kind": "picture", "donor": "title.mov", "first": "01:00:04:00", "end": "01:00:05:00", "donor_first": 0},
  {"kind": "picture", "donor": "shot.mov", "first": "01:00:06:00", "end": "01:00:06:12", "donor_first": 0},
  {"kind": "audio", "donor": "dialogue.wav", "at": "01:00:03:00", "donor_first": 0, "samples": 48000, "map": "1.1=1.1"}
]
```

Each line in braces is one fix.

| Word | What to put |
| --- | --- |
| `kind` | `picture` or `audio` |
| `donor` | The file with the fix |
| `first` | Picture: the first frame to replace, as a timecode or a frame number |
| `end` | Picture: the frame **after** the last one to replace |
| `at` | Sound: where the fix starts |
| `samples` | Sound: how long it is. One second is `48000` at 48 kHz. |
| `map` | Sound: which channel to change, master on the left. `1.2=1.1` puts the fix on track 1, channel 2. |
| `donor_first` | Extra frames or samples to skip at the head of your export. `0` if there are none. |

`end` catches everyone once. QC gave the last bad frame as `01:00:04:23`, so `end` is one frame later, `01:00:05:00`.

Keep the quotes, commas and brackets as they are. There's a comma after every fix except the last one.

- **Mac:** in TextEdit, choose **Format > Make Plain Text** before you type, and turn off smart quotes. Curly quotes make the list unreadable.
- **Windows:** in Notepad, choose **All files** under **Save as type**, so you don't end up with `fixes.json.txt`.

## 3. Preview it

This writes nothing:

```sh
hotsplice splice-many --dry-run master.mov fixes.json all-fixed.mov
```

Each fix is listed with what it would change. For the first one in the practice files:

```text
  Master frame 96 (01:00:04:00) through frame 119 (01:00:04:23). Donor frame 0 (01:00:04:00) through frame 23 (01:00:04:23).
```

Go through it line by line against the notes. The last frame shown should be the last bad frame in the note.

## 4. Write the new master

```sh
hotsplice splice-many master.mov fixes.json all-fixed.mov
```

```text
Wrote and verified the new master.
Watch and listen to both joins, then check the new file in your own editing and QC tools before delivery.
```

Then go back down the notes and check both joins of every fix. To keep a plan you can verify against later, see [several fixes to one master](CLI.md#several-fixes-to-one-master).

## If the list is refused

No movie is written when a list is refused.

| Message | What to do |
| --- | --- |
| `This isn't a fix list or plan that Hot/Splice can read. Check it for a missing comma or bracket, or make a new plan.` | A comma, bracket or quote is wrong. Look for a missing comma between two fixes, an extra one after the last fix, or curly quotes. Saving as rich text does it too. |
| A message that starts with `Fix 2:` | The second fix has the problem. The rest of the message says what it is. |
| `Fix 2: This range doesn't fit both files.` | The range is longer than your export, or `end` isn't after `first`. |
| `Fix 3: Use kind, donor, at_sample or at, donor_first, samples and map.` | A word is missing or misspelled in the third fix. A sound fix needs every word in the message, with either `at` or `at_sample` for the start. |
| `Hot/Splice could not open the selected file.` | A `donor` name doesn't match the file. This message doesn't say which one, so check them all, and check that you're in the right folder. |
| `Picture fixes overlap.` | Two picture fixes share a frame. They can touch, so one can end where the next begins. |
| `Audio fixes overlap on the same destination track and channel.` | Two sound fixes cover the same channel at the same moment. |
| `A fix list needs 2 to 32 edits.` | For one fix, use [the ordinary command](COMMON-TASKS.md). For more than 32, make two passes. |
| `Several fixes in one pass need a QuickTime MOV master. Repair an MXF one fix at a time.` | See [MXF masters](MXF.md). |

For anything else, see [troubleshooting](TROUBLESHOOTING.md).
