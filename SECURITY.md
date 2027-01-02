# Security

Report suspected vulnerabilities privately through the repository's Security tab if private vulnerability reporting is available. Otherwise, send your report to [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com).

Include the source commit, OS, command, observed behavior and a minimal reproduction. Use a synthetic or non-confidential example. Keep client footage out of the report.

## Fixed in 0.10.0

**Affects the AI tools in 0.9.0 on Windows.** When the agent companion looked for Hot/Splice or Python by name, Windows could run a program with the same name from the folder you started it in. Someone who could put a file in your media folder could use that to run their own program.

In 0.10.0, the agent companion runs Hot/Splice and Python only from full paths outside the media folder. The Claude Desktop extension is separate: on Windows it starts Python with the Python launcher, `py.exe`, by name. The approval screen and `doctor` show which copy of Hot/Splice will run.

If you use the AI tools on Windows, follow the [0.11.0 upgrade steps](docs/INSTALL.md#upgrade-to-0110) and run the agent [setup](docs/AGENT-SETUP.md#first-approved-fix) again in each workspace. Until then, don't start them from a folder other people can add files to. `Guided.cmd` in the 0.9.0 download runs its own copy of Hot/Splice and isn't affected.
