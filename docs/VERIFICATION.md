# Verification

Hot/Splice writes a new file and checks it before it gets its final name. Hot/Splice copies the compressed frames using the movie's own list of where they're stored. It then uses FFmpeg to read the result back and compare it with the source files.

| Check | Default seam decode | Full decode |
| --- | --- | --- |
| Compressed picture bytes, timing and packet flags against the intended source | Every stored frame | Every stored frame |
| Displayed range and supported edit timing | Checked | Checked |
| Retained PCM samples, other supported track samples, timecode and metadata | Checked | Checked |
| Decoded pictures and active planes, including alpha where present | Fix plus the nearest master picture on either side, where present | Every displayed picture |

Use `--full-decode` when you want all pictures decoded and compared. Both modes always compare the compressed picture bytes. Watch the actual cut, confirm the content matches the intended correction and run any delivery checks your client requires.

## Verify a PCM repair

The saved-plan and seam-decode examples here are for picture fixes. For PCM, inspect both files and preview the change first.

```sh
hotsplice --dry-run -i master.mov -audio dialogue.wav -map-a 1.1=1.1 -at-sample 48000 dialogue-fixed.mov
```

Confirm the channel map, sample range and new filename. Then write the new movie and save a JSON report. Use a fresh name for the report as well as the movie.

```sh
hotsplice --json -i master.mov -audio dialogue.wav -map-a 1.1=1.1 -at-sample 48000 dialogue-fixed.mov > dialogue-report.json
```

Listen at both joins.

## Keep a picture repair report

After preparing `patch.json` with `plan`, use a fresh movie and report filename.

```sh
hotsplice --json apply --full-decode patch.json delivery.mov > delivery-report.json
hotsplice --json verify --full-decode patch.json delivery.mov
```

The apply result includes the verification mode, number of decoded frame pairs, elapsed phase timings and byte counts. Nothing is added to the movie to credit Hot/Splice. Keep the plan and both source files to repeat the check later.

## File attributes

Supported extended attributes are copied and checked, including the macOS quarantine attribute. If a file attribute changes afterward, `verify --json` can report a failure with `media_verified: true` and `extended_attributes_verified: false`. Native file flags have separate semantics and the verify result reports `native_file_flags_verified: false`.

## If verification fails

If verification fails during apply, the new file does not get its final name. A separate verify leaves the checked movie alone and reports the problem. If an error occurs after a file becomes visible, run verify before using it. [Troubleshooting](TROUBLESHOOTING.md) covers destination and staging failures.
