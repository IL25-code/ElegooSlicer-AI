# Elegoo CC2 Cloud plugin (third-party)

`elegoo_cc2_cloud_win_x86_64.py` is the Elegoo CC2 Cloud plugin by 0xpraet0rian, from
<https://github.com/0xpraet0rian/orca-elegoo-cc2-cloud> at commit `47a9bee83b1cc5d89f6652f1bb0a32d3c15a2034`
(upstream SHA-256: `ff14e683b9542171d0116d3c26d48de5b2b16d54da6c787c75ef3b1871f71947`).

**Modified for AISlicer** (SHA-256 of this copy: `90898a41d9006dd51b6ca5206a85fd2a67ba99721b39a9cd6b9f3310df69bfed`).
Upstream's Elegoo Link bridge on `127.0.0.1:47890` accepted uploads from any program on the computer and
started them. This copy makes the bridge require a random API key (`_bridge_key`, kept in
`plugin_data/elegoo_cc2_cloud/cc2_bridge_key.txt` and shown in the tab's Guide), checked on every request.
Nothing else is changed; the changes are marked "AISlicer patch" in the file.

Required Notice: Copyright (c) 2026 0xpraet0rian (https://github.com/0xpraet0rian)

**It is not under AISlicer's AGPL-3.0.** It is licensed under the
[PolyForm Noncommercial License 1.0.0](LICENSE): personal and other non-commercial use only. Keep this
folder's `LICENSE` and this notice with every copy. Do not sell it or use it commercially.

AISlicer ships it as a separate file and does not load it by itself; you install it from
**Plugins → Install local plugin**. Setup: [docs/guide/usage.md](../../../docs/guide/usage.md#elegoo-cloud-the-cc2-cloud-plugin).

To update: copy the new file from the upstream repository, reapply the AISlicer patch (or drop it if upstream
now checks the key), then update the commit and hashes above.
