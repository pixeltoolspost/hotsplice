---
name: Bug report
about: Report a problem with Hot/Splice, or a file it refused
title: ""
---

GitHub issues are public. Share only non-confidential information, and leave client footage, names and file paths out. To report a security problem, follow the [security page](https://github.com/pixeltoolspost/hotsplice/security/policy) instead.

## What happened?

Describe what you expected and what Hot/Splice did. Include the exact message.

## How can we reproduce it?

Include the command you ran, or your answers in guided mode. For several fixes, include the list. Remove private paths and client details. Use a small synthetic example if possible.

## Your files

- Which app and version exported the master, and which exported the fix.
- Codec and type, for example ProRes 422 HQ, DNxHR HQ or CineForm.
- Frame size, frame rate, and progressive or interlaced.
- Sound and timecode settings, if they matter here.

`hotsplice describe master.mov` lists most of this. It also shows camera, reel, scene and take names, so remove anything private before you paste it.

## Your computer

- Computer and system version, for example "MacBook Pro, Apple silicon, macOS 15".
- Hot/Splice version, from `hotsplice --version`. If you built it from source, the commit.
- The drive you saved to and how it is formatted, for example APFS, exFAT or a network share.
