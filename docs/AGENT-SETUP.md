# Use Hot/Splice with Claude, Codex and other AI tools

Your AI tool can look at a master, check a fix and prepare the edit. It can't write the new movie until you review the plan and type a confirmation in your own terminal.

Hot/Splice™ includes a small MCP server, which is how AI tools connect to other programs. It runs on your computer, uses the same `hotsplice` command you'd type yourself, and needs no account or network service.

**Use a sandboxed agent or an MCP-only client.** The typed confirmation doesn't prove that a person typed it. An agent with free use of your terminal and files could run Hot/Splice directly. Read [keep the agent inside the approval step](#keep-the-agent-inside-the-approval-step) before you give one shell access.

## New to Claude? Start here

**Use Hot/Splice with Claude.** Install Hot/Splice and Python 3.11 or later. Put your master and your fix in one folder, open a terminal there and run `hotsplice-agent setup --clients desktop`. Type the confirmation it shows, then ask Claude to fix your master. Nothing is written until you approve the plan yourself in your terminal. These steps need version 0.10.0 or later.

A terminal is a window where you type commands. You only need it twice: once to connect Claude, and once to approve each fix.

1. **Get Claude.** Install the [Claude desktop app](https://claude.com/download) on a Mac or Windows computer and sign in.
2. **Get Hot/Splice.** Follow [Install Hot/Splice](INSTALL.md). On a Mac, also click **Enable Terminal Commands** in the app. You also need Python 3.11 or later from [python.org](https://www.python.org/downloads/). Open a new terminal window after you install them.
3. **Make a new folder** with only a copy of your master and your exported fix. Don't use your home folder. To try it without your own footage, use the [practice files](FIRST-FIX.md#1-get-the-practice-files). Ask Claude to replace frames 96 to 119 of master.mov with title.mov.
4. **Open a terminal in that folder.** On a Mac, open Terminal, type `cd ` with a space after it, drag the folder into the window and press Return. On Windows, open the folder in File Explorer, click the address bar, type `powershell` and press Enter.
5. **Connect Claude.** Type `hotsplice-agent setup --clients desktop` and press Return. It shows the settings it will add to Claude. Type the confirmation on the last line, such as `INSTALL 21AFA7`, and press Return.
6. **Quit Claude completely and open it again.** On a Mac, press Command-Q. On Windows, right-click Claude's icon near the clock and choose **Quit**. Closing the window isn't enough. Then ask in plain words, for example: "Use Hot/Splice to check fix.mov against master.mov. If they match, replace frames 72 to 95 and save it as corrected.mov."
7. **Approve it.** Claude gives you a long command. Paste all of it into the terminal and press Return. Check the files and frames, then type the confirmation on the last line. Go back to Claude and say "Approved. Apply it."
8. **Watch both joins** in corrected.mov before you deliver it. Your original is not changed.

If something doesn't work, run `hotsplice-agent doctor` in the folder and tell Claude what it says.

## Things to ask Claude

Copy one of these and change the file names and timecodes.

**Before you export a fix**

> Look at master.mov and tell me exactly how to export my fix so it matches.

**One bad shot or title**

> Check fix.mov against master.mov. If they match, replace the frames starting at 01:00:12:00 and save it as master_v2.mov.

**A list of client notes**

> Here are my notes with timecodes, and a fix file for each. Plan them all into one new master.

**Before you send it**

> Verify master_v2.mov, tell me what changed, and list the joins I should watch.

A list of fixes works on MOV masters, with up to 32. MXF takes one fix at a time.

## What you need

- Hot/Splice, [installed](INSTALL.md) outside your media folder.
- Python 3.11 or later, also outside your media folder. Check with `python3 --version` on Mac and Linux, or `py -3 --version` on Windows. On a Mac, the Python that comes with Apple's developer tools is too old, so get a newer one from [python.org](https://www.python.org/downloads/) or Homebrew. On Windows, include the Python Launcher. There are no Python packages to install.
- A folder on a local drive with the master and fix inside. This is the workspace. The AI tool can read media only in this folder. Links to files somewhere else are refused.

## Set it up

1. Open a terminal in your media folder.

   ```sh
   cd /path/to/your/media
   ```

2. Run setup for the tool you use. You can list more than one, such as `--clients claude codex`. With no `--clients`, setup looks for the tools you have. Claude Desktop always needs `--clients desktop`.

   | Tool | Command |
   | --- | --- |
   | Claude Code | `hotsplice-agent setup --clients claude` |
   | Claude Desktop, on Mac or Windows | `hotsplice-agent setup --clients desktop` |
   | Codex | `hotsplice-agent setup --clients codex` |
   | Cursor | `hotsplice-agent setup --clients cursor` |
   | VS Code with Copilot | `hotsplice-agent setup --clients vscode` |
   | Gemini CLI | `hotsplice-agent setup --clients gemini` |
   | Devin | `hotsplice-agent setup --clients devin` |

   On Windows, if you skipped the PATH step, use the full path, such as `C:\Tools\Hotsplice\hotsplice-agent.cmd setup --clients claude`. On Linux without the installer, use the path to `payload/hotsplice-agent`.

3. Read the list of files it will change. Type the confirmation it shows, such as `INSTALL 21AFA7`. Add `--print` to the command to see the changes without making any.
4. Restart the AI tool, or open it in this folder. Accept its prompts to trust the folder and the Hot/Splice server.
5. Check the connection.

   | Tool | How to check |
   | --- | --- |
   | Claude Code | Type `/mcp`. You should see `hotsplice` connected. |
   | Codex | Type `/mcp`, or run `codex mcp list` in the folder. |
   | Claude Desktop | Open the tools menu in a new chat and look for `hotsplice`. |
   | Any of them | Run `hotsplice-agent doctor` in the folder. |

Setup covers one folder. Run it again for each new media folder. Claude Desktop uses one folder at a time, so run `hotsplice-agent uninstall` in the old folder before you set up another.

### Claude Desktop extension

The extension connects Claude Desktop without the setup command. You still approve each fix in a terminal. Use the extension or the setup command, not both. If you already ran setup for Claude Desktop, run `hotsplice-agent uninstall` in that folder first.

1. Install [Hot/Splice](INSTALL.md) and [Python 3.11 or later](https://www.python.org/downloads/). On a Mac, drag Hot/Splice to **Applications**.
2. Make a new folder with only your master and your fix.
3. Download [`hotsplice.mcpb`](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.0/hotsplice.mcpb) from the release page and double-click it. If Claude doesn't open it, go to **Settings > Extensions > Advanced settings > Install Extension** in Claude and choose the file.
4. For **Media folder**, choose the folder you made. On Windows, also choose `hotsplice.exe` in your Hot/Splice folder. On a Mac, leave that setting empty.
5. Turn the extension on, start a new chat and ask for your fix.

To use another folder, change **Media folder** in the extension's settings.

## First approved fix

1. **Ask for the fix.** Put the master and the fix in the folder, then ask something like this:

   > Use Hot/Splice to describe master.mov and check fix.mov. If they match, plan to replace frames 72 to 95 of the master with the first 24 frames of the fix. Save it as corrected.mov and show me the approval command.

2. **Approve it yourself.** Open a separate terminal and paste the command the AI tool gives you. On Windows, PowerShell and Command Prompt both work. Check the files, frames, timecode and output name. If they're right, type the confirmation exactly as shown, such as `APPROVE 19DACC`. Anything else leaves the plan unapproved.

   These are the lines to read. This is the practice master, with its title fix:

   ```text
   Master     'master.mov'
   Donor      'title.mov'
   Picture    Master frames 96 to 119, donor frames 0 to 23
   Timecode   01:00:04:00 to 01:00:04:23 (inclusive)
   Audio      Keep all master channels
   Output     'corrected.mov'
   ```

   After you type the confirmation, it says `Approved for one apply.`

   ![A terminal showing the pasted approval command, the files, frames, timecode and output name to check, the typed confirmation, and Approved for one apply.](art/claude-approve-fix.png)

3. **Ask for the new movie.** Say "Apply the approved plan and verify corrected.mov." Hot/Splice writes a new file, checks it, and only then gives it its final name.
4. **Watch both joins.** Then check the new file in your own editing and QC tools before delivery.

Checks and writes take longer for bigger files. `inspect` reads the whole master, which can take a long time for a feature, so ask for `describe` when you just need the settings.

Other things to ask:

- "Check this fix. If something doesn't match, tell me what to change in the export."
- "Which frame is `01:02:59;20` in this master?" Add the slate offset if there is one.
- "How far along is that job?" or "Cancel that job."
- "Use `fixes.json` to plan all of these fixes to master.mov." See [several fixes](#several-fixes-at-once).

## How approval works

- **One approval, one movie.** An approval covers the exact files, frames, output name and checks you saw. If the master, the fix or Hot/Splice changes after that, the plan is refused and you make a new one.
- **It expires.** A plan waits 24 hours for approval. After you approve it, you have 24 hours to apply it once. To take back an approval you haven't used, run `hotsplice-agent revoke PLAN_ID`.
- **It never replaces a file.** The output name must be new. It must end in `.mov` for a MOV master or `.mxf` for an MXF master.
- **Saying yes in chat does nothing.** The approval command only accepts an answer typed in a terminal. There's no MCP tool for it.
- **AI tools can't accept a levels warning.** If a fix looks like it was exported at the wrong [picture levels](MATCH-YOUR-EXPORT.md#data-levels), planning stops with the reason. Export the fix again. If the change is intended, write that fix yourself with `hotsplice` and accept it there.
- **An unmounted drive cancels it.** If you eject and remount the drive that holds the workspace, plans you haven't used are withdrawn. Make a new plan.

## Several fixes at once

For 2 to 32 fixes to one MOV master, save a [fix list](FIX-LISTS.md) in the workspace and ask the AI tool to plan it. You review every fix and approve them together. An MXF master takes one picture fix at a time, and a CineForm master takes picture fixes only.

The AI tools don't plan a single sound fix. Use [`hotsplice -audio`](CLI.md#replace-pcm-audio) for that, or include it in a list with another fix.

## The tools your AI tool gets

| MCP tool | What it does | Inputs |
| --- | --- | --- |
| `describe` | Shows a master's picture format, timecode and tracks | `input` |
| `inspect` | Shows technical details and the file's checksum. Reads the whole file. | `input` |
| `check_donor` | Checks that a fix matches the master, and lists the export settings if it doesn't | `master`, `donor` |
| `timecode` | Finds the frame for a timecode | `input`, `label`, optional `slate_offset` in frames |
| `plan` | Prepares one picture fix for your approval | `master`, `donor`, `first`, `end`, `donor_first`, `destination`, optional `full_decode` |
| `plan_many` | Prepares 2 to 32 fixes for one approval | `master`, `fixes`, `destination`, optional `full_decode` |
| `apply` | Writes and checks the movie from a plan you approved | `plan_id` |
| `verify` | Checks the new movie again | `plan_id` |
| `job_status` | Shows progress and the result | `job_id` |
| `cancel_job` | Stops a job. A movie that's already finished stays where it is. | `job_id` |

Frames count from 0, and `end` is the frame after the last one replaced. `full_decode` compares every picture instead of the fix and the pictures beside it. `plan`, `plan_many`, `apply` and `verify` start a job and return right away, so the AI tool checks `job_status` until it finishes.

## Set up a client by hand

Use this for a client that isn't listed, or if you'd rather edit the settings yourself. Any client that can start a local (stdio) MCP server works. The command is `hotsplice-agent` with these arguments:

```text
hotsplice-agent --root /path/to/your/media serve
```

Use full paths. `hotsplice-agent setup --print --clients claude` shows a complete entry for your computer that you can copy.

**Claude Code**, from the media folder:

```sh
claude mcp add --scope project hotsplice -- ~/.local/bin/hotsplice-agent --root "$PWD" serve
```

**Codex**, for every folder you open:

```sh
codex mcp add hotsplice -- ~/.local/bin/hotsplice-agent --root "$PWD" serve
```

Codex stops waiting for slow tools after a short time. For long masters, add `tool_timeout_sec = 14410` under `[mcp_servers.hotsplice]` in `~/.codex/config.toml`.

**Claude Desktop and most other clients** use this JSON. In Claude Desktop, open **Settings > Developer > Edit Config**. Desktop apps don't use your terminal's PATH, so name Python directly. `command -v python3` shows where yours is. On Linux, the Hot/Splice files are in `~/.local/share/hotsplice`.

```json
{
  "mcpServers": {
    "hotsplice": {
      "command": "/opt/homebrew/bin/python3",
      "args": ["-I", "/Applications/Hot-Splice.app/Contents/Resources/agent/hotsplice_agent.py",
               "--hotsplice", "/Applications/Hot-Splice.app/Contents/Resources/hotsplice",
               "--root", "/Users/you/Movies/fixes", "serve"]
    }
  }
}
```

On Windows, use the Python Launcher and double backslashes. `where.exe py` shows where yours is.

```json
{
  "mcpServers": {
    "hotsplice": {
      "command": "C:\\Windows\\py.exe",
      "args": ["-3", "-I", "C:\\Tools\\Hotsplice\\agent\\hotsplice_agent.py",
               "--hotsplice", "C:\\Tools\\Hotsplice\\hotsplice.exe",
               "--root", "D:\\Media\\fixes", "serve"]
    }
  }
}
```

## Update

Install the new version of [Hot/Splice](INSTALL.md) in the same place, then run the same `hotsplice-agent setup` command in each media folder and restart the AI tool. Setup replaces its own entries and keeps the other tools you connected. Make a new plan for any fix you hadn't applied, because plans only work with the copy of Hot/Splice that made them.

If you used the AI tools on Windows with 0.9.0, [do this first](../SECURITY.md#fixed-in-0100).

## Uninstall

Run this in each media folder before you remove Hot/Splice. Review the list, then type the confirmation.

```sh
hotsplice-agent uninstall
```

It removes the entries and files that setup added and keeps your other settings. If you edited one of them, it leaves that one and tells you. Remove servers you added by hand with `claude mcp remove hotsplice`, `codex mcp remove hotsplice` or your client's settings.

Your approval history stays in a private folder. Delete it if you don't need it:

- Mac: `~/Library/Application Support/hotsplice/agent`
- Windows: `%LOCALAPPDATA%\hotsplice\agent`
- Linux: `~/.local/state/hotsplice/agent`

## If something goes wrong

Start with `hotsplice-agent doctor` in the media folder. It checks the command, the approval folder and the client files.

| What you see | What to do |
| --- | --- |
| **Install Python 3.11 or later from python.org** | Install or update Python, then open a new terminal. If Python is inside the media folder, move it. |
| **Use a folder that holds only your media** | You're in your home folder. Put the master and fix in a folder of their own and open the terminal there. |
| **Claude Desktop is already connected to Hot/Splice** | Run `hotsplice-agent uninstall` in the folder it names, then run setup again. |
| **The media folder can't be opened** | Connect the drive and ask again. If you moved the folder, run setup in its new place. |
| **Choose your media folder in the Hot/Splice extension settings** | In Claude, open the extension's settings and choose a folder for **Media folder**. |
| **Approve this plan in a separate local terminal before applying it** | Claude tried to write the movie before you approved it. Paste the approval command into your own terminal, type the confirmation, then ask again. |
| **Hot/Splice wasn't found** | On a Mac, drag it to Applications. On Windows, choose `hotsplice.exe` in the extension settings. |
| `hotsplice-agent` isn't found | Repeat the PATH step for your system in the [install guide](INSTALL.md). |
| The AI tool doesn't list Hot/Splice | Open it in the folder where you ran setup, trust the folder, and restart it. For a hand-made entry, use full paths. |
| **Run this command in a local terminal** or **Open a separate local terminal** | Setup and approval need an answer typed by you. Run the command in your own terminal window. |
| **Use a path inside the media workspace** | Move the file into the folder. Links and `..` are refused. |
| **Name the new movie to match the master** | End the output name in `.mov` for a MOV master or `.mxf` for an MXF master. |
| The plan expired, was used, or the inputs changed | Ask for a new plan and approve that one. |
| The plan stops with a picture levels warning | Export the fix again at the master's levels. See [data levels](MATCH-YOUR-EXPORT.md#data-levels). |
| The destination folder is refused | On Mac and Linux, use a drive with hard links, such as APFS, Mac OS Extended or ext4. An exFAT drive can't give the finished file its name safely. |
| The AI tool times out on a big master | Ask it to use `describe`, or raise the tool timeout in its settings. |
| Setup says a settings file isn't valid JSON | Remove comments and trailing commas, or [add the server by hand](#set-up-a-client-by-hand). |
| A job was interrupted by a restart or power loss | Check its status, then run `doctor`. If the write had started, make a new plan. |

## Use it without MCP

`hotsplice-agent` can do everything the MCP tools do. Your own scripts can use it with the same approval step.

```sh
hotsplice-agent describe master.mov
hotsplice-agent check-donor master.mov fix.mov
hotsplice-agent timecode master.mov 01:00:03:00 --slate-offset 0
hotsplice-agent plan master.mov fix.mov 72 96 0 corrected.mov --wait
hotsplice-agent approve PLAN_ID
hotsplice-agent apply PLAN_ID
hotsplice-agent job-status JOB_ID
hotsplice-agent verify PLAN_ID
```

| Command | What it does |
| --- | --- |
| `describe FILE`, `inspect FILE` | Show a movie's settings or technical details |
| `check-donor MASTER FIX` | Check that a fix matches |
| `timecode FILE LABEL [--slate-offset FRAMES]` | Find the frame for a timecode |
| `plan MASTER FIX FIRST END FIX_FIRST OUTPUT [--wait] [--full-decode]` | Prepare one picture fix |
| `plan-many MASTER FIXES.json OUTPUT [--wait] [--full-decode]` | Prepare 2 to 32 fixes |
| `approve PLAN_ID`, `revoke PLAN_ID` | Review and approve a plan, or withdraw it |
| `apply PLAN_ID`, `verify PLAN_ID` | Write and check the movie, or check it again |
| `job-status JOB_ID`, `cancel-job JOB_ID` | Follow or stop a job |
| `setup [--clients …] [--desktop-config FILE] [--print] [--print-deny-rules]` | Connect AI tools, or preview the changes |
| `uninstall [--print]` | Disconnect them |
| `doctor` | Check the setup |
| `serve` | Start the MCP server. Clients run this for you. |
| `bundle desktop FILE.mcpb --version VERSION` | Make a Claude Desktop extension file |
| `bundle gemini FILE.zip --version VERSION` | Make a Gemini CLI extension |

Three options go before the command. `--root FOLDER` sets the media folder, which is otherwise the current one. `--hotsplice PATH` picks a different `hotsplice` command. `--state FOLDER` moves the private approval folder. Use the same three for every step of a fix. `--json` prints results for a script.

`plan`, `apply` and `verify` start a job and return its ID. With `--wait`, planning finishes before the command returns and prints the approval command. Press Ctrl+C while it waits to cancel the job.

From a source checkout, use `python3 agent/hotsplice_agent.py --hotsplice /path/to/hotsplice` in place of `hotsplice-agent`.

## Keep the agent inside the approval step

The approval step protects you only if the agent can't go around it. Someone, or something, with full use of your account can type in your terminal, edit the approval records or run `hotsplice` directly.

- Prefer a client that only has MCP tools, or run the agent in a sandbox.
- Keep commands that write out of the agent's shell. These are `apply`, picture splices (`-i … -patch`), audio writes (`-audio`), `splice-many`, `batch` and guided mode.
- Keep the approval folder, the client settings and the Hot/Splice files out of its write access.
- Use a media folder that other programs aren't moving or replacing while a job runs.

`hotsplice-agent setup --print-deny-rules` prints rules for Claude Code, Codex and Gemini CLI that block the approval command, `--accept-levels` and the commands that write. It doesn't change your settings. They catch the usual ways of typing those commands, so use them with a sandbox.

- Claude Code reads them from `.claude/settings.local.json`. Add the deny entries to the ones you have. [Claude Code permissions](https://code.claude.com/docs/en/permissions)
- Codex reads them from `.codex/rules/` in a trusted project. [Codex rules](https://learn.chatgpt.com/docs/agent-configuration/rules)
- Gemini CLI reads them from `.gemini/policies/` in your home folder. [Gemini CLI policy engine](https://geminicli.com/docs/reference/policy-engine/)

[Managed system approval](MANAGED-APPROVAL.md) uses Touch ID or Windows Hello. It isn't part of this release.

### What Hot/Splice checks

Each plan records the checksums of the master and fix, the range, the audio kept, the output name and the checks to run. Before writing, Hot/Splice opens the files again and compares them with the plan. It writes to a temporary file beside the destination, checks it, then gives it the final name in one step that can't replace an existing file. The drive needs hard links for that step on Mac and Linux.

`..`, links, device names and Windows alternate data streams are refused. To limit storage, Hot/Splice may remove the records of older used plans. `doctor` lists temporary folders left behind by an interrupted job.

## Client files

Setup writes only these files. It keeps a private copy of a JSON file it changes, so uninstall can restore it if nothing else has changed.

| Client | Settings | Instructions |
| --- | --- | --- |
| Claude Code | `.mcp.json` | `.claude/skills/hotsplice/SKILL.md` |
| Codex | `.codex/config.toml` | `.agents/skills/hotsplice/SKILL.md` |
| Claude Desktop | `claude_desktop_config.json` in Claude's settings folder, or the file you name with `--desktop-config` | Use the examples above |
| Cursor | `.cursor/mcp.json` | `.cursor/rules/hotsplice.mdc` |
| VS Code with Copilot | `.mcp.json` | `.github/copilot-instructions.md` |
| Gemini CLI | `.gemini/settings.json` | `GEMINI.md` |
| Windsurf | Add the server by hand | `.windsurf/rules/hotsplice.md` |
| Devin | `.devin/mcp_config.json` | `.devin/rules/hotsplice.md` |

The [formats folder](../agent/formats/) has the same instructions for other clients, including `AGENTS.md`, `llms.txt`, a Claude Code plugin marketplace and a Gemini extension. `bundle desktop` makes the [Claude Desktop extension](#claude-desktop-extension). Extract a Gemini bundle and run `gemini extensions link` on its `hotsplice` folder.

Maintainers can rebuild that folder with `python3 agent/generate_formats.py` and check it with `python3 agent/generate_formats.py --check`.

## Format references

[Agent Skills](https://agentskills.io/specification) · [AGENTS.md](https://agents.md/) · [llms.txt](https://llmstxt.org/) · [MCP stdio](https://modelcontextprotocol.io/specification/2026-07-28/basic/transports/stdio) · [Local MCP servers](https://modelcontextprotocol.io/docs/develop/connect-local-servers) · [MCP bundle manifest](https://github.com/modelcontextprotocol/mcpb/blob/main/MANIFEST.md)

[Claude Code MCP](https://code.claude.com/docs/en/mcp) · [Claude Code plugins](https://code.claude.com/docs/en/plugins/manifest-reference) · [Claude Code marketplaces](https://code.claude.com/docs/en/plugins/create-marketplace) · [Codex MCP](https://developers.openai.com/codex/mcp) · [Codex skills](https://developers.openai.com/codex/skills) · [Cursor MCP](https://cursor.com/docs/context/mcp) · [Cursor rules](https://cursor.com/docs/context/rules) · [VS Code MCP](https://code.visualstudio.com/docs/agents/reference/mcp-configuration) · [Copilot instructions](https://docs.github.com/en/copilot/how-tos/configure-custom-instructions/add-repository-instructions) · [Gemini context](https://geminicli.com/docs/cli/gemini-md/) · [Gemini MCP](https://geminicli.com/docs/tools/mcp-server/) · [Gemini extensions](https://geminicli.com/docs/extensions/reference/) · [Windsurf rules](https://docs.windsurf.com/windsurf/cascade/memories) · [Devin configuration](https://docs.devin.ai/cli/reference/configuration/global-vs-local)
