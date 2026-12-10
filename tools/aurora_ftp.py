"""Transfer only DiscScan files through the console's Aurora FTP server."""

import argparse
import csv
import ftplib
import getpass
import io
import json
import os
from pathlib import Path
import re
import sys
import uuid
import zlib


APP_PATH = "/Hdd1/Apps/DiscScan"
APP_XEX = "default.xex"
PROBE_XEX = "raw_probe.xex"
PROBE_REPORT = "raw_probe.txt"
REPORT_FILES = ("summary.json", "blocks.csv")
SESSION_NAME = re.compile(r"R[0-9A-F]{8}[0-9]{3}", re.IGNORECASE | re.ASCII)
RUN_MARKERS = {
    "quick": "smoke.once", "full": "full.once", "cancel": "cancel.once", "bench": "bench.once"
}


def directory_entries(ftp):
    """Aurora needs CWD before LIST; a path argument can list the old CWD."""
    lines = []
    ftp.retrlines("LIST", lines.append)
    entries = {}
    for line in lines:
        fields = line.split(maxsplit=8)
        if len(fields) == 9 and fields[0][0] in "d-":
            name = fields[-1]
            entries[name.casefold()] = (name, fields[0][0] == "d")
    return entries


def change_to(ftp, name, path):
    ftp.cwd(name)
    actual = ftp.pwd().strip("/").casefold()
    if path.strip("/").casefold() != actual:
        raise RuntimeError(f"Unexpected FTP directory after CWD {path}: {ftp.pwd()}")


def open_app(ftp, *, create=False):
    if ftp.pwd() != "/":
        change_to(ftp, "/", "/")
    change_to(ftp, "Hdd1", "/Hdd1")
    change_to(ftp, "Apps", "/Hdd1/Apps")
    entry = directory_entries(ftp).get("discscan")
    if entry is None:
        if not create:
            return False
        ftp.mkd("DiscScan")
    elif not entry[1]:
        raise RuntimeError("Hdd1:/Apps/DiscScan is not a directory")
    change_to(ftp, "DiscScan", APP_PATH)
    return True


def inspect(ftp):
    if not open_app(ftp):
        print(f"Read-only access confirmed. {APP_PATH} does not exist.")
        return
    print(f"Read-only access confirmed. {APP_PATH}")
    entries = directory_entries(ftp)
    for key in (APP_XEX, PROBE_XEX, *RUN_MARKERS.values(), "reports"):
        entry = entries.get(key)
        if entry:
            print(f"  {entry[0]}{'/' if entry[1] else ''}")


def record_digest(block, digest):
    length, crc = digest
    return length + len(block), zlib.crc32(block, crc)


def local_digest(source):
    digest = (0, 0)
    for block in iter(lambda: source.read(64 * 1024), b""):
        digest = record_digest(block, digest)
    source.seek(0)
    return digest


def remote_digest(ftp, name, output=None):
    digest = (0, 0)

    def consume(block):
        nonlocal digest
        digest = record_digest(block, digest)
        if output is not None:
            output.write(block)

    ftp.retrbinary(f"RETR {name}", consume, blocksize=64 * 1024)
    return digest


def describe_digest(digest):
    length, crc = digest
    return f"{length} bytes, CRC32 {crc:08X}"


def upload_verified(ftp, source, target, *, replace=False):
    """Stage in the app directory and verify RETR before changing the target."""
    current = directory_entries(ftp).get(target.casefold())
    if current and (current[1] or not replace):
        raise RuntimeError(f"{target} already exists. The existing path was preserved.")

    token = uuid.uuid4().hex[:12]
    stage = f"upload-{token}-{target}"
    expected = local_digest(source)
    ftp.storbinary(f"STOR {stage}", source, blocksize=64 * 1024)
    if remote_digest(ftp, stage) != expected:
        ftp.delete(stage)
        raise RuntimeError(f"Staged upload of {target} failed size/CRC32 verification")

    # Check again in case a different client populated the name during STOR.
    before_promotion = directory_entries(ftp).get(target.casefold())
    if before_promotion != current:
        raise RuntimeError(f"FTP target {target} changed during staging. Staged file retained as {stage}.")
    backup = None
    if current:
        backup = f"backup-{token}-{target}"
        ftp.rename(current[0], backup)
        print(f"Preserved previous {target} as {backup}")

    try:
        ftp.rename(stage, target)
    except ftplib.error_perm:
        if backup and target.casefold() not in directory_entries(ftp):
            ftp.rename(backup, current[0])
        raise

    actual = remote_digest(ftp, target)
    if actual != expected:
        raise RuntimeError(f"Promoted file {target} failed final size/CRC32 verification")
    print(f"Verified {APP_PATH}/{target} ({describe_digest(actual)})")


