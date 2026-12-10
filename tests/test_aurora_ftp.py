import contextlib
import ftplib
import io
import unittest
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import aurora_ftp as aurora


class FakeFTP:
    def __init__(self, *, has_app=True, files=None):
        self.current = "/"
        self.directories = {"/", "/Hdd1", "/Hdd1/Apps"}
        if has_app:
            self.directories.add(aurora.APP_PATH)
        self.files = dict(files or {})
        self.commands = []
        self.corrupt_stage_read = False
        self.fail_promotion = False

    def pwd(self):
        return self.current.rstrip("/") + "/"

    def cwd(self, name):
        self.commands.append(("CWD", name))
        target = "/" if name == "/" else f"{self.current.rstrip('/')}/{name}"
        if target not in self.directories:
            raise ftplib.error_perm("550 No such directory")
        self.current = target

    def mkd(self, name):
        self.commands.append(("MKD", name))
        self.directories.add(f"{self.current}/{name}")

    def retrlines(self, command, consume):
        assert command == "LIST"
        prefix = self.current.rstrip("/") + "/"
        for directory in sorted(self.directories):
            name = directory.removeprefix(prefix)
            if name and "/" not in name:
                consume(f"drwxrwxrwx 1 root root 0 Jan 01 2000 {name}")
        if self.current == aurora.APP_PATH:
            for name in self.files:
                consume(f"-rwxrwxrwx 1 root root 42 Jan 01 2000 {name}")

    def storbinary(self, command, source, **_):
        assert self.current == aurora.APP_PATH
        _, name = command.split(maxsplit=1)
        self.commands.append(("STOR", name))
        self.files[name] = source.read()

    def retrbinary(self, command, consume, **_):
        assert self.current == aurora.APP_PATH
        _, name = command.split(maxsplit=1)
        self.commands.append(("RETR", name))
        data = self.files[name]
        if self.corrupt_stage_read and name.startswith("upload-"):
            data = data[:-1] + bytes((data[-1] ^ 1,))
        consume(data[:2])
        consume(data[2:])

    def delete(self, name):
        assert self.current == aurora.APP_PATH
        self.commands.append(("DELE", name))
        del self.files[name]

    def rename(self, old, new):
        assert self.current == aurora.APP_PATH and new not in self.files
        self.commands.append(("RENAME", old, new))
        if self.fail_promotion and old.startswith("upload-"):
            raise ftplib.error_perm("550 Promotion denied")
        self.files[new] = self.files.pop(old)

    def sendcmd(self, command):
        assert self.current == "/"
        self.commands.append(("SITE", command))
        return "200 Launching Game"


