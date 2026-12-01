# MiniDB

MiniDB is a single-process embedded relational database engine written in C17. It stores one `students` table in a custom paged file. SQL, the benchmark, and the tests use the same storage and indexing code. The core engine depends only on the C runtime and operating-system file APIs.

## Run the demo on Windows

Open PowerShell in this folder. The Windows x64 executables are included. To see the index at work immediately, run the same missing-ID query two ways on the supplied 100,000-row database.

```powershell
.\minidb.exe .\demo\students-100k.db .\demo\compare.sql
```

Both queries return zero rows. The scan examines 100,000 IDs and visits 2,084 data pages. The index compares 18 keys and visits two index pages.

To demonstrate persistence, use a fresh filename for the first command. It creates the table, inserts three named students, and exits. The second command opens that file in another process, retrieves Karthik Pai by ID 76, and lists all three students in ID order. Repeat the second command whenever you want.

```powershell
.\minidb.exe students.db demo\create.sql
.\minidb.exe students.db demo\reopen.sql
.\minidb.exe students.db
```

## SQL and shell commands

```sql
CREATE TABLE students (id INT PRIMARY KEY, name TEXT, branch TEXT);
INSERT INTO students VALUES (76, 'Karthik Pai', 'CSE');
SELECT * FROM students;
SELECT * FROM students WHERE id = 76;
SELECT * FROM students ORDER BY id;
```

IDs are unique signed 32-bit integers. Names can occupy up to 63 bytes and branches up to 15 bytes. Use single quotes for strings and two adjacent quotes for an apostrophe, as in `'O''Brien'`. The lexer accepts case-insensitive keywords, multiline SQL, and `--` line comments. End each SQL statement with a semicolon.

| Shell command | Effect |
| --- | --- |
| `.mode scan` | Use a sequential scan for the next and subsequent ID lookups. |
| `.mode index` | Restore the default B+ tree lookup. |
| `.stats` | Print the method, key comparisons, and logical page visits for the last successful SELECT. |
| `.help` / `.exit` | Show shell help / flush and close the file. |

Put each dot command on its own line. A script continues after a rejected statement and exits with a nonzero status if any statement failed.

## How the engine works

1. **SQL and execution.** The CLI parses a complete statement into an operation and its arguments before it calls the engine. The public interface in `src/db.h` also supports direct embedding. Link `pager.c`, `table.c`, and `tree.c` with your C application. Row callbacks receive a temporary record and should finish processing it before returning.
2. **Pager.** Each file uses 4,096-byte pages and little-endian integer fields. Page 0 stores the format signature, version, page size, and clean-close flag. Page 1 stores the table's root, first and last data pages, and row count. A 64-frame LRU cache pins pages during use and writes dirty pages on eviction or clean close.
3. **Table and cursor.** Each data page holds up to 48 fixed-width rows. A row uses 84 bytes for the ID, name, and branch. Rows append in insertion order. A scan walks the linked data pages one at a time, comparing IDs until it finds a match or reaches the end.
4. **B+ tree.** Each leaf stores up to 340 sorted keys and their data-page and slot addresses. An internal node stores up to 510 separator keys and 511 children. Inserts split full leaves, propagate separators through full internal nodes, and persist a new root when necessary. Ordered selection traverses sibling leaves and fetches the corresponding rows.
5. **Write behavior.** A statement pins the pages it modifies and keeps their original contents until it succeeds. Duplicate IDs and invalid SQL leave the table and index intact. One process holds the database file at a time. Persistence is guaranteed after normal close. An interrupted write session can leave the file flagged as unclean. The engine refuses to reopen that file and requires a clean copy. This prototype has no crash-recovery journal.

## Measured performance

Windows x64, Intel Core Ultra 7 155U, GCC 14.2.0 with `-O2`. Values below are from the included run. Each latency is the median of five batch averages, with 200 lookups per batch.

| Records | Missing ID, scan | Missing ID, B+ tree | Page visits, scan | Page visits, B+ tree |
| ---: | ---: | ---: | ---: | ---: |
| 1,000 | 2.46 µs | 0.28 µs | 21 | 2 |
| 10,000 | 943.54 µs | 1.08 µs | 209 | 2 |
| 100,000 | 22,297.34 µs | 13.21 µs | 2,084 | 2 |

Each dataset contains even IDs in a deterministic shuffled insertion order, seeded with `20261126`. Both methods use the same 200 distinct present IDs and 200 interleaved absent IDs. The driver verifies the full returned records against the generated values before timing. It alternates method order between rounds, opens a fresh MiniDB cache for each batch, and leaves the operating-system cache in its normal state. Timing covers the lookup loop and counter accumulation. Database creation, SQL parsing, console output, opening, and closing occur outside the timer.

A logical page visit counts one pager request, including a cache hit. Each key examined counts as one comparison. The scan takes up to O(n) comparisons. Index lookup descends one node per tree level, binary-searching each node, and fetches one data page for a present ID. All three measured trees had two levels. The larger structural test also exercises a three-level tree. Repeated runs can produce different timings as operating-system caching and machine load vary.

[Lookup time plot](results/lookup-time.png) · [Page visits plot](results/page-visits.png) · [Summary CSV](results/summary.csv) · [All 60 measured batches](results/runs.csv)

## Rebuild, test, and reproduce

From this folder on Windows with GCC, MinGW Make and Python 3:

```powershell
mingw32-make
mingw32-make test
py benchmark\run.py --csv-only
```

To regenerate the plots, install Matplotlib in a virtual environment and use that interpreter to run the benchmark:

```powershell
py -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r benchmark\requirements.txt
.\.venv\Scripts\python.exe benchmark\run.py
```

The driver writes to `results` by default. Use `--out <directory>` to preserve an earlier run or `--keep-largest <new-file.db>` to save the generated 100,000-row database. After installing Matplotlib into the interpreter chosen by Make, `mingw32-make benchmark` also runs the entire experiment. On a POSIX toolchain, the Makefile uses `make` and `python3`. The packaged binaries and reported measurements were tested on Windows.

The eight integration tests cover SQL and text limits, rejected statements, process locking, unclean files, and reopening across splits. The largest test builds a 140,000-row tree, checks every indexed row against a scan, and decodes the database file independently to validate separator keys, leaf links, row addresses, tree balance, and page reachability.

