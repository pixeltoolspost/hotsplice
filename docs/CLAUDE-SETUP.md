# Set up Hot/Splice with Claude

You tell Claude what to fix in plain words. Claude checks your files and prepares the edit, you approve it, and Hot/Splice™ writes a new master. Your original is never changed.

You don't need any experience with AI tools or typed commands. We'll set it up together, then make one safe fix with practice files.

**What you need**

- A Mac with macOS 13 or later, or a 64-bit PC with Windows 10 or later. On Linux, [use Claude Code](AGENT-SETUP.md#set-it-up).
- A Claude account. The [Free plan](https://claude.com/pricing) works, within its usage limits.
- Hot/Splice 0.10.0 or later.

**What Claude sees.** Your movies stay on your computer. Claude gets file names, technical details such as codec and timecode, and whatever you type. Check that your client allows that before you use it on their job. Don't drag movies into the chat.

## Install three things

### 1. Install the Claude app

Download it from [claude.com/download](https://claude.com/download), open the file, then sign in. Claude in a web browser can't do this part.

**You should see** a box where you can type a message to Claude.

### 2. Install Python

Python is a free program that connects Claude to Hot/Splice. You won't have to use it yourself.

- **Mac:** download it from [python.org/downloads](https://www.python.org/downloads/), open the file and follow the installer.
- **Windows:** download the **Python install manager** from [python.org/downloads](https://www.python.org/downloads/), open it and click **Install**. Then open **Start**, type `powershell` and press Enter. In the window that opens, type `py -3 --version` and press Enter. The first time, this downloads Python. If it asks about PATH, either answer is fine.

**You should see** a message on a Mac that the install was successful. On Windows, the last line should be `Python 3.11` or a higher number.

### 3. Install Hot/Splice

Already have Hot/Splice? Follow [Upgrade to 0.11.0](INSTALL.md#upgrade-to-0110) before continuing.

- **Mac:** download the [Mac DMG](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.11.0/hotsplice-0.11.0-macos-universal.dmg), open it and drag **Hot/Splice** to **Applications**. Open it from Applications once. If your Mac asks, click **Open**.
- **Windows:** download the [Windows ZIP](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.11.0/hotsplice-0.11.0-windows-x64.zip), right-click it and choose **Extract All**. Move the extracted folder somewhere it can stay, such as Documents.

**You should see** a small Hot/Splice window with two buttons on a Mac. Close it. Claude doesn't need either button. On Windows, you should see `hotsplice.exe` in the folder, or one folder further in.

## Connect Claude

### 4. Get the practice files

Download [hotsplice-practice.zip](https://github.com/pixeltoolspost/hotsplice/raw/main/docs/samples/hotsplice-practice.zip) and extract it. Move the `hotsplice-practice` folder to **Movies** on a Mac or **Videos** on Windows.

**You should see** `master.mov` and `title.mov` in that folder.

### 5. Add Hot/Splice to Claude

Download [hotsplice.mcpb](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.11.0/hotsplice.mcpb) and double-click it. Click **Install**, then confirm.

If Claude doesn't open the file, go to **Settings > Desktop app** in Claude and click **Manage** next to **Extensions**. Some versions have **Extensions** in the Settings list instead. Drag `hotsplice.mcpb` onto that page.

**You should see** Hot/Splice in the list on the **Extensions** page.

### 6. Choose your folder

Claude asks for this while it installs. If it doesn't, click Hot/Splice on the **Extensions** page.

- **Media folder:** choose `hotsplice-practice`. Hot/Splice only opens movies in this folder.
- **hotsplice.exe (Windows only):** on Windows, choose `hotsplice.exe` from step 3. On a Mac, leave it empty.

Save it. If Hot/Splice has an on/off switch, turn it on.

**You should see** your folder next to **Media folder**.

### 7. Check that it works

Start a new chat. If Claude offers **Chat** and **Cowork**, choose **Chat**. Send this:

> Use Hot/Splice to describe master.mov.

Claude asks before it uses Hot/Splice. Click **Allow once**. If your Mac asks to let Claude open the folder, click **Allow**.

**You should see** Claude tell you it's ProRes 422, 1280 × 720, 24 fps, starting at `01:00:00:00`. You're connected.

## Make your first fix

The practice master has a name spelled "Jonh Rivera." `title.mov` is the corrected title.

### 8. Ask for the fix

> Use Hot/Splice to check title.mov against master.mov. If they match, plan to put it in at 01:00:04:00 and save it as corrected.mov. Then show me the approval command.

**You should see** a summary and one long command. Nothing has been written yet.

### 9. Approve it yourself

**Allow once** only lets Claude use Hot/Splice. Writing a new movie needs your approval in a separate window, where Claude can't answer for you.

1. **Open the window.** On a Mac, press Command-Space, type `terminal` and press Return. On Windows, open **Start**, type `powershell` and press Enter.
2. **Paste the command.** Copy all of it from Claude, paste it into that window and press Return.

   Your Mac may say **Possible malware, Paste blocked**. Take it seriously. Only click **Paste Anyway** if all of these are true:

   - You asked Hot/Splice for this command in this chat, just now.
   - It's a single line.
   - It starts with the path to Python, and soon after has a path ending in `hotsplice_agent.py`.
   - It ends with `approve` and a long code, with nothing after it.
   - It has no `curl`, `;`, `&`, `|` or `$(` in it.

   If anything is different, don't paste it. [Ask us](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) first.

3. **Read these lines.** Check the file names, the timecode and the new name. "Donor" means your fix.

   ```text
   Master     'master.mov'
   Donor      'title.mov'
   Picture    Master frames 96 to 119, donor frames 0 to 23
   Timecode   01:00:04:00 to 01:00:04:23 (inclusive)
   Audio      Keep all master channels
   Output     'corrected.mov'
   ```

4. **Type the approval.** The last line says something like `Type APPROVE 3F1660 to approve this plan.` Type `APPROVE` and your own code, in capitals, then press Return. If anything looks wrong, close the window instead. Nothing is written.

**You should see** `Approved for one apply.`

![A terminal with the pasted command, the files, timecode and output name to check, the typed approval, and Approved for one apply.](art/claude-approve-fix.png)

### 10. Get the new movie

Go back to Claude and send this:

> Approved. Apply it, then verify the new movie.

**You should see** `corrected.mov` in the practice folder. Open it and watch the start and end of the fix, at `01:00:04:00` and `01:00:05:00`. The title now says "John Rivera."

## Use it on your own job

1. Make a new folder with a copy of your master and your exported fix. Don't use your whole home folder.
2. Open Hot/Splice on Claude's **Extensions** page and change **Media folder** to the new one.
3. Start a new chat and ask. Always check the new file in your own editing and QC tools before delivery.

### Things to ask Claude

Change the file names and timecodes to yours.

> Use Hot/Splice to look at master.mov and tell me exactly how to export my fix so it matches.

> Use Hot/Splice to check fix.mov against master.mov. If they match, plan to replace the frames starting at 01:00:12:00 and save it as master_v2.mov.

For several fixes at once, first save a [fix list](FIX-LISTS.md) named `fixes.json` in the same folder.

> Use Hot/Splice to plan the fixes in fixes.json into one new master called master_v2.mov.

In the same chat, after the new file is written:

> Verify the new movie, tell me what changed, and list the joins I should watch.

You can put up to 32 fixes in one master.

## If something goes wrong

If a message isn't here, paste it into the chat and ask Claude what to do next.

| What you see | What to do |
| --- | --- |
| Claude asks you to upload the movie, or says it can't open your files | Start your message with "Use Hot/Splice to". Then click **+** by the message box, open **Connectors** (or **Plugins**), and check that Hot/Splice is there and on. |
| Hot/Splice isn't in that list | Quit Claude completely and open it again. On a Mac, press Command-Q. On Windows, right-click Claude's icon near the clock and choose **Quit**. |
| There's no **Extensions** page in Settings | On a work account, your company may have turned extensions off. Ask whoever manages Claude there. |
| Hot/Splice won't connect, or you see **Hot/Splice needs Python 3.11 or later** | Do step 2 again, then quit Claude completely and open it. |
| **Hot/Splice wasn't found** | On a Mac, drag Hot/Splice to **Applications**. On Windows, choose `hotsplice.exe` as in step 6. |
| **Choose your media folder in the Hot/Splice extension settings** | Do step 6 again. |
| **Use a folder that holds only your media** | You chose your home folder. Put the master and fix in a folder of their own and choose that. |
| **The media folder … can't be opened** | Connect the drive, or choose the folder again if you moved it. |
| A file **was not found** | Check the spelling, and that the file is directly inside your media folder. |
| **The fix doesn't match the master** | Claude shows which export setting to change. Export the fix again. [Match your export](MATCH-YOUR-EXPORT.md) has the settings for each editing app. |
| **Approve this plan in a separate local terminal before applying it** | Claude tried to go ahead without your approval. Do step 9, then ask again. |
| **The plan was left unapproved** | The code didn't match. Paste the command again and type the new code it shows, including `APPROVE`. |
| **This plan has already been approved or used**, or it expired | Ask Claude for a new plan and approve that one. |

Still stuck? [Tell us what you see](https://github.com/pixeltoolspost/hotsplice/issues/new/choose), or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com). GitHub is public, so leave out client names and footage.

## Update or remove it

- **Upgrade:** follow [Upgrade to 0.11.0](INSTALL.md#upgrade-to-0110). Do not rerun an older installer. After checking the command version, download the new `hotsplice.mcpb` and do step 5 again. Claude doesn't update it for you.
- **Remove:** remove Hot/Splice on Claude's **Extensions** page.

Using Codex, Cursor, Claude Code or another AI tool? See [other AI tools](AGENT-SETUP.md#set-it-up).
