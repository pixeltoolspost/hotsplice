# Hot/Splice

Hot/Splice replaces picture frames or PCM audio in a finished MOV or MXF (beta) master. It supports ProRes, DNxHD, DNxHR and CineForm picture (beta). It writes a new file, verifies it and leaves the inputs intact.

- For setup, read [Install](docs/INSTALL.md) and [MCP setup](docs/AGENT-SETUP.md). For development, use [Contributing](CONTRIBUTING.md).
- For a repair, have the user identify the master, fix and range. For picture, inspect both files with `hotsplice --json inspect`, run `check-donor` and prepare a plan. Use the first displayed frame as index zero. For PCM, preview the exact channel map, sample range and new path with [`--dry-run`](docs/CLI.md#replace-pcm-audio).
- Use the [Shorthand reference](docs/SHORTHAND.md) for editor terminology. Resolve typed shorthand with the read-only native timecode command and pass exact frame numbers to the MCP planner.
- Prepare and summarize the exact ranges and fresh destination. For agent-mediated picture writes, use the companion workflow. Give the user the exact approval command to run in their own terminal. Wait for terminal confirmation before using the MCP apply tool. Keep native write commands out of the agent’s reach. If the inputs, range or destination change, get a new approval.
- Keep the original and the fix. Save the canonical plan for picture repairs or the JSON result for PCM repairs. Read the JSON status and process exit code. If a step fails, show the reason and stop before writing another movie. Ask before any re-export, conversion, retagging or cleanup of a file the user owns.
- Report what verification checked. Verification shows what was copied. It can't show that the fix is right or that the file meets a delivery spec. Have the user watch the joins and check the new file in their own editing and QC tools. Use the [roadmap](ROADMAP.md) for planned features and [formats](docs/FORMATS.md) for present support.
