"""End-to-end checks run against the release CLI, with independent disk checks."""
import os
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / ("minidb.exe" if os.name == "nt" else "minidb")
CREATE = "CREATE TABLE students (id INT PRIMARY KEY, name TEXT, branch TEXT);\n"


def sql(db, text, expected=0):
    result = subprocess.run([EXE, db], input=text, capture_output=True,
                            encoding="utf-8", timeout=120)
    if result.returncode != expected:
        raise AssertionError(f"status {result.returncode}, stderr {result.stderr[:1000]}")
    return result


def records(output):
    return [line.split("\t") for line in output.splitlines()
            if "\t" in line and not line.startswith("id\t")]


def insert(key):
    return f"INSERT INTO students VALUES ({key}, 'Student {key}', 'CSE');\n"


def audit_pages(test, path, expected_ids):
    """Read the documented format independently from the engine and its API."""
    blob = path.read_bytes()
    test.assertEqual(len(blob) % 4096, 0)
    test.assertEqual(blob[:8], b"MINIDB1\0")
    test.assertEqual(blob[16], 0)
    pages = [memoryview(blob)[i:i+4096] for i in range(0, len(blob), 4096)]
    root, first, last, rows = struct.unpack_from("<IIII", pages[1], 4)
    test.assertEqual(rows, len(expected_ids))
    heap = {}
    heap_pages = set()
    page = first
    previous = 0
    while page:
        test.assertNotIn(page, heap_pages)
        heap_pages.add(page)
        raw = pages[page]
        test.assertEqual(raw[0], 2)
        n, following = struct.unpack_from("<II", raw, 4)
        test.assertTrue(1 <= n <= 48)
        for slot in range(n):
            key, = struct.unpack_from("<i", raw, 16 + 84 * slot)
            heap[page, slot] = key
        previous, page = page, following
    test.assertEqual(last, previous)

    visited = set()
    leaves = []
    addresses = {}
    depths = set()

    def walk(node, depth):
        test.assertNotIn(node, visited)
        visited.add(node)
        raw = pages[node]
        n, link = struct.unpack_from("<II", raw, 4)
        if raw[0] == 3:
            test.assertLessEqual(n, 340)
            if node != root:
                test.assertGreaterEqual(n, 170)
            depths.add(depth)
            leaves.append((node, link))
            keys = []
            for i in range(n):
                key, page, slot = struct.unpack_from("<iII", raw, 16 + 12 * i)
                test.assertNotIn(key, addresses)
                test.assertEqual(heap[page, slot], key)
                addresses[key] = (page, slot)
                keys.append(key)
            test.assertEqual(keys, sorted(keys))
            return (keys[0], keys[-1]) if keys else (None, None)
        test.assertEqual(raw[0], 4)
        test.assertTrue((1 if node == root else 255) <= n <= 510)
        low, high = walk(link, depth + 1)
        for i in range(n):
            sep, child = struct.unpack_from("<iI", raw, 16 + 8 * i)
            child_low, child_high = walk(child, depth + 1)
            test.assertLess(high, sep)
            test.assertEqual(child_low, sep)
            high = child_high
        return low, high

    walk(root, 1)
    test.assertEqual(len(depths), 1)
    test.assertEqual([link for _, link in leaves], [node for node, _ in leaves[1:]] + [0])
    test.assertEqual(set(addresses), set(expected_ids))
    test.assertEqual(len(addresses), len(heap))
    test.assertTrue(visited.isdisjoint(heap_pages))
    test.assertEqual(visited | heap_pages, set(range(2, len(pages))))
    return depths.pop()


class MiniDBTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.db = Path(self.tmp.name) / "students.db"

    def test_empty_and_missing_table(self):
        self.assertIn("does not exist", sql(self.db, "SELECT * FROM students;", 1).stderr)
        sql(self.db, CREATE)
        for query in ["SELECT * FROM students;", "SELECT * FROM students ORDER BY id;",
                      "SELECT * FROM students WHERE id=1;"]:
            self.assertIn("0 row(s).", sql(self.db, query).stdout)
        self.assertEqual(audit_pages(self, self.db, []), 1)

    def test_demo_scripts_across_processes(self):
        def script(name):
            return subprocess.check_output([EXE, self.db, ROOT / "demo" / name], text=True)
        self.assertEqual([row[0] for row in records(script("create.sql"))], ["101", "76", "98"])
        reopened = script("reopen.sql")
        self.assertEqual([row[0] for row in records(reopened)], ["76", "76", "98", "101"])
        self.assertIn("method=scan comparisons=3 page_visits=1", reopened)

    def test_sql_strings_and_bounds(self):
        text = ("-- schema\n" + CREATE.lower() +
                "InSeRt Into students VALUES\n(-2147483648, 'O''Brien; -- Pai', 'CSE');"
                "INSERT INTO students VALUES (2147483647, '" + "n"*63 + "', '" + "b"*15 + "');\n"
                "insert into students values (0,'','');\n"
                "SELECT * FROM students ORDER BY id ASC;")
        rows = records(sql(self.db, text).stdout)
        self.assertEqual(rows, [["-2147483648", "O'Brien; -- Pai", "CSE"],
                                ["0", "", ""], ["2147483647", "n"*63, "b"*15]])

    def test_rejections_leave_heap_and_index_unchanged(self):
        sql(self.db, CREATE + insert(76))
        original = self.db.read_bytes()
        commands = [CREATE, insert(76), insert(2147483648), insert(-2147483649),
                    "INSERT INTO students VALUES (2, '" + "z"*64 + "', 'CS');",
                    "INSERT INTO students VALUES (2, 'a', '" + "b"*16 + "');",
                    "INSERT INTO students VALUES (2, 'a', 'CS') trailing;",
                    "CREATE TABLE other (id INT);", "SELECT * FROM ghost;",
                    "INSERT INTO students VALUES(2,'unterminated",
                    "INSERT INTO students VALUES(2,'" + "w"*17000 + "', 'CS');"]
        for command in commands:
            with self.subTest(command=command[:60]):
                self.assertIn("Error:", sql(self.db, command, 1).stderr)
                self.assertEqual(self.db.read_bytes(), original)
        text = insert(76) + insert(77) + "SELECT * FROM students ORDER BY id;"
        self.assertEqual([r[0] for r in records(sql(self.db, text, 1).stdout)], ["76", "77"])

    def test_reopen_between_splits_and_shuffled_lookup_oracle(self):
        keys = list(range(-1300, 1400))
        random.Random(42).shuffle(keys)
        sql(self.db, CREATE)
        for start in range(0, len(keys), 340):
            sql(self.db, "".join(insert(k) for k in keys[start:start+340]))
        expected = [[str(k), f"Student {k}", "CSE"] for k in keys]
        self.assertEqual(records(sql(self.db, "SELECT * FROM students;").stdout), expected)
        self.assertEqual(records(sql(self.db, "SELECT * FROM students ORDER BY id;").stdout),
                         sorted(expected, key=lambda r: int(r[0])))
        queries = "".join(f"SELECT * FROM students WHERE id={k};\n" for k in keys)
        for mode in ("index", "scan"):
            self.assertEqual(records(sql(self.db, f".mode {mode}\n" + queries).stdout), expected)
        self.assertEqual(audit_pages(self, self.db, keys), 2)

    def test_three_level_tree_and_every_indexed_row(self):
        # Monotone inserts split the rightmost internal node. Descending negative
        # IDs then grow the left side of the same persisted tree.
        keys = list(range(90_000)) + list(range(-1, -50_001, -1))
        sql(self.db, CREATE + "".join(insert(k) for k in keys[:90_000]))
        sql(self.db, "".join(insert(k) for k in keys[90_000:]))
        self.assertEqual(audit_pages(self, self.db, keys), 3)
        scan = records(sql(self.db, "SELECT * FROM students;").stdout)
        all_indexed = "".join(f"SELECT * FROM students WHERE id={k};\n" for k in keys)
        self.assertEqual(records(sql(self.db, all_indexed).stdout), scan)
        self.assertEqual(len(scan), len(keys))
        query = "SELECT * FROM students WHERE id=100000;\n.stats\n"
        miss = sql(self.db, ".mode scan\n" + query + ".mode index\n" + query)
        self.assertRegex(miss.stdout, r"method=scan comparisons=140000 page_visits=\d+")
        self.assertRegex(miss.stdout, r"method=index comparisons=\d+ page_visits=3")

    def test_invalid_files_rejected_without_overwrite(self):
        sql(self.db, CREATE)
        original = self.db.read_bytes()
        for bad in [b"x", b"Invalid!" + original[8:], original[:-1],
                    original[:16] + b"\1" + original[17:]]:
            self.db.write_bytes(bad)
            self.assertIn("Error:", sql(self.db, ".exit\n", 1).stderr)
            self.assertEqual(self.db.read_bytes(), bad)

    def test_exclusive_handle_and_unclean_exit(self):
        proc = subprocess.Popen([EXE, self.db], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, text=True)
        try:
            # Produce enough stdout to flush its pipe buffer after CREATE executes.
            proc.stdin.write(CREATE + ".help\n" * 40)
            proc.stdin.flush()
            self.assertEqual(proc.stdout.readline().strip(), "Table created.")
            self.assertIn("locking database", sql(self.db, ".exit\n", 1).stderr)
        finally:
            proc.kill()
            proc.communicate(timeout=10)
        self.assertIn("not closed cleanly", sql(self.db, ".exit\n", 1).stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)

