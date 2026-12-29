# Managed Hot/Splice approval

Hot/Splice 0.10.0 uses [typed terminal approval](AGENT-SETUP.md#how-approval-works). The downloads don't include managed approval, which replaces the typed answer with Touch ID or Windows Hello. This page is for developers and administrators who build and sign it themselves.

Linux and installs without the managed helper use typed confirmation. A process with unrestricted access to your account can answer the typed challenge or change the approval database. Use a sandboxed agent or an MCP-only client and keep native write commands, the approval database and client configuration out of its reach.

On a managed macOS or Windows installation, run the approval command returned by your agent in a separate local terminal. Hot/Splice shows the master, donor, inclusive frames and available timecode, retained master audio, destination and verification mode. Review the details and continue to the system prompt. macOS uses Touch ID or the device password, as offered by the system. Windows uses Windows Hello. The agent can then submit the approved plan ID through MCP.

A managed installation with a missing enrollment, an unavailable authenticator or no supported local desktop session refuses approval. It does not switch to typed confirmation. Try on the enrolled device in a local desktop session or ask your administrator to check enrollment. If you need to work on a terminal-only installation, use a separate installation without the helper and keep the agent confined. Existing typed approvals cannot be used in managed mode. Create a new plan for system approval. As with typed approval, a fix whose picture levels look wrong is refused while planning, before anyone is asked to approve it.

## What the verifier checks

The installed companion invokes the pinned CLI and independently verifies the receipt when apply is queued and again before the worker starts. The signature covers the plan ID, approval time, state folder and complete saved plan, including source hashes, destination folder identity, channels and verification mode. The worker streams those authenticated plan bytes to the pinned media CLI; there is no saved plan file to swap between approval and apply. The CLI rechecks the source files before writing and Hot/Splice publishes only to a fresh destination. The companion stops accepting a receipt 24 hours after its recorded time.

Administrator-controlled installation and enrollment protect which public credential the verifier trusts. The SQLite approval state and receipt are untrusted inputs. Editing the state or substituting a public key in the database cannot authorize an edited or unapproved plan. The installed workflow also rejects a queued job without a valid receipt and its recorded reservation.

A process with the same unrestricted user rights can still request an OS prompt, delete its own approval records, refuse or interrupt a job, and operate on media it can write. It can invoke standalone Hot/Splice write commands or other media tools directly. It can also interfere with same-user processes where the OS permits debugging or injection. The protected files prevent the agent from changing the installed verifier or enrollment on disk. Use process and filesystem isolation when defending against an unrestricted agent. If it can roll back the local database, it can reuse an unexpired genuine receipt for the identical plan after clearing the destination. The single-use state protects normal operation and concurrency; it is not a protected replay ledger. The helper applies to the installed companion, not independent checkouts or older builds. Keep agent access confined to the MCP server or use a sandbox that prevents native writes and access to the workflow's state and staging. Keep device credentials out of the agent's reach.

## Install and enroll

Build current source with `-DHOTSPLICE_MANAGED_APPROVAL=ON` and stage the optional component. The ordinary build leaves the option off.

```sh
cmake --build BUILD_DIR --config Release
cmake --install BUILD_DIR --config Release --component hotsplice-managed-approval --prefix STAGING_DIR
```

The component stages the pinned CLI, the companion under `agent/`, and either `HotSpliceApproval.app` or `HotSpliceApproval.exe`. Sign and package these files with your organization's own process. Use administrator-controlled ACLs on the installed directory and files, keep links and reparse points out of the path, and protect the matching Python interpreter and its libraries. The managed companion requires Python 3.11 or newer launched with `-I -S`. Start setup with that interpreter, the installed `agent/hotsplice_agent.py` and the media workspace. Omit `--hotsplice` or supply the pinned executable. Existing unmanaged registrations need to be removed and set up using the managed launcher. Python and all companion files must come from administrators, not writable user locations.

| Platform | Protected installation directory | Native credential |
| --- | --- | --- |
| macOS | `/Library/Application Support/PixelTools/HotSplice/approval` | A Secure Enclave P-256 signing key in the data protection keychain with user-presence access control. |
| Windows | `PixelTools\HotSplice\approval` under the system Program Files known folder | A local platform WebAuthn ES256 credential. Assertions require Windows Hello verification and the verifier checks the signed user-presence and user-verification flags. |

Enrollment is a separate administrator-supervised action on the intended user's local desktop. Stop untrusted agent processes before enrollment. Run the installed helper with the `enroll` argument as the intended user. After the review and system prompt, the helper writes a single hexadecimal line of **public credential data** to stdout. The administrator must transfer that exact line into the installed `enrollment.txt` in the protected installation directory, using a custody path the agent cannot change. Do not accept a file or stdout captured by an untrusted agent. Use one enrolled account per installation directory. Repeat that supervised procedure when replacing the credential. There is no self-enrollment from the MCP server or terminal approval command. The helper never asks for a password in the terminal and never returns a private key.

On macOS, set `HOTSPLICE_APPROVAL_BUNDLE_ID` to the publisher-provisioned app identifier and sign the bundle with hardened runtime and the applicable provisioned data protection keychain access group. Use the same authorized identity on update so the key remains accessible. An unsigned or ad-hoc test build can exercise public signature verification. It does not establish keychain enrollment, Touch ID, password fallback, Developer ID signing or notarization. Validate those with the exact signed installer. This feature does not add a resident service.

On Windows, stage both the signed helper and pinned CLI for the same architecture, with an administrator-protected native Python runtime. The helper requests a platform credential, rejects backup-eligible credentials and validates ES256 assertions. It establishes local user verification from the enrolled key. It does not independently attest that the device stores the key in a TPM.

## Test the installed build

Run these checks on the final installed build with disposable media. Get permission from the computer's owner before you install or enroll.

1. On macOS, enroll, review the full plan, approve with Touch ID, then repeat with device-password fallback when macOS offers it. Check a window with long Unicode filenames and with a plan whose timecode covers only part of the range.
2. On Windows, enroll in the intended local console account. Approve once with Windows Hello PIN and once with a supported biometric. Check local-only credentials, cancel, locked desktop and an unavailable authenticator.
3. On both platforms, check that cancelling review or the OS prompt leaves the plan pending. A scripted terminal, a changed SQLite state and an edited plan must not advance to a write. A second valid plan must not accept the first plan's receipt. Check a genuine approval through apply and independent verify.
4. Check that an unenrolled managed install and headless approval fail without a typed fallback. Check an install without the helper, including Linux, for typed confirmation and its warning. Verify that installer-owned files cannot be replaced by the agent account and that no credentials are logged.

Apple documents data protection keychain access groups and enrollment requirements. Microsoft documents the platform WebAuthn API and assertion signing. [Apple keychain technote](https://developer.apple.com/documentation/technotes/tn3137-on-mac-keychains) · [Microsoft WebAuthn API](https://learn.microsoft.com/en-us/windows/win32/webauthn/-webauthn-portal)