def deploy(ftp, artifact, target, *, replace=False, smoke=False):
    with artifact.open("rb") as source:
        if source.read(4) != b"XEX2":
            raise RuntimeError(f"{artifact} lacks the XEX2 signature")
        source.seek(0)
        open_app(ftp, create=True)
        upload_verified(ftp, source, target, replace=replace)
    if smoke:
        set_run_marker(ftp, "quick")


def set_run_marker(ftp, mode):
    marker = RUN_MARKERS[mode]
    entries = directory_entries(ftp)
    pending = [name for name in RUN_MARKERS.values() if name != marker and name in entries]
    if pending:
        raise RuntimeError(f"DiscScan already has a pending run marker: {', '.join(pending)}")
    payload = b"1\n"
    if marker in entries and not entries[marker][1] and remote_digest(ftp, marker) == record_digest(payload, (0, 0)):
        print(f"Verified existing {APP_PATH}/{marker}")
        return
    upload_verified(ftp, io.BytesIO(payload), marker, replace=True)


def arm(ftp, mode):
    if not open_app(ftp):
        raise RuntimeError(f"{APP_PATH} does not exist")
    set_run_marker(ftp, mode)


def launch(ftp, target):
    if not open_app(ftp):
        raise RuntimeError(f"{APP_PATH} does not exist")
    entry = directory_entries(ftp).get(target.casefold())
    if not entry or entry[1]:
        raise RuntimeError(f"{APP_PATH}/{target} was not found")
    change_to(ftp, "/", "/")
    reply = ftp.sendcmd(f"SITE LAUNCH {APP_PATH.lstrip('/')}/{target}")
    print(reply)
    if not reply.startswith("200"):
        raise RuntimeError("Aurora did not confirm that it accepted the launch command")


def open_reports(ftp, *, missing_ok=False):
    if not open_app(ftp):
        if missing_ok:
            return False
        raise RuntimeError(f"{APP_PATH} does not exist")
    if missing_ok and "reports" not in directory_entries(ftp):
        return False
    change_to(ftp, "Reports", f"{APP_PATH}/Reports")
    return True


def report_sessions(entries):
    return sorted(
        (name for name, is_dir in entries.values() if is_dir and SESSION_NAME.fullmatch(name)),
        key=str.upper,
    )


def list_sessions(ftp):
    if open_reports(ftp, missing_ok=True):
        for name in report_sessions(directory_entries(ftp)):
            print(name)


def download(ftp, name, destination):
    if destination.exists():
        raise FileExistsError(destination)
    temporary = destination.with_name(f".{destination.name}.{uuid.uuid4().hex[:12]}.part")
    try:
        with temporary.open("xb") as output:
            digest = remote_digest(ftp, name, output)
        if destination.exists():
            raise FileExistsError(destination)
        temporary.rename(destination)
    finally:
        temporary.unlink(missing_ok=True)
    print(f"Saved {destination} ({describe_digest(digest)})")
    return digest


def validate_reports(directory):
    with (directory / "summary.json").open(encoding="utf-8") as source:
        summary = json.load(source)
    if summary.get("schema") != 1 or summary.get("app") != "DiscScan":
        raise ValueError("Unexpected report schema")
    coverage = summary["coverage"]
    keys = ("planned_bytes", "read_bytes", "unread_bytes", "unchecked_bytes")
    planned, read, unread, unchecked = (coverage[key] for key in keys)
    if any(type(coverage[key]) is not int or coverage[key] < 0 for key in keys):
        raise ValueError("Coverage values must be nonnegative integers")
    if planned != read + unread + unchecked:
        raise ValueError("Coverage does not add up")

    count = 0
    with (directory / "blocks.csv").open(newline="", encoding="latin-1") as source:
        rows = csv.reader(source, strict=True)
        header = next(rows, [])
        if len(header) < 3 or header[:2] != ["kind", "path"]:
            raise ValueError("Unexpected blocks.csv header")
        for row in rows:
            if len(row) != len(header) or row[0] not in {"file", "block", "gap"}:
                raise ValueError(f"Malformed blocks.csv record {count + 1}")
            count += 1
    if count != summary["blocks_csv_rows"]:
        raise ValueError(f"Expected {summary['blocks_csv_rows']} CSV records, found {count}")
    print(f"Validated {count} CSV records, coverage and JSON schema")


