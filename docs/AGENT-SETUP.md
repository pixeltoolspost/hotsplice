# Hot/Splice for Claude Code, Codex and other agents

**Use a sandboxed agent or an MCP-only client.** Typed confirmation does not prove human presence. Keep native writes out of the agent’s shell, including `apply`, direct picture splices (`-i ... -patch`), audio writes (`-audio`), `splice-many`, `batch` and the interactive guide. Protect the terminal confirmation command, approval state and client configuration. Hot/Splice uses typed terminal confirmation. [Managed system approval](MANAGED-APPROVAL.md) isn't part of this release.

The MCP server prepares and applies one picture fix, or a list of 2 to 32 picture and PCM fixes. For a single PCM fix, use the native CLI yourself. If you set this up on Windows with 0.9.0, [update first](../SECURITY.md#fixed-in-0100). The free local MCP server runs against the same Hot/Splice CLI as the companion commands. This implementation uses Python 3.11 or newer and its standard library on macOS, Windows and Linux. It needs the native Hot/Splice executable and the `agent` folder from this checkout. There are no Python packages, package managers, provider accounts or network services to install for the server.

## First approved fix

Allow four interactions after the native CLI is built. Setup and the approval step each include one local terminal confirmation. Media checks and writes take time proportional to the input and verification mode. Inspect reads the entire file to compute its hash and can run for up to four hours. A client may time out sooner.

1. **Set up the workspace.** Open a terminal in the folder containing a finished master and a matching donor. Run the command below. Setup detects installed project clients or accepts explicit selections with `--clients claude codex`. Review the displayed paths and entries, then type the confirmation shown. Use `--print` to preview without changes.

   ```sh
   python3 /path/to/hotsplice/agent/hotsplice_agent.py --hotsplice /path/to/bin/hotsplice setup
   ```

   If `python3` is older than 3.11, use the newer interpreter's command, such as `python3.12`. On Windows use the installed companion launcher or the absolute paths to Python and `hotsplice.exe`. Quote paths containing spaces. Use an absolute native executable path outside the media workspace. You can omit `--hotsplice` when the executable is available through an absolute PATH entry outside the workspace. To troubleshoot, run the same command with `doctor` instead of `setup`.

2. **Ask the agent to prepare a fix.** Open Claude Code or Codex in that same folder and accept the client's workspace and MCP trust prompts. Ask:

   > Use Hot/Splice to describe master.mov and check donor.mov. If compatible, plan to replace zero-based master frames 2 through 4 inclusive with donor frames 2 through 4. Use corrected.mov and show me the exact local approval command.

3. **Approve the plan in a separate terminal.** Run the returned command yourself. Review the master, donor, frame ranges, audio treatment, destination, resolved CLI path and verification mode. Type the confirmation shown in your terminal. Chat approval does not authorize a write, and an agent's approval doesn't replace yours. An unconfirmed plan expires after 24 hours. Approval opens a new 24-hour window for one apply. Use `revoke PLAN_ID` to withdraw an unused confirmation. A published output can still be verified after that window.

4. **Ask the agent to finish.** Say, “Apply the approved plan and verify corrected.mov. Tell me the final job state.” Hot/Splice waits for verification before publishing the output. The agent can check progress, request cancellation, and separately verify the published movie. Verification shows what was copied. Watch both joins and check the new file in your own editing and QC tools before delivery.

Other requests you can try:

- “Describe the master and check this donor. If the settings differ, tell me how to export the replacement.” The CLI reports donor render settings when it can read the master.
- “Resolve `01:02:59;20` in this drop-frame master with a +1 frame slate offset.” Resolve using the file's own timecode and timecode mode. Use three frame digits for 100 fps or faster.
- “Show the status of this job and cancel it if it is still running.” Cancellation wins if requested before publication. After publication, the job remains successful and the file stays where it is.

For several repairs to one movie, put the [fix list](CLI.md#several-fixes-to-one-master) and all
donors inside the media workspace. Call MCP `plan_many` with `master`, `fixes` (the JSON file),
`destination`, and optional `full_decode`. Poll `job_status` and show every resolved edit.
Give the operator the returned terminal command. One terminal approval binds every fix, the
master, the donors, the destination and verification mode. Then use `apply` and `verify`
with that plan ID. The companion CLI offers the same workflow through `plan-many --wait`.

## Run without MCP

Use the same companion entry point, workspace, executable and state folder for every command. In these examples, `AGENT_SCRIPT` stands for the path to `agent/hotsplice_agent.py`. Add `--hotsplice PATH` and `--root PATH` before the command if needed. On Windows use the installed companion launcher or the absolute path to Python.

```sh
python3 AGENT_SCRIPT describe master.mov
python3 AGENT_SCRIPT inspect master.mov --json
python3 AGENT_SCRIPT check-donor master.mov donor.mov --json
python3 AGENT_SCRIPT timecode master.mov '01:00:00:00' --slate-offset 0
python3 AGENT_SCRIPT plan master.mov donor.mov 2 5 2 corrected.mov --json
python3 AGENT_SCRIPT job-status PLAN_JOB_ID
python3 AGENT_SCRIPT approve PLAN_ID
python3 AGENT_SCRIPT apply PLAN_ID
python3 AGENT_SCRIPT job-status JOB_ID
python3 AGENT_SCRIPT verify PLAN_ID
python3 AGENT_SCRIPT job-status VERIFY_JOB_ID
```

Planning returns a job ID immediately. Poll for the plan and terminal command, or add `--wait` to print it when planning finishes. The plan range is zero-based and half-open. Frames `2 5` replace three pictures. The final three commands query apply, start a new verification job and query verification using its own job ID. Run `cancel-job JOB_ID` for an active job. Add `--full-decode` to `plan` to include full picture decoding in both apply and verify. Job results preserve CLI JSON and progress estimates when available. `hotsplice --json` separately exposes the native media commands, including native `apply PLAN OUTPUT` and `verify PLAN OUTPUT`. Use the companion workflow for agent-mediated writes.

## Client files

Use the client's trusted local workspace. Setup previews managed entries, instruction text and any JSON reformatting. It saves original JSON bytes privately so uninstall can restore them if the file is otherwise unchanged. It preserves ownership and mode for existing POSIX files, and uses Windows file replacement to retain existing file permissions. New files follow local defaults, with a private setup record. [Windows file replacement](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-replacefilew) Review your client’s sandbox settings before starting. Run `uninstall` with the same workspace and state options to remove the tracked entries. It preserves other settings and leaves folders and approval history untouched. Uninstall skips edited managed entries and removes the other entries. It lists edits that need review. Use strict JSON files with automatic setup. For a file with comments or trailing commas, start in a fresh workspace or add the server manually using the stdio launch arguments above.

| Client | Configuration written by setup | Instructions |
| --- | --- | --- |
| Claude Code | `.mcp.json` | `.claude/skills/hotsplice/SKILL.md` |
| Codex | `.codex/config.toml` | `.agents/skills/hotsplice/SKILL.md` |
| Claude Desktop | Local `claude_desktop_config.json` | Use the examples above |
| Cursor | `.cursor/mcp.json` | `.cursor/rules/hotsplice.mdc` |
| VS Code with Copilot | `.mcp.json` | `.github/copilot-instructions.md` |
| Gemini CLI | `.gemini/settings.json` | `GEMINI.md` |
| Windsurf | | `.windsurf/rules/hotsplice.md` |
| Devin | `.devin/mcp_config.json` | `.devin/rules/hotsplice.md` |

`setup --clients desktop` targets Claude Desktop's configured location on macOS or Windows. Pass `--desktop-config PATH` to use a different file. Restart the app after setup. Other MCP clients can start the same local stdio server with Python and the arguments `AGENT_SCRIPT --root WORKSPACE --hotsplice CLI_PATH serve`.

The generated [formats folder](../agent/formats/) contains standalone `AGENTS.md`, `llms.txt`, client instructions, the local Claude Code plugin marketplace and a Gemini extension template. To make a local desktop bundle, run `bundle desktop hotsplice.mcpb --version EXISTING_VERSION` using the companion script. Open the bundle in Claude Desktop and supply the Python executable, workspace and Hot/Splice executable. For Gemini, run `bundle gemini hotsplice-gemini.zip --version EXISTING_VERSION`, extract it, and link the included `hotsplice` folder with `gemini extensions link PATH`. Both archive commands require an existing distribution version. The regular setup path needs no release version.

## Optional shell deny rules

Run setup with the same workspace and CLI arguments and add `--print-deny-rules`. It prints snippets for Claude Code, Codex, and Gemini CLI without changing settings. The optional rules cover matching companion approval commands and common native write commands, including `apply`, direct picture splices, audio writes, `splice-many`, `batch`, and write aliases such as `overwrite` and `punch-in`. Regenerate the snippets if you use rules created before those aliases were added. Restrict native writes through your client’s sandbox or an MCP-only client, including the interactive guide. Continue to use the MCP **apply** tool after the user's terminal approval. Keep the agent's shell sandboxed and keep the approval state out of its write access.

- Claude Code loads project permission rules from `.claude/settings.local.json`. Merge the deny entries into your existing permissions. [Claude Code permissions](https://code.claude.com/docs/en/permissions)
- Codex loads project rules from a trusted project's `.codex/rules/` directory. Prefix rules check matching invocations outside the sandbox. [Codex rules](https://learn.chatgpt.com/docs/agent-configuration/rules)
- Gemini CLI supports deny rules in the user's `.gemini/policies/` directory. [Gemini CLI policy engine](https://geminicli.com/docs/reference/policy-engine/)

## Workspace and approval

Use a dedicated local media folder whose paths are controlled by your account, with a supported local destination filesystem. macOS and Linux destinations need hard-link support. The client can ask Hot/Splice to read regular files in that workspace. Parent traversal, symlinks, reparse points, device names and alternate data streams are refused. Approval records stay in a private folder outside the workspace. Restrict the agent to MCP or sandbox its shell and file permissions so it cannot edit the companion code, approval folder or client configuration. Linux and installations without the helper use typed terminal confirmation. A process with unrestricted access to the same OS account can operate that account's terminal and files. See [managed approval](MANAGED-APPROVAL.md) for the extra checks and the remaining limits.

Each approved plan binds the native input hashes and identities, picture range, retained audio, verification mode and destination. Apply consumes the approval and invokes the CLI against the original plan, which reopens and revalidates the input files before writing. The companion publishes the CLI-verified candidate to a new destination using an atomic no-replace operation in the destination directory. A workspace with directories concurrently moved or replaced by another process is outside this configuration's supported use. If a job stops after a machine interruption, check its status and run doctor. If an apply worker never started, you can retry with the same unexpired approval. Once the worker starts, a failed apply needs a fresh plan. Older interrupted jobs may need a manual verify if their recovery record lacks the file size and modification time. To keep approval storage bounded, Hot/Splice may retire older used plans with no active jobs. Doctor reports tracked staging folders left behind by interrupted workers. Existing POSIX state from earlier builds may need `chmod 600 workflow.sqlite3` in the private state folder before restart. The client and CLI both report the final job state.

The tool surface covers the pinned native CLI's single picture fix and its picture and PCM fix lists. Single audio fixes, seam stills, receipts and replacement or restoration are separate future additions. The current CLI provides donor render settings and compatible whole-donor placement limits. Some refusals have no nearest valid range, and range planning has a separate CLI refusal message.

## Format references

- Skills follow the Agent Skills format. Claude Code and Codex each load a native project skill; standalone instructions also use the cross-agent format. [Agent Skills](https://agentskills.io/specification) · [Codex skills](https://developers.openai.com/codex/skills) · [AGENTS.md](https://agents.md/)
- Claude Code supports project MCP configuration and a local plugin marketplace. Claude Desktop supports local stdio MCP and desktop bundles. [Claude Code MCP](https://code.claude.com/docs/en/mcp) · [Claude Code plugin manifest](https://code.claude.com/docs/en/plugins/manifest-reference) · [Claude Code marketplaces](https://code.claude.com/docs/en/plugins/create-marketplace) · [Local MCP setup](https://modelcontextprotocol.io/docs/develop/connect-local-servers) · [MCP bundle manifest](https://github.com/modelcontextprotocol/mcpb/blob/main/MANIFEST.md)
- Codex uses a named `mcp_servers` table. Cursor uses project MCP JSON and MDC rules. [Codex MCP](https://developers.openai.com/codex/mcp) · [Cursor MCP](https://cursor.com/docs/context/mcp) · [Cursor rules](https://cursor.com/docs/context/rules)
- VS Code reads local MCP entries and Copilot reads repository instructions. [VS Code MCP](https://code.visualstudio.com/docs/copilot/customization/mcp-servers) · [Copilot instructions](https://docs.github.com/en/copilot/how-tos/configure-custom-instructions/add-repository-instructions)
- Gemini uses project context, project settings and an extension manifest. Windsurf loads project rules. `llms.txt` links to the agent guide and instructions. [Gemini context](https://geminicli.com/docs/cli/gemini-md/) · [Gemini MCP](https://geminicli.com/docs/tools/mcp-server/) · [Gemini extensions](https://geminicli.com/docs/extensions/reference/) · [Windsurf rules](https://docs.windsurf.com/windsurf/cascade/memories) · [llms.txt](https://llmstxt.org/)

Maintainers can regenerate the formats with `python3 agent/generate_formats.py` and check for drift with `python3 agent/generate_formats.py --check`. The MCP integration test uses the official Python MCP client as a test dependency only.

- Portable VS Code and Devin settings use their current project formats. [VS Code MCP configuration](https://code.visualstudio.com/docs/agents/reference/mcp-configuration) · [Devin project configuration](https://docs.devin.ai/cli/reference/configuration/global-vs-local) · [MCP stdio](https://modelcontextprotocol.io/specification/2026-07-28/basic/transports/stdio)
