# Version history

Detailed notes for every release, newest first. The [main README](../README.md)
keeps a short summary of the current release.

| Version | Date | Highlights |
|---------|------|------------|
| **[v0.2.4](#v024)** | 2026-12-07 | The install and uninstall windows wait for a key, so their message can be read |
| [v0.2.3](#v023) | 2026-11-14 | Built with libjxl 0.13.0 (security fixes); the same thumbnails |
| [v0.2.2](#v022) | 2026-11-06 | `enable_explorer_details.cmd` turns on the photo details of .jxl files in Explorer |
| [v0.2.2_beta1](#v022_beta1) | 2026-11-06 | Pre-release of v0.2.2 |
| [v0.2.1](#v021) | 2026-10-23 | Built by GitHub Actions, with a build attestation; same code as v0.2.0 |
| [v0.2.0](#v020) | 2026-10-22 | Shows the thumbnail jxl-photo stores in the file: lossless 45 MP files in ~2 ms instead of ~1.1 s |
| [v0.1.1](#v011) | 2026-10-22 | About 2.4× faster: the DC read in one go, up to 16 threads, lighter downscale |
| [v0.1.0](#v010) | 2026-10-21 | First version: Explorer thumbnails from the 1:8 DC image, sRGB colour, per-user install |

---

## v0.2.4

*2026-12-07*

The same DLL code and thumbnails as v0.2.3 (libjxl 0.13.0); only the scripts
changed. Updating is optional: v0.2.3 works the same once installed.

- **The window waits for a key.** `install.cmd`, `uninstall.cmd` and
  `clear_thumbnail_cache.cmd`, opened with a double-click, closed as soon as
  they ended, so their message (an error, or that all went well) flashed by
  unread. They now end with "Press any key", as `enable_explorer_details.cmd`
  and `disable_explorer_details.cmd` already did.
- **`install.cmd` says which step failed**: creating the folder, copying the
  DLL, or registering it (with `regsvr32`'s error code), instead of only
  `INSTALL FAILED`.

---

## v0.2.3

*2026-11-14*

Built with libjxl 0.13.0 instead of 0.12.0; the code is v0.2.2's. Nothing to
change on your side: run the new `install.cmd` over the old one.

- **libjxl 0.13.0** carries security fixes, among them Brotli 1.2.1
  (CVE-2026-111497) and hardening across the decoder. jxl-thumb runs libjxl on
  every `.jxl` Explorer shows, whoever made the file, so it takes them now.
- **The same thumbnails.** On 51 files — the 16 masters of the README's
  measurements, lossless and lossy modular files, alpha, gray, an animation, a
  JPEG transcoded to JXL, a rotated file, a 120 px one, files with and without
  jxl-photo's thumbnail box, two truncated ones — at 256, 768 and 1024 px, the
  thumbnails are v0.2.2's pixel for pixel, with the same bytes read and the
  same time. The file cut before its DC fails exactly as before.
- Same licenses: the libjxl, Brotli, Highway and skcms texts in the 0.13.0
  package are the ones already in `licenses/`.

---

## v0.2.2

*2026-11-06*

Same as v0.2.2_beta1; the thumbnails do not change (the DLL's code is
v0.2.1's).

- **Photo details in Explorer.** `enable_explorer_details.cmd` registers
  Windows' own image property handler for `.jxl`, so Explorer shows a `.jxl`
  file's camera, lens, ISO, date taken and title like a JPEG's; it asks for
  administrator rights once. `disable_explorer_details.cmd` undoes exactly
  what it did. [Details](../README.md#photo-details-in-explorer)
- The README's install steps name it.

Checked since the beta, on Windows 11 26H2 with the release zip extracted to a
folder with brackets, a space and Japanese in its name: `disable` removed the
handler (administrator prompt) and the per-user list, leaving no key behind;
`enable` registered both again (administrator prompt); Explorer then showed
the camera, lens, ISO, aperture, exposure and date of jxl-photo masters, read
through the Windows shell.

---

## v0.2.2_beta1

*2026-11-06 - pre-release*

The thumbnails do not change: the DLL's code is v0.2.1's.

- **Photo details in Explorer.** On some Windows 11 builds Explorer shows only
  the size and dates of a `.jxl`, not its camera, lens, ISO, date taken or
  title, because `.jxl` has no property handler registered (`.jpg`, `.png`,
  `.tif`, `.heic` and `.webp` do). The new `enable_explorer_details.cmd`
  registers Windows' own image property handler for `.jxl` and the list of
  details Explorer shows; it asks for administrator rights once.
  `disable_explorer_details.cmd` undoes it. Nothing changes when another
  program already registered a handler, or when Windows has no JPEG XL
  decoder. [Details](../README.md#photo-details-in-explorer)
- `install.cmd` says when a PC is missing it.

Checked before this pre-release: on the author's PC (Windows 11 26H2, its own
JPEG XL decoder) the handler registered by hand makes Explorer show the
details of jxl-photo masters; the scripts' status, hint and per-user steps
ran there. Not checked yet: the administrator step of the scripts themselves.

---

## v0.2.1

*2026-10-23*

Nothing changes in what jxl-thumb does: the code is v0.2.0's. What changes is
where the release comes from.

- **Built by GitHub Actions** from the tagged code
  ([workflow](../.github/workflows/release.yml)), running the same
  `package.cmd` as a local build, instead of on the author's PC.
- **Build attestation** for the zip, `jxl_thumb.dll` and `thumbtest.exe`:
  `gh attestation verify jxl_thumb.dll --repo rsilvabr/jxl-thumb` names the
  commit and the workflow run; a file with one byte changed fails.
- Checked before publishing: the DLL from GitHub makes the same thumbnails as
  the local v0.2.0 build, pixel for pixel, on lossy, lossless and
  jxl-photo-thumbnail files at 256 and 768 px, at the same speed. The two
  DLLs differ only in their build time stamp (6 bytes).

---

## v0.2.0

*2026-10-22*

Lossless JXLs have no 1:8 DC image, so their thumbnail meant decoding the
whole file. [jxl-photo](https://github.com/rsilvabr/jxl-photo) v2.16.0 now
stores a small JPEG inside its lossless outputs (and inside any file on
request), and jxl-thumb shows it.

- **What it reads:** an ISO BMFF `uuid` box with jxl-photo's UUID, holding
  `jxlphoto-thumbnail:v1:<bytes>:<hash>` and then a JPEG (768 px, sRGB). The
  fingerprint names the codestream the JPEG was made from: its length and the
  FNV-1a 64 hash of its first 64 KiB. The file's boxes are walked with seeks,
  so the codestream is never read beyond those 64 KiB.
- **Why a box of its own and not the EXIF:** a 768 px JPEG does not fit the
  64 KB EXIF segment of a JPEG, and djxl, which copies a JXL's EXIF into the
  JPEG it writes, then fails ("Bogus marker length"). Other programs skip a
  box they do not know; exiftool edits keep it.
- **When it is used:** only when the fingerprint matches this file's
  codestream (an edit that re-encoded the pixels and kept the box leaves a
  stale one: ignored) and when the JPEG is at least as large as the request.
  Explorer's icon views ask for up to 768 px; the preview pane asks for more
  and still decodes the JXL. Anything else — no container, no box, a stale
  fingerprint, a damaged box — falls back to the usual decode.
- **Measured** on 45 MP photos (SSD, warm): lossless 1100 ms → 1.7 ms,
  lossy d=0.1 52 → 1.7 ms, d=1 76 → 1.6 ms, reading ~0.2 MB instead of
  3–169 MB. The pictures match the decoded ones within half a level of 255 on
  average (32–35 dB, the difference being JPEG q85 and the resampling).
- The JPEG is decoded and scaled by Windows (WIC, Fant filter).
- Files without such a box behave exactly as in v0.1.1.

---

## v0.1.1

*2026-10-22*

Faster thumbnails; nothing to change on your side. On the same 16 masters,
through the Windows shell: 0.91 s instead of 2.2 s at 256 px, and 2.6 s instead
of 3.6 s at 1024 px (preview-pane size).

- **The DC is read in one go.** The first read is now a tenth of the file
  (1–16 MB) instead of 256 KB steps. With all of the DC at hand libjxl decodes
  its groups in parallel: 25 ms instead of 84 ms on a 45 MP master. Reads after
  that double in size.
- **Up to 16 threads per thumbnail** (was 8). Explorer asks for one thumbnail
  at a time — checked with a trace of its thumbnail process — so a single
  thumbnail can use the cores. Above 16 nothing was gained.
- **Lighter downscale for the DC.** libjxl renders the DC at full size; only
  every 2nd row and column of it is summed now, and images without alpha skip
  the alpha weighting. Full decodes still sum every pixel: lossless thumbnails
  are byte-identical to v0.1.0's.
- Lossless and modular files gain from the threads too (16 MP lossless: 110 ms,
  was ~200 ms).
- Every measurement behind these changes, including what did not help, is in
  [Performance notes](performance.md).

---

## v0.1.0

*2026-10-21*

First version. On 16 real 25–45 MP masters (`d=0.05`), thumbnails took
2.6 s against 36.9 s with the Microsoft JPEG XL extension 1.2.50 (README,
"Measured"). Explorer's preview pane uses the same provider, so it gets
faster and colour-correct too.

- **Thumbnails from the DC image.** For lossy (VarDCT) JPEG XL files the
  thumbnail is built from the 1:8 image stored at the start of the codestream;
  the rest of the file is never read. Existing files work as they are: no
  re-encode, no `--progressive_dc` needed.
- **Full decode only when needed** — lossless/modular files, images whose DC
  is smaller than the requested size, and the first frame of an animation.
- **Colour** — every image is converted to sRGB by libjxl (its built-in CMS),
  so wide-gamut masters (ProPhoto, Adobe RGB, Display P3) show correct colours.
- **Orientation** from the codestream is applied; alpha and grayscale images
  are supported; a truncated file shows whatever part can be decoded.
- **Low memory** — pixels are box-filtered to the thumbnail size while they
  stream out of the decoder, so the full-resolution image is never held in
  memory.
- **Per-user install** (`install.cmd` / `uninstall.cmd`), no admin rights;
  uninstalling restores the previous thumbnail handler.
- `thumbtest.exe` times the provider on any set of files, directly or through
  the Windows shell.
- Built against libjxl 0.12.0 (official static package, SHA-256 checked).
