# 360DiscScan

**DVD and Audio CD readability and throughput tester for modded Xbox 360 consoles.**

[![Platform Xbox 360](https://img.shields.io/badge/platform-Xbox%20360-107C10)](#)
[![MIT license](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Build](https://github.com/belomaxorka/360DiscScan/actions/workflows/build.yml/badge.svg)](https://github.com/belomaxorka/360DiscScan/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/belomaxorka/360DiscScan?include_prereleases)](https://github.com/belomaxorka/360DiscScan/releases)

[Русская версия](README.ru.md)

DiscScan checks DVD files available through `Dvd:\` and Audio CD tracks listed in the disc's table of contents. It maps the results, measures read throughput, and saves JSON and CSV reports beside the XEX. The scan reads disc data and discards the payload.

| Block map | Throughput graph |
| --- | --- |
| ![Block map showing 64 checked blocks](.github/screenshots/block-map.png) | ![Throughput during an Auto and Full comparison](.github/screenshots/throughput.png) |

360DiscScan v0.1.2, captured at 1280 × 720 on Xbox 360 after a 64 MiB Auto and Full comparison.

## Install

1. Download `360DiskScan.xex` from [Releases](https://github.com/belomaxorka/360DiscScan/releases).
2. Put the file in its own folder on a USB drive that Aurora can see. Leave it there for USB launch or use Aurora’s file manager to copy the folder to the console, for example to `Hdd1:\Apps\DiscScan\`. An FTP client is another way to copy the file to the HDD.
3. Insert the disc. In Aurora, open **Back → File Manager**, select `360DiskScan.xex` in the folder you chose, and press **A**.

DiscScan requires an Xbox 360 that can run homebrew. The application folder must be writable to save reports.

| Button | Action |
| --- | --- |
| **A** | Check sample ranges from the detected disc. |
| **X** | Scan the available DVD files or listed audio tracks. |
| **LB** | For DVD, cycle through Auto, Quiet, Slow, Fast, and Full. For Audio CD, cycle through Auto, CD Profile 1, and CD Profile 2. |
| **Start** | Compare Auto with the selected profile. With Auto selected, DVD compares against Full, and Audio CD measures a single Auto sample. |
| **RB** | Switch between the block map and the throughput graph. |
| **D-pad**, **LT / RT** | Select a block or change pages. Manual navigation pauses map following until the next scan. |
| **Y** | Show the DVD drive model and reported firmware revision. Press **Y** again to query the drive. |
| **B / Back** | Cancel a run, go back, or exit. Cancellation waits for the current I/O request before saving. |

## Readability and speed

| Map color | Result of the application’s read requests |
| --- | --- |
| Green | The first request returned the entire block. |
| Yellow | Additional requests recovered the entire block. |
| Red | Some bytes still could not be read after retries and refinement. |
| Gray | The block has unchecked bytes and no confirmed unread bytes. |

During a full DVD scan, each square represents up to **1 MiB** within one file. The last square of a file can be smaller. DiscScan retries failed requests and narrows unresolved ranges to **64 KiB** and then **4 KiB** within the same square where possible. Drive and kernel retries, error correction, and actual spindle RPM are outside the application’s measurements.

On Audio CD, DiscScan reads up to **32 sectors** at a time, each containing **2,352 bytes** of audio. Failed ranges can be narrowed to one sector. The graph shows throughput in KiB/s. The pass covers sectors in the listed audio tracks and produces a report without exporting audio.

A map page shows a screenful of consecutive squares. It can contain several files or continue the same large file across pages. The path below the grid belongs to the selected square. Each new scan follows the current block by default. **Checked** on the map counts green, yellow, and red squares on the displayed page.

A block has a 30-second budget for time spent in read requests. The current request can finish after the budget. A full success keeps its green or yellow result. DiscScan skips further retries once the budget is spent, records `retry_budget` in `blocks.csv`, and moves on with the unresolved bytes counted as unchecked. A block can contain both a confirmed unread range and an unchecked range. A file that could not be opened is reported separately from read errors.

**Auto** leaves the spindle profile under system control. When scanning a DVD, DiscScan requests a fixed profile through XAM before reading and requests **Quiet** after the run, including cancellation. The report records both command results. Full DVD scans use the same 1 MiB request limit across profiles. [XAM export table](https://github.com/xenia-project/xenia/blob/master/src/xenia/kernel/xam/xam_table.inc) · [Omni360 drive control](https://github.com/JustGillin/omni360/blob/25363d32bd1cb18421f3ed6cc7652aba858e4f4a/src/DiscWorker.cpp#L30-L76)

For Audio CD, **CD Profile 1** and **CD Profile 2** are drive settings. DiscScan applies a fixed setting only when it can read and restore the original drive setting. If the drive rejects the request or the reported setting differs, the fixed-profile pass stops and reports the status. The report records the requested setting, the restore target, and the drive values read before applying, after applying, and after restoring when available.

When comparing Audio CD profiles, DiscScan reads the same range in each profile, up to 4,096 sectors (about 9.19 MiB) per sample. The report counts each pass over the range in its coverage totals.

File opens have a separate 30-second budget and at most three attempts. DiscScan applies the budget between requests. The screen shows the pending open's file, attempt number, elapsed time, and consecutive file failures. When a file remains inaccessible, its blocks stay gray and the scan moves to the next file. A successful open resets the failure streak. **B** requests cancellation and saves a partial report after the pending request returns.

Each scan saves `summary.json`, `blocks.csv`, and `opens.csv` in a `Reports` subfolder beside the XEX. `opens.csv` records the duration and system status of each completed open attempt, once per attempt. In `blocks.csv`, `open_budget` marks unchecked ranges skipped when the open budget ran out. **Checked** includes read and confirmed unread bytes. **Read** shows the read and planned amounts in B, KiB, or MiB. **Unread** shows confirmed unread bytes as an amount and as a share of the planned pass. In Quick, `inventory.bytes` counts the size of the listed files or tracks and `coverage.planned_bytes` counts only the sample ranges.

Audio CD reports identify the scope as `audio_cd_tracks`. The CSV offsets are relative to each track in bytes. `summary.json` records the starting LBA and sector count of each track.

## Tests on Xbox 360

- **Retail GTA V Install Disc.** A complete file scan on an RGH console running Aurora read **8,487,269,831 bytes across 158 files** with no application retries or unread bytes. In a separate comparison, 32 MiB windows in the same file averaged **2.14 MiB/s in Auto** and **5.06 MiB/s in Full**, with 32 requests and no retries per window. The subsequent Quiet request succeeded. Another run found less than 1% throughput difference between 1, 4, and 8 MiB requests in Auto.
- **Scratched DVD.** Two targeted v0.1.2 tests in Fast mode read four 1 MiB ranges. Two were green, and two turned yellow after one retry. All four ranges were recovered. Host tests cover a confirmed unread remainder and expiry of the retry budget. A cancelled Full run on Xbox saved a partial report and recorded a successful return to Quiet.
- **Audio CD.** A full Auto run read all **200,442 audio sectors across 14 tracks** with no application retries, unread sectors, or unchecked sectors. The run took 9 minutes 24 seconds and averaged 817 KiB/s. The reported track starts and lengths match the block coverage in the CSV.
- **Audio CD profiles.** On one Xbox 360, reads with profile settings 1 → 2 → 1 measured **0.94 → 1.96 → 0.94 MiB/s**, with the original setting restored. Throughput depends on the drive and disc.
- **Scope.** The v0.1.2 screenshots above were captured on Xbox 360 at 720p. Launch from internal storage through Aurora was verified. USB launch and physical layer boundaries remain unverified.

## Building

Build on Debian 13 or Debian in WSL2. The project uses a pinned version of xsdk with GCC 15.3.0, binutils 2.47, and newlib 4.6.0.20260123. [xsdk source](https://github.com/xenosworks/xsdk/tree/9e6de98f6b5d737bce0fecd2864edae94bdd2637)

```bash
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential bison flex texinfo libgmp-dev libmpfr-dev libmpc-dev \
  curl ca-certificates xz-utils patch python3 cmake ninja-build git

deps="$PWD/build/deps"
xsdk_ref=9e6de98f6b5d737bce0fecd2864edae94bdd2637
mkdir -p "$deps"
git init "$deps/xsdk"
git -C "$deps/xsdk" fetch --depth 1 https://github.com/xenosworks/xsdk.git "$xsdk_ref"
git -C "$deps/xsdk" checkout --detach "$xsdk_ref"
PREFIX="$deps/xsdk-gcc" WORK=/tmp/xsdk-gcc-work \
  JOBS="$(nproc)" bash "$deps/xsdk/tools/toolchain/build.sh"

sdk="$PWD/build/xsdk"
mkdir -p "$sdk"
git -C "$deps/xsdk" archive "$xsdk_ref" | tar -xm -C "$sdk"
patch --batch -d "$sdk" -p1 < cmake/xsdk-app-local-log.patch
make -C "$sdk" -j"$(nproc)" build/libxsdk.a TOOLCHAIN="$deps/xsdk-gcc/bin/powerpc-xsdk-elf-"
cmake -S . -B build/xbox -G Ninja -DCMAKE_TOOLCHAIN_FILE="$sdk/cmake/xsdk.cmake" \
  -DXSDK_TOOLCHAIN="$deps/xsdk-gcc" -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/xbox
sha256sum build/xbox/360DiskScan.xex
```

Use `WORK=/tmp/xsdk-gcc-work` to match the newlib source paths in the GitHub Actions build. The PC tests run with a native C compiler:

```bash
cmake -S . -B build/host -G Ninja
cmake --build build/host
ctest --test-dir build/host --output-on-failure
```

## Credits and license

360DiscScan is distributed under the MIT license. Drive identification uses code from 360Health. `LICENSE` includes the notices for 360Health, xsdk, and linked third-party code. Thanks to xsdk, Omni360, cOz’s xkelib, and Xenia for their public code and documentation. [License and notices](LICENSE) · [360Health](https://github.com/belomaxorka/360Health/tree/60439f2460d64b1de4c2f178c3d11837f24a38b9)
