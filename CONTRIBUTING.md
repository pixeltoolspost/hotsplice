# Contributing

We are not accepting code contributions yet. Bug reports and feature ideas are very welcome: please [open an issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose).

The notes below help if you build or test Hot/Splice yourself.

Build the CLI and run the [practice workflow](docs/QUICK-START.md). The `tests/` directory contains fixture generators and acceptance scripts. For behavior changes, include a small synthetic or shareable fixture, the targeted checks you ran, and the OS and source commit tested. Keep client files, private paths and credentials out of issues and patches.

Some behavior is fixed. Inputs are opened read-only, the result goes to a new path, and the file is verified before it gets its final name. A change has to keep all of that. Update the documentation when a supported workflow changes.

Not a programmer? A clear bug report, or a description of a job Hot/Splice couldn't do, helps as much as a patch. [Open an issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose).
