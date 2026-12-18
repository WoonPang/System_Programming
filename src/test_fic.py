"""Reproducible integration tests for fic. Requires Python 3 and a non-root user."""

import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest


FIC = str(Path(sys.argv.pop(1)).resolve())
CLEAN = b"SUMMARY added=0 deleted=0 modified=0\n"


def children_of(pid):
    if sys.platform.startswith("linux"):
        try:
            children = Path(f"/proc/{pid}/task/{pid}/children").read_text()
            return [int(child) for child in children.split()]
        except FileNotFoundError:
            return []
    table = subprocess.check_output(["ps", "-axo", "pid=,ppid="], text=True)
    return [int(child) for child, parent in (row.split() for row in table.splitlines())
            if int(parent) == pid]


class FicTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="fic-test-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.data = self.root / "data"
        self.state = self.root / "state"
        self.data.mkdir()
        self.state.mkdir()
        self.baseline = self.state / "baseline.tsv"
        self.log = self.state / "report.log"

    def args(self, command, data=None, state=None):
        return [FIC, command, str(data or self.data), str(state or self.state)]

    def run_fic(self, command, code, data=None, state=None):
        result = subprocess.run(self.args(command, data, state), capture_output=True, timeout=15)
        self.assertEqual(result.returncode, code, result)
        return result

    def normal_snapshot(self):
        (self.data / "a.txt").write_bytes(b"123456789")
        self.run_fic("init", 0)
        self.run_fic("check", 0)

    def freeze_scan(self):
        large = self.data / "large.bin"
        with large.open("wb") as file:
            file.truncate(1024 * 1024 * 1024)
        process = subprocess.Popen(self.args("check"), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(self.stop_scan, process)
        deadline = time.monotonic() + 5
        while process.poll() is None and time.monotonic() < deadline:
            for pid in children_of(process.pid):
                try:
                    os.kill(pid, signal.SIGSTOP)
                except ProcessLookupError:
                    continue
                return process, pid, large
            time.sleep(0.003)
        self.fail("could not pause the scanner while it held the state directory lock")

    @staticmethod
    def stop_scan(process):
        if process.poll() is None:
            process.send_signal(signal.SIGINT)
        try:
            process.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            for child in children_of(process.pid):
                try:
                    os.kill(child, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            process.kill()
            process.communicate(timeout=5)

    def test_01_recursive_and_crc(self):
        (self.data / "sub").mkdir()
        (self.data / "sub/a.txt").write_bytes(b"123456789")
        self.assertEqual(self.run_fic("init", 0).stdout, b"BASELINE 1 files\n")
        records = self.baseline.read_bytes().splitlines()
        self.assertEqual(len(records), 2)
        self.assertEqual(records[1].split(b"\t")[0], b"sub/a.txt".hex().encode())
        self.assertTrue(records[1].endswith(b"\tcbf43926"), records)
        self.assertEqual(self.run_fic("check", 0).stdout, CLEAN)
        self.assertEqual(self.log.read_bytes(), CLEAN)

    def test_02_crc_only_change_added_deleted(self):
        edited = self.data / "edit.txt"
        edited.write_bytes(b"abc")
        (self.data / "old.txt").touch()
        self.run_fic("init", 0)
        expected_baseline = self.baseline.read_bytes()
        old = edited.stat()
        edited.write_bytes(b"xyz")
        os.utime(edited, ns=(old.st_atime_ns, old.st_mtime_ns))
        self.assertEqual((edited.stat().st_size, edited.stat().st_mtime_ns),
                         (old.st_size, old.st_mtime_ns))
        (self.data / "old.txt").unlink()
        (self.data / "new.txt").touch()
        expected = (b"MODIFIED edit.txt\nADDED new.txt\nDELETED old.txt\n"
                    b"SUMMARY added=1 deleted=1 modified=1\n")
        self.assertEqual(self.run_fic("check", 1).stdout, expected)
        self.assertEqual(self.log.read_bytes(), expected)
        self.assertEqual(self.baseline.read_bytes(), expected_baseline)

    @unittest.skipIf(os.geteuid() == 0, "root bypasses the permission test")
    def test_03_unreadable_preserves_outputs(self):
        self.normal_snapshot()
        file = self.data / "a.txt"
        old_base, old_log = self.baseline.read_bytes(), self.log.read_bytes()
        file.chmod(0)
        self.addCleanup(file.chmod, 0o600)
        result = self.run_fic("check", 2)
        self.assertIn(b"a.txt", result.stderr)
        self.assertIn(b"Permission denied", result.stderr)
        self.assertEqual(result.stdout, b"")
        self.assertEqual(self.log.read_bytes(), old_log)
        self.assertEqual(self.baseline.read_bytes(), old_base)

    def test_04_sigint_cancels_and_reaps(self):
        self.normal_snapshot()
        old_base, old_log = self.baseline.read_bytes(), self.log.read_bytes()
        process, child, large = self.freeze_scan()
        process.send_signal(signal.SIGINT)
        stdout, stderr = process.communicate(timeout=6)
        self.assertEqual((process.returncode, stdout, stderr), (130, b"", b"CANCELLED\n"))
        with self.assertRaises(ProcessLookupError):
            os.kill(child, 0)
        self.assertEqual(self.baseline.read_bytes(), old_base)
        self.assertEqual(self.log.read_bytes(), old_log)
        self.assertEqual(sorted(p.name for p in self.state.iterdir()),
                         [".fic.lock", "baseline.tsv", "report.log"])
        large.unlink()
        self.assertEqual(self.run_fic("check", 0).stdout, CLEAN)

    def test_05_competing_fic_process(self):
        self.normal_snapshot()
        process, child, large = self.freeze_scan()
        result = self.run_fic("check", 2)
        self.assertEqual(result.stderr, b"ERROR state directory is busy\n")
        self.assertEqual(self.log.read_bytes(), CLEAN)
        os.kill(child, signal.SIGCONT)
        stdout, stderr = process.communicate(timeout=15)
        self.assertEqual((process.returncode, stderr), (1, b""))
        self.assertIn(b"ADDED large.bin\n", stdout)
        large.unlink()
        self.assertEqual(self.run_fic("check", 0).stdout, CLEAN)

    def test_06_missing_or_mismatched_baseline(self):
        self.assertIn(b"baseline.tsv", self.run_fic("check", 2).stderr)
        self.run_fic("init", 0)
        alternate = self.root / "other"
        alternate.mkdir()
        self.assertIn(b"root does not match", self.run_fic("check", 2, data=alternate).stderr)
        self.assertFalse(self.log.exists())

    def test_07_existing_baseline_is_refused(self):
        self.normal_snapshot()
        original = self.baseline.read_bytes()
        (self.data / "new.txt").touch()
        self.assertIn(b"baseline.tsv", self.run_fic("init", 2).stderr)
        self.assertEqual(self.baseline.read_bytes(), original)

    def test_08_symlinks_and_fifo_are_excluded(self):
        self.normal_snapshot()
        (self.data / "link").symlink_to("a.txt")
        (self.data / "link_to_root").symlink_to(self.root, target_is_directory=True)
        os.mkfifo(self.data / "queue")
        self.assertEqual(self.run_fic("check", 0).stdout, CLEAN)

    def test_09_malformed_records_preserve_log(self):
        self.normal_snapshot()
        original = self.baseline.read_bytes()
        entry = original.splitlines(keepends=True)[1]
        variants = [b"bad\n", original[:-1], original + entry,
                    original.replace(b"cbf43926", b"cb\0f43926")]
        for damaged in variants:
            with self.subTest(damaged=damaged):
                self.baseline.write_bytes(damaged)
                self.run_fic("check", 2)
                self.assertEqual(self.log.read_bytes(), CLEAN)
                self.assertEqual(self.baseline.read_bytes(), damaged)

    def test_10_many_records_and_control_bytes(self):
        for index in range(400):
            (self.data / f"file_{index:04d}").touch()
        odd = self.data / "line\nbreak\t\\file"
        odd.touch()
        self.assertEqual(self.run_fic("init", 0).stdout, b"BASELINE 401 files\n")
        odd.unlink()
        result = self.run_fic("check", 1)
        self.assertEqual(result.stdout, b"DELETED line\\x0abreak\\x09\\x5cfile\n"
                                       b"SUMMARY added=0 deleted=1 modified=0\n")
        self.assertEqual(self.log.read_bytes(), result.stdout)

    def test_11_state_cannot_be_inside_target(self):
        inside = self.data / "state"
        inside.mkdir()
        self.assertIn(b"outside", self.run_fic("init", 2, state=inside).stderr)
        self.assertEqual(list(inside.iterdir()), [])


if __name__ == "__main__":
    os.environ["LC_ALL"] = "C"
    unittest.main(verbosity=2)