def fetch(ftp, destination, session, validate):
    open_reports(ftp)
    entries = directory_entries(ftp)
    sessions = report_sessions(entries)
    if session is not None:
        match = entries.get(session.casefold())
        if not match or not match[1]:
            raise RuntimeError(f"Report session {session} was not found")
        session = match[0]
    elif sessions:
        session = sessions[-1]
    else:
        raise RuntimeError("No DiscScan report sessions were found")

    change_to(ftp, session, f"{APP_PATH}/Reports/{session}")
    local = destination / session
    local.mkdir(parents=True, exist_ok=False)
    summary_digest = download(ftp, REPORT_FILES[0], local / REPORT_FILES[0])
    download(ftp, REPORT_FILES[1], local / REPORT_FILES[1])
    if remote_digest(ftp, REPORT_FILES[0]) != summary_digest:
        raise RuntimeError("The Xbox summary changed during download. The downloaded files were retained.")
    if validate:
        validate_reports(local)


def fetch_probe(ftp, destination):
    open_reports(ftp)
    destination.mkdir(parents=True, exist_ok=True)
    download(ftp, PROBE_REPORT, destination / PROBE_REPORT)


def session_argument(value):
    if not SESSION_NAME.fullmatch(value):
        raise argparse.ArgumentTypeError("expected R followed by 8 hexadecimal and 3 decimal digits")
    return value


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host")
    parser.add_argument("--port", type=int, default=21)
    parser.add_argument("--timeout", type=float, default=15)
    parser.add_argument("--stdin-auth", action="store_true", help="read username and password from two stdin lines")
    sub = parser.add_subparsers(dest="action", required=True)
    sub.add_parser("inspect", help="only inspect the DiscScan directory")
    for action in ("deploy", "deploy-probe"):
        upload = sub.add_parser(action, help="upload an XEX, verify it, and leave the console in Aurora")
        upload.add_argument("artifact", type=Path)
        upload.add_argument("--replace", action="store_true", help="preserve the existing XEX as a backup")
        if action == "deploy":
            upload.add_argument("--smoke", action="store_true", help="write the one-shot smoke test marker")
    sub.add_parser("launch", help="launch default.xex from Aurora")
    sub.add_parser("launch-probe", help="launch raw_probe.xex from Aurora")
    one_shot = sub.add_parser("arm", help="set a one-shot mode for the next DiscScan launch")
    one_shot.add_argument("mode", choices=RUN_MARKERS)
    sub.add_parser("sessions", help="list DiscScan report sessions without writing to the console")
    get = sub.add_parser("fetch", help="download the latest or a selected report session")
    get.add_argument("destination", type=Path)
    which = get.add_mutually_exclusive_group()
    which.add_argument("--session", type=session_argument)
    which.add_argument("--latest", action="store_true")
    get.add_argument("--validate", action="store_true")
    sub.add_parser("fetch-probe").add_argument("destination", type=Path)
    sub.add_parser("validate", help="validate an already downloaded local session").add_argument("directory", type=Path)
    args = parser.parse_args()
    if args.action != "validate" and not args.host:
        parser.error("--host is required for FTP operations")
    return args


def credentials(from_stdin):
    if from_stdin:
        user = sys.stdin.readline().rstrip("\r\n")
        password = sys.stdin.readline().rstrip("\r\n")
    else:
        user = os.getenv("DISCSCAN_FTP_USER")
        password = os.getenv("DISCSCAN_FTP_PASSWORD")
        if user is None:
            user = getpass.getpass("FTP username: ")
        if password is None:
            password = getpass.getpass("FTP password: ")
    if not user or not password or any(c in user + password for c in "\r\n"):
        raise ValueError("Supply both FTP credentials via stdin or the environment")
    return user, password


def main():
    args = arguments()
    try:
        if args.action == "validate":
            validate_reports(args.directory)
            return 0
        user, password = credentials(args.stdin_auth)
        with ftplib.FTP(encoding="latin-1", timeout=args.timeout) as ftp:
            ftp.connect(args.host, args.port)
            try:
                ftp.login(user, password)
            except ftplib.Error:
                raise RuntimeError("Aurora FTP login failed") from None
            if args.action == "inspect":
                inspect(ftp)
            elif args.action == "deploy":
                deploy(ftp, args.artifact, APP_XEX, replace=args.replace,
                       smoke=args.smoke)
            elif args.action == "deploy-probe":
                deploy(ftp, args.artifact, PROBE_XEX, replace=args.replace)
            elif args.action == "arm":
                arm(ftp, args.mode)
            elif args.action == "sessions":
                list_sessions(ftp)
            elif args.action in {"launch", "launch-probe"}:
                launch(ftp, APP_XEX if args.action == "launch" else PROBE_XEX)
            elif args.action == "fetch":
                fetch(ftp, args.destination, args.session, args.validate)
            elif args.action == "fetch-probe":
                fetch_probe(ftp, args.destination)
    except (ftplib.Error, OSError, EOFError, ValueError, KeyError, csv.Error, RuntimeError) as error:
        print(f"DiscScan: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
