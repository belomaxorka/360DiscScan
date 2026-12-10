# Changelog

## Unreleased

- Follow the current scan block on the map by default, show page progress, and keep the selected page when browsing manually.

## 0.1.0

- Add quick and full DVD file scans, a block map, a throughput graph, and JSON and CSV reports.
- Support Auto, Quiet, Slow, Fast, and Full drive profiles, and compare Auto with a fixed profile.
- Retry short and failed reads, refine unresolved ranges, and preserve partial reports on cancellation.
- Read the DVD drive model and reported firmware revision, and identify the title and disc from XEX2 metadata when available.
- Include a separate sector sampling utility and an Aurora FTP deployment and report helper.
- Build with a pinned open xsdk toolchain and support PC-side tests.
