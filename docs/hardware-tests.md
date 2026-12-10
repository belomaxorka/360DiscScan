# Hardware test notes

The GTA V tests ran on an RGH Xbox 360 started from Aurora using a retail GTA V Install Disc. The build IDs identify the binaries used for each run. Media IDs and drive firmware strings describe what the disc and drive reported.

## Spindle profile comparison

Build `875095a283b8` read two adjacent 32 MiB windows of the same installation file with the same 1 MiB request limit. Speeds are calculated from bytes returned and the time spent in the read requests.

| Requested profile | Bytes read | Requests | Read time | Throughput |
| --- | ---: | ---: | ---: | ---: |
| Auto | 33,554,432 | 32 | 14.944 s | 2.14 MiB/s |
| Full | 33,554,432 | 32 | 6.329 s | 5.06 MiB/s |

All 64 blocks were green. The application recorded zero retries and zero unread bytes. Full and the subsequent Quiet request returned XAM status `0x00000000`. These numbers describe throughput at the application’s I/O boundary on that disc.

The same build completed a quick Auto run with five green ranges. During a separate test it cancelled a Full scan after reading 4 MiB, saved a partial report, and recorded `0x00000000` for the Quiet request.

## Read request size comparison

Experimental build `57a0524afe19` used two 32 MiB windows per request size in the same installation file. It made no spindle profile request. Each size read all 64 MiB assigned to it, with zero application retries.

| Request size | Requests | Read time | Throughput |
| --- | ---: | ---: | ---: |
| 1 MiB | 64 | 29.566 s | 2.16 MiB/s |
| 4 MiB | 16 | 29.372 s | 2.18 MiB/s |
| 8 MiB | 8 | 29.388 s | 2.18 MiB/s |

Larger requests reduced the call count. Throughput differed by less than 1% in this run.

## Complete file scan

Build `ce5bd99b7025` scanned the mounted file tree. It read all **8,487,269,831 bytes** across **158 files**, with **8,230 green blocks** and zero application retries, unread bytes, or unchecked bytes. The drive reported `TSSTcorpDVD-ROM TS-H943A` and firmware revision `ms28`. The disc reported title ID `545408A7`, media ID `0C48794E`, and disc 1 of 2.

## Separate sector probe

Probe build `a19578f62761` opened the optical device and matched three 2,048-byte samples against mounted `Dvd:\default.xex`. It also completed a sample beyond the 4 GiB boundary. The matching samples used device-relative logical block addresses. Physical layer geometry remained unknown.

## README screenshots

Capture build `47af93aae872` (v0.1.2) ran from Aurora on a second Xbox 360 and rendered the README screenshots at 1280 × 720. The GTA V Install Disc reported title ID `545408A7` and media ID `0C48794E`. The comparison read both 32 MiB windows without unread or unchecked bytes. The Full request and subsequent return to Quiet both returned `0x00000000`.

The same build was also checked at 640 × 480 on the first console with title ID `5454087D` and media ID `32400DC0`.

## Targeted reads on a scratched DVD

Two diagnostic builds of v0.1.2 ran the release read and retry logic on selected ranges of the DVD with title ID `5454087D` and media ID `32400DC0`. Each pass selected two 1 MiB file ranges that had taken part in the earlier scan. The drive was set to Fast for both passes.

| File | Offset | Result | Requests | Read time |
| --- | ---: | --- | ---: | ---: |
| `m02_collector.sds` | 0 | Yellow | 2 | 7.44 s |
| `arkulisa.sds` | 5 MiB | Green | 1 | 0.26 s |
| `fmv1406_d.sds` | 0 | Green | 1 | 0.43 s |
| `GP_0701_music.fsb` | 1 MiB | Yellow | 2 | 8.58 s |

All four ranges were fully readable in these passes. The 30-second budget was exercised in host tests with controlled read results. Those cases cover slow success, exhausted retries with an unchecked remainder, confirmed unread bytes alongside an unchecked remainder, cancellation, and a change of disc.

## Test coverage

This evidence covers RGH launch with Aurora, read and spindle command results, cancellation, and report creation. Drive-internal retries and physical RPM remain unmeasured. USB launch and other console, drive, or firmware combinations remain unverified.
