# 360DiscScan

**DVD readability and throughput tester for modded Xbox 360 consoles.**

[![Platform Xbox 360](https://img.shields.io/badge/platform-Xbox%20360-107C10)](#)
[![MIT license](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Build](https://github.com/belomaxorka/360DiscScan/actions/workflows/build.yml/badge.svg)](https://github.com/belomaxorka/360DiscScan/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/belomaxorka/360DiscScan?include_prereleases)](https://github.com/belomaxorka/360DiscScan/releases)

[Русская версия](README.ru.md)

DiscScan reads files available through `Dvd:\`, maps the results, and measures how quickly bytes reach the application. It saves JSON and CSV reports beside the XEX for comparison on a PC. Disc data is opened read-only.

<!-- Hardware screenshots -->

## Install

1. Download `default.xex` from [Releases](https://github.com/belomaxorka/360DiscScan/releases).
2. Copy it to `Hdd1:\Apps\DiscScan\` on an Xbox 360 that can run homebrew. Insert a disc.
3. In Aurora, open **Back → File Manager**, select `default.xex`, and press **A**.

Hardware tests ran on an RGH console launched from Aurora. The optional `raw_probe.xex` runs separately and records sample sector reads in `Reports/raw_probe.txt`. [Hardware results](docs/hardware-tests.md)

| Button | Action |
| --- | --- |
| **A** | Quick check. List files and read up to five sample ranges. |
| **X** | Scan all files available through `Dvd:\`. |
| **LB** | Cycle through Auto, Quiet, Slow, Fast, and Full between runs. |
| **Start** | Compare Auto with the selected profile, or with Full when Auto is selected. |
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
| Gray | The block has yet to reach a verdict. |

During a full scan, each square represents up to **1 MiB** within one file. The last square of a file can be smaller. The 1 MiB limit is fixed in this release. DiscScan retries failed requests and narrows unresolved ranges to **64 KiB** and then **4 KiB** within the same square where possible. Drive and kernel retries, error correction, and actual spindle RPM are outside the application’s measurements.

A map page shows a screenful of consecutive squares. It can contain several files or continue the same large file across pages. The path below the grid belongs to the selected square. Each new scan follows the current block by default. **Checked** on the map counts green, yellow, and red squares on the displayed page.

**Auto** leaves the spindle profile under system control. A fixed profile is requested through XAM before reading. DiscScan requests **Quiet** after a fixed-profile run, including cancellation. The report records both command results. The fixed profile has the same 1 MiB request limit as Auto. [XAM export table](https://github.com/xenia-project/xenia/blob/master/src/xenia/kernel/xam/xam_table.inc) · [Omni360 drive control](https://github.com/JustGillin/omni360/blob/25363d32bd1cb18421f3ed6cc7652aba858e4f4a/src/DiscWorker.cpp#L30-L76)

On one retail **GTA V Install Disc**, 32 MiB windows in the same file averaged **2.14 MiB/s in Auto** and **5.06 MiB/s in Full**, with 32 read requests per window. Both windows were fully readable. A separate comparison found less than 1% difference in throughput between requests of 1, 4, and 8 MiB. [Measurement notes](docs/hardware-tests.md)

Each scan saves a `summary.json` and `blocks.csv` in its own folder under `Reports/`. **Checked** includes blocks that reached a verdict, including recorded read failures. **Read** shows successfully read bytes. The report includes coverage, throughput, retries, available status codes, and disc and drive metadata.

## Building

Build on Debian 13 or Debian under WSL2. The build pins [xsdk](https://github.com/xenosworks/xsdk/tree/9e6de98f6b5d737bce0fecd2864edae94bdd2637) and uses GCC 15.3.0, binutils 2.47, and newlib 4.6.0.20260123. The open toolchain builds both XEX files.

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
XSDK_REPO="$deps/xsdk" XSDK_TOOLCHAIN="$deps/xsdk-gcc" bash tools/build.sh
```

`tools/build.sh` runs the C tests, builds `build/xbox/default.xex` and `build/xbox/raw_probe.xex`, and prints their SHA-256 checksums. Use `WORK=/tmp/xsdk-gcc-work` as in GitHub Actions to match the newlib source paths embedded in the XEX files. With a native compiler, run the tests without an Xbox toolchain:

```bash
cmake -S . -B build/host -G Ninja
cmake --build build/host
ctest --test-dir build/host --output-on-failure
python3 -m unittest discover -s tests -p 'test_aurora_ftp.py'
```

The optional [Aurora FTP helper](tools/aurora_ftp.py) can verify a transfer, launch a test, and fetch and validate reports.

## Credits and license

360DiscScan is distributed under the [MIT license](LICENSE). Drive identification builds on [360Health](https://github.com/belomaxorka/360Health/tree/60439f2460d64b1de4c2f178c3d11837f24a38b9). Thanks to xsdk, Omni360, cOz’s xkelib, and Xenia for their public code and documentation. [360Health license](LICENSE-360Health.txt) · [xsdk license](LICENSE-xsdk.txt) · [xsdk third-party notices](THIRD_PARTY_NOTICES-xsdk.md)