class TransferTest(unittest.TestCase):
    def setUp(self):
        self.output = contextlib.redirect_stdout(io.StringIO())
        self.output.__enter__()
        self.addCleanup(self.output.__exit__, None, None, None)

    def test_inspect_never_creates_directory(self):
        ftp = FakeFTP(has_app=False)
        aurora.inspect(ftp)
        self.assertEqual(ftp.commands, [("CWD", "Hdd1"), ("CWD", "Apps")])

    def test_binary_verified_before_and_after_promotion(self):
        ftp = FakeFTP(has_app=False)
        self.assertTrue(aurora.open_app(ftp, create=True))
        data = b"XEX2\x00\xff\x0d\x0a"
        aurora.upload_verified(ftp, io.BytesIO(data), aurora.APP_XEX)
        stored = [cmd for cmd in ftp.commands if cmd[0] in {"STOR", "RETR", "RENAME"}]
        stage = stored[0][1]
        self.assertEqual(stored, [
            ("STOR", stage), ("RETR", stage), ("RENAME", stage, aurora.APP_XEX), ("RETR", aurora.APP_XEX),
        ])
        self.assertEqual(ftp.files, {aurora.APP_XEX: data})

    def test_refuses_unapproved_replacement(self):
        ftp = FakeFTP(files={aurora.APP_XEX: b"old"})
        aurora.open_app(ftp)
        with self.assertRaisesRegex(RuntimeError, "already exists"):
            aurora.upload_verified(ftp, io.BytesIO(b"new"), aurora.APP_XEX)
        self.assertEqual(ftp.files, {aurora.APP_XEX: b"old"})
        self.assertTrue(all(command[0] == "CWD" for command in ftp.commands))

    def test_replacement_retains_backup(self):
        ftp = FakeFTP(files={aurora.APP_XEX: b"old"})
        aurora.open_app(ftp)
        aurora.upload_verified(ftp, io.BytesIO(b"new"), aurora.APP_XEX, replace=True)
        self.assertEqual(ftp.files.pop(aurora.APP_XEX), b"new")
        self.assertEqual(list(ftp.files.values()), [b"old"])
        self.assertTrue(next(iter(ftp.files)).startswith("backup-"))

    def test_corrupt_same_length_stage_preserves_existing_file(self):
        ftp = FakeFTP(files={aurora.APP_XEX: b"old"})
        ftp.corrupt_stage_read = True
        aurora.open_app(ftp)
        with self.assertRaisesRegex(RuntimeError, "CRC32"):
            aurora.upload_verified(ftp, io.BytesIO(b"new"), aurora.APP_XEX, replace=True)
        self.assertEqual(ftp.files, {aurora.APP_XEX: b"old"})
        self.assertFalse(any(command[0] == "RENAME" for command in ftp.commands))

    def test_refused_promotion_restores_original_filename(self):
        ftp = FakeFTP(files={aurora.APP_XEX: b"old"})
        ftp.fail_promotion = True
        aurora.open_app(ftp)
        with self.assertRaises(ftplib.error_perm):
            aurora.upload_verified(ftp, io.BytesIO(b"new"), aurora.APP_XEX, replace=True)
        self.assertEqual(ftp.files.pop(aurora.APP_XEX), b"old")
        self.assertEqual(list(ftp.files.values()), [b"new"])

    def test_launch_command_is_scoped_to_discscan_executable(self):
        ftp = FakeFTP(files={aurora.PROBE_XEX: b"XEX2"})
        aurora.launch(ftp, aurora.PROBE_XEX)
        self.assertEqual(ftp.commands[-1], ("SITE", "SITE LAUNCH Hdd1/Apps/DiscScan/raw_probe.xex"))

    def test_arm_verifies_only_requested_marker(self):
        ftp = FakeFTP()
        aurora.arm(ftp, "full")
        self.assertEqual(ftp.files, {"full.once": b"1\n"})
        self.assertEqual(ftp.commands[-1], ("RETR", "full.once"))

    def test_arm_refuses_different_pending_mode(self):
        ftp = FakeFTP(files={"smoke.once": b"1\n"})
        with self.assertRaisesRegex(RuntimeError, r"pending run marker: smoke\.once"):
            aurora.arm(ftp, "cancel")
        self.assertEqual(ftp.files, {"smoke.once": b"1\n"})
        self.assertTrue(all(command[0] == "CWD" for command in ftp.commands))

    def test_arm_of_same_verified_marker_is_idempotent(self):
        ftp = FakeFTP(files={"cancel.once": b"1\n"})
        aurora.arm(ftp, "cancel")
        self.assertEqual(ftp.files, {"cancel.once": b"1\n"})
        self.assertFalse(any(command[0] == "STOR" for command in ftp.commands))

    def test_sessions_excludes_non_session_directories(self):
        ftp = FakeFTP()
        reports = f"{aurora.APP_PATH}/Reports"
        ftp.directories.update({
            reports, f"{reports}/R00000001002", f"{reports}/R00000001000", f"{reports}/other",
        })
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            aurora.list_sessions(ftp)
        self.assertEqual(output.getvalue().splitlines(), ["R00000001000", "R00000001002"])
        self.assertTrue(all(command[0] == "CWD" for command in ftp.commands))


if __name__ == "__main__":
    unittest.main()
