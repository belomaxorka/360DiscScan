# Changelog

## Unreleased

- Add `silverdash-app.json` to each release, the manifest the [Silverdash360 store](https://digiex.github.io/Silverdash360-Store/) lists 360DiscScan from.

## 1.0.1

- Scan Audio CD tracks sector by sector and record track boundaries in the reports.
- Select Auto, CD Profile 1, or CD Profile 2 for Audio CD. Benchmark the same range in Auto and the selected profile, then restore the original drive profile.
- Limit cumulative file-open time before another attempt and show the file being opened and the number of consecutive failures.
- Record individual open attempts and their status in `opens.csv`. Keep the ranges of inaccessible files unchecked.
- Separate the map legend from the first row of blocks, including in the compact layout.
- Include the changelog and both README files in the release ZIP.

## 1.0.0

- Publish the stable Aurora application as `360DiskScan.xex`, with the executable and its license at the root of the ZIP.

## 0.1.2

- Show unread bytes as a share of the planned pass and use bytes or KiB for small unread amounts.
- Display units for both read totals, show the version in the title, and resolve the report path to the application folder.
- Cap retry time per block and report unchecked ranges separately from confirmed read failures.

## 0.1.1

- Follow the current scan block on the map by default, show page progress, and keep the selected page when browsing manually.
- Document HDD and USB launch from Aurora and simplify the release package.

## 0.1.0

- Add quick and full DVD file scans, a block map, a throughput graph, and JSON and CSV reports.
- Support Auto, Quiet, Slow, Fast, and Full drive profiles, and compare Auto with a fixed profile.
- Retry short and failed reads, refine unresolved ranges, and preserve partial reports on cancellation.
- Read the DVD drive model and reported firmware revision, and identify the title and disc from XEX2 metadata when available.
- Build with a pinned open xsdk toolchain and support PC-side tests.
