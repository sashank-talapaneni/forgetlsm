# SQL practice set (ForgetLSM results catalogue)

Twenty exercises on the six-table catalogue (`analysis/schema.sql`), easiest first: SELECT and WHERE, joins, aggregates, GROUP BY and HAVING, subqueries, set operations, window functions, views, DDL, DML, transactions. The data is the five real pilot runs fl_bench wrote on commit 62263d6 (1,000 subjects in each of configurations A, B, C and D, and 10,000 subjects in D: `results/pilot/A_1000` ... `D_10000`), loaded into schema `pilot` of database `forgetlsm`. In A and B (background cleanup) no erasure reached COMPLETED within the 600 s limit, which several exercises use.

Every answer was run against that database by `scripts/sql_run.py practice`. The text block under each answer is psql's real output, pasted by the script, not typed by hand. Exercises that change data run inside `BEGIN ... ROLLBACK`, so the catalogue stays as loaded and the file can be regenerated.

Set up and rerun:

```
psql -d forgetlsm -c 'DROP SCHEMA IF EXISTS pilot CASCADE'     # fresh schema: run_id 1-5 as below
python3 analysis/load_catalogue.py --schema pilot --init --experiment PILOT \
    results/pilot/A_1000 results/pilot/B_1000 results/pilot/C_1000 results/pilot/D_1000 results/pilot/D_10000
python3 scripts/sql_run.py practice          # reruns every answer, rewrites the output blocks
PGOPTIONS='-c search_path=pilot' psql -d forgetlsm   # to try your own answers
```

The tables in one line each:

| Table | One row per | Key columns |
|---|---|---|
| experiment | research question E1-E6, plus PILOT | experiment_id (PK) |
| configuration | engine configuration (A-D plus cleanup settings) | configuration_id (PK), name |
| environment | machine + build fingerprint | environment_id (PK), git_commit, git_dirty |
| run | one fl_bench run directory | run_id (PK), run_label (unique), FKs to experiment, configuration, environment |
| erasure_timeline | erasure request in a run | (run_id, seq) (PK), FK run_id; times in µs since replay start |
| metric | derived number per run, window and operation | (run_id, window, op, name) (PK), FK run_id |

Times in `erasure_timeline` are microseconds; divide by 1e6 for seconds. A step's duration is the difference of two neighbouring columns, for example `t_blocked - t_authorized`.

---

## Part A: SELECT and WHERE

### 1. Runs that did not finish every erasure

List the label, requests and completed count of every run where `completed` is less than `requests`.

**Answer**

```sql
SELECT run_label, requests, completed
FROM run
WHERE completed < requests;
```

```text
 run_label | requests | completed 
-----------+----------+-----------
 A_1000    |       50 |         0
 B_1000    |       50 |         0
(2 rows)
```

### 2. The three slowest replays

Show the three runs with the longest `replay_s`, longest first, with the time rounded to one decimal.

**Answer**

```sql
SELECT run_label, round(replay_s::numeric, 1) AS replay_s
FROM run
ORDER BY replay_s DESC
LIMIT 3;
```

```text
 run_label | replay_s 
-----------+----------
 D_10000   |     53.3
 D_1000    |     11.0
 B_1000    |     10.9
(3 rows)
```

### 3. A computed column in WHERE

In run `D_1000`, list the requests that waited between 1 and 2 seconds from request to authorization. Show `seq` and the wait in seconds (two decimals), shortest wait first.

**Answer**

```sql
SELECT seq, round((t_authorized - t_request) / 1e6, 2) AS wait_s
FROM erasure_timeline
WHERE run_id = (SELECT run_id FROM run WHERE run_label = 'D_1000')
  AND t_authorized - t_request BETWEEN 1000000 AND 2000000
ORDER BY wait_s;
```

```text
  seq   | wait_s 
--------+--------
 132765 |   1.01
 132726 |   1.02
 132730 |   1.05
 132734 |   1.08
 132738 |   1.12
 132742 |   1.15
 132746 |   1.20
 132750 |   1.23
 132754 |   1.26
 132758 |   1.28
 132762 |   1.32
 132766 |   1.34
(12 rows)
```

## Part B: Joins

### 4. Two-table join

For every run, show its label next to its configuration's name, encryption flag and cleanup mode.

**Answer**

```sql
SELECT r.run_label, c.name AS config, c.encrypt, c.cleanup
FROM run r
JOIN configuration c ON c.configuration_id = r.configuration_id
ORDER BY r.run_id;
```

```text
 run_label | config | encrypt |   cleanup   
-----------+--------+---------+-------------
 A_1000    | A      | f       | background
 B_1000    | B      | t       | background
 C_1000    | C      | f       | prioritized
 D_1000    | D      | t       | prioritized
 D_10000   | D      | t       | prioritized
(5 rows)
```

### 5. Three-table join

For every run, show the label, the configuration name, the first seven characters of the git commit it was built from, and whether that build had uncommitted changes.

**Answer**

```sql
SELECT r.run_label, c.name AS config, left(e.git_commit, 7) AS commit, e.git_dirty
FROM run r
JOIN configuration c USING (configuration_id)
JOIN environment  e USING (environment_id)
ORDER BY r.run_id;
```

```text
 run_label | config | commit  | git_dirty 
-----------+--------+---------+-----------
 A_1000    | A      | 62263d6 | f
 B_1000    | B      | 62263d6 | f
 C_1000    | C      | 62263d6 | f
 D_1000    | D      | 62263d6 | f
 D_10000   | D      | 62263d6 | f
(5 rows)
```

### 6. Outer join: experiments with no runs yet

List every experiment with its number of runs, including experiments that have none.

**Answer**

```sql
SELECT x.experiment_id, count(r.run_id) AS runs
FROM experiment x
LEFT JOIN run r ON r.experiment_id = x.experiment_id
GROUP BY x.experiment_id
ORDER BY x.experiment_id;
```

```text
 experiment_id | runs 
---------------+------
 E1            |    0
 E2            |    0
 E3            |    0
 E4            |    0
 E5            |    0
 E6            |    0
 PILOT         |    5
(7 rows)
```

`count(r.run_id)` counts only matched rows; `count(*)` would give 1 for the experiments with no runs.

## Part C: Aggregates, GROUP BY and HAVING

### 7. Per-run erasure summary

For each run, show the number of erasure requests, how many reached COMPLETED, and the average request-to-clean time in seconds over the completed ones (two decimals).

**Answer**

```sql
SELECT r.run_label,
       count(*)                                          AS requests,
       count(*) FILTER (WHERE t.state = 'COMPLETED')     AS completed,
       round(avg(t.t_clean - t.t_request) FILTER (WHERE t.state = 'COMPLETED') / 1e6, 2) AS avg_total_s
FROM erasure_timeline t
JOIN run r USING (run_id)
GROUP BY r.run_id, r.run_label
ORDER BY r.run_id;
```

```text
 run_label | requests | completed | avg_total_s 
-----------+----------+-----------+-------------
 A_1000    |       50 |         0 |            
 B_1000    |       50 |         0 |            
 C_1000    |       50 |        50 |        2.38
 D_1000    |       50 |        50 |        2.09
 D_10000   |      500 |       500 |       27.19
(5 rows)
```

### 8. GROUP BY with HAVING

Which erasure states occur more than 100 times in a run? Show run label, state and count.

**Answer**

```sql
SELECT r.run_label, t.state, count(*) AS n
FROM erasure_timeline t
JOIN run r USING (run_id)
GROUP BY r.run_label, t.state
HAVING count(*) > 100
ORDER BY r.run_label, t.state;
```

```text
 run_label |   state   |  n  
-----------+-----------+-----
 D_10000   | COMPLETED | 500
(1 row)
```

### 9. Aggregates over the metric table

Over all four runs, for each operation in window `all`, show the smallest and largest p95 latency (µs) and the total number of operations. Keep only operations with more than 50,000 operations in total.

**Answer**

```sql
SELECT op,
       min(value) FILTER (WHERE name = 'p95_us')   AS min_p95_us,
       max(value) FILTER (WHERE name = 'p95_us')   AS max_p95_us,
       sum(value) FILTER (WHERE name = 'count')    AS total_ops
FROM metric
WHERE "window" = 'all' AND op <> '-'
GROUP BY op
HAVING sum(value) FILTER (WHERE name = 'count') > 50000
ORDER BY total_ops DESC;
```

```text
       op        | min_p95_us | max_p95_us | total_ops 
-----------------+------------+------------+-----------
 read_current    |         46 |         91 |    449857
 read_valid_at   |         46 |         91 |    179556
 read_bitemporal |         47 |         91 |    179139
 correct         |        122 |        824 |    101208
 read_known_at   |         48 |         93 |     90240
(5 rows)
```

## Part D: Subqueries and set operations

### 10. Scalar subquery

Which runs took longer to replay than the average run?

**Answer**

```sql
SELECT run_label, round(replay_s::numeric, 1) AS replay_s
FROM run
WHERE replay_s > (SELECT avg(replay_s) FROM run)
ORDER BY replay_s DESC;
```

```text
 run_label | replay_s 
-----------+----------
 D_10000   |     53.3
(1 row)
```

### 11. NOT EXISTS

List the experiments that have no runs, using `NOT EXISTS` (compare with exercise 6).

**Answer**

```sql
SELECT experiment_id, question
FROM experiment x
WHERE NOT EXISTS (SELECT 1 FROM run r WHERE r.experiment_id = x.experiment_id)
ORDER BY experiment_id;
```

```text
 experiment_id |                           question                           
---------------+--------------------------------------------------------------
 E1            | What do the mechanisms cost normal operations?
 E2            | How does erasure latency change with the number of requests?
 E3            | How do deadline, budget and coalescing change cleanup?
 E4            | How does data size matter?
 E5            | What does cleanup do to foreground traffic?
 E6            | What do history and tombstones do to historical queries?
(6 rows)
```

### 12. Correlated subquery

For each run, find the request whose cleanup step (`t_clean - t_tombstoned`) took longest. Show run label, seq and the time in seconds.

**Answer**

```sql
SELECT r.run_label, t.seq, round((t.t_clean - t.t_tombstoned) / 1e6, 2) AS cleanup_s
FROM erasure_timeline t
JOIN run r USING (run_id)
WHERE t.t_clean - t.t_tombstoned = (
        SELECT max(t2.t_clean - t2.t_tombstoned)
        FROM erasure_timeline t2
        WHERE t2.run_id = t.run_id)
ORDER BY r.run_id;
```

```text
 run_label |  seq   | cleanup_s 
-----------+--------+-----------
 C_1000    | 132761 |      2.49
 D_1000    | 132747 |      1.89
 D_10000   | 240814 |     21.99
(3 rows)
```

A and B have no row: none of their requests has a `t_clean`, so the subquery's `max` is NULL and the comparison with NULL is never true.

### 13. Set operations

Which operations were measured during the erasure burst but not after it? Then, which were measured in both?

**Answer**

```sql
SELECT op FROM metric WHERE "window" = 'burst'
EXCEPT
SELECT op FROM metric WHERE "window" = 'after'
ORDER BY op;

SELECT op FROM metric WHERE "window" = 'burst'
INTERSECT
SELECT op FROM metric WHERE "window" = 'after'
ORDER BY op;
```

```text
       op        
-----------------
 advance_clock
 request_erasure
(2 rows)

       op        
-----------------
 correct
 read_bitemporal
 read_current
 read_known_at
 read_valid_at
(5 rows)
```

`EXCEPT` and `INTERSECT` remove duplicates, like `UNION`; `UNION ALL`, `EXCEPT ALL` and `INTERSECT ALL` keep them.

## Part E: CASE, CTEs and window functions

### 14. CASE

Label each run `all completed`, `partly completed` or `none completed` from its `completed` and `requests` columns.

**Answer**

```sql
SELECT run_label, completed, requests,
       CASE WHEN completed = requests THEN 'all completed'
            WHEN completed > 0        THEN 'partly completed'
            ELSE 'none completed'
       END AS outcome
FROM run
ORDER BY run_id;
```

```text
 run_label | completed | requests |    outcome     
-----------+-----------+----------+----------------
 A_1000    |         0 |       50 | none completed
 B_1000    |         0 |       50 | none completed
 C_1000    |        50 |       50 | all completed
 D_1000    |        50 |       50 | all completed
 D_10000   |       500 |      500 | all completed
(5 rows)
```

### 15. CTE with an ordered-set aggregate

Using a CTE that computes the five step durations per request, show for each run the median of each step in milliseconds (one decimal). Use only completed requests. Without a key (configuration C) the tombstone step starts at the block.

**Answer**

```sql
WITH steps AS (
  SELECT run_id,
         t_authorized  - t_request     AS eligibility,
         t_blocked     - t_authorized  AS block,
         t_key_removed - t_blocked     AS key_removal,
         t_tombstoned  - coalesce(t_key_removed, t_blocked) AS tombstone,
         t_clean       - t_tombstoned  AS cleanup
  FROM erasure_timeline
  WHERE state = 'COMPLETED'
)
SELECT r.run_label,
       round((percentile_cont(0.5) WITHIN GROUP (ORDER BY eligibility) / 1e3)::numeric, 1) AS eligibility_ms,
       round((percentile_cont(0.5) WITHIN GROUP (ORDER BY block)       / 1e3)::numeric, 1) AS block_ms,
       round((percentile_cont(0.5) WITHIN GROUP (ORDER BY key_removal) / 1e3)::numeric, 1) AS key_ms,
       round((percentile_cont(0.5) WITHIN GROUP (ORDER BY tombstone)   / 1e3)::numeric, 1) AS tombstone_ms,
       round((percentile_cont(0.5) WITHIN GROUP (ORDER BY cleanup)     / 1e3)::numeric, 1) AS cleanup_ms
FROM steps s
JOIN run r USING (run_id)
GROUP BY r.run_id, r.run_label
ORDER BY r.run_id;
```

```text
 run_label | eligibility_ms | block_ms | key_ms | tombstone_ms | cleanup_ms 
-----------+----------------+----------+--------+--------------+------------
 C_1000    |          670.0 |     10.2 |        |         18.5 |     1682.4
 D_1000    |          628.6 |      8.6 |   14.5 |          9.9 |     1767.1
 D_10000   |        10655.7 |      7.9 |   11.7 |          7.9 |    17939.6
(3 rows)
```

`percentile_cont` interpolates between the two middle values; the catalogue's `metric` table uses nearest rank instead, so the two can differ slightly. Configuration C has no key, so `t_key_removed` is NULL, `key_ms` is NULL (an aggregate ignores NULLs, and a group of only NULLs gives NULL), and the tombstone step is measured from the block with `coalesce`. A and B have no completed request, so they have no row.

### 16. RANK: the three slowest erasures per run

Rank the completed requests of each run by total time (`t_clean - t_request`), slowest first, and keep the top three per run.

**Answer**

```sql
SELECT run_label, seq, total_s, rnk
FROM (
  SELECT r.run_label, t.seq,
         round((t.t_clean - t.t_request) / 1e6, 2) AS total_s,
         rank() OVER (PARTITION BY t.run_id ORDER BY t.t_clean - t.t_request DESC) AS rnk
  FROM erasure_timeline t
  JOIN run r USING (run_id)
  WHERE t.state = 'COMPLETED'
) ranked
WHERE rnk <= 3
ORDER BY run_label, rnk;
```

```text
 run_label |  seq   | total_s | rnk 
-----------+--------+---------+-----
 C_1000    | 132765 |    3.91 |   1
 C_1000    | 132761 |    3.89 |   2
 C_1000    | 132757 |    3.85 |   3
 D_1000    | 132766 |    3.14 |   1
 D_1000    | 132762 |    3.10 |   2
 D_1000    | 132758 |    3.07 |   3
 D_10000   | 241252 |   31.42 |   1
 D_10000   | 241248 |   31.40 |   2
 D_10000   | 241244 |   31.39 |   3
(9 rows)
```

A window function cannot appear in `WHERE` of the same query level, so the ranking is done in a subquery and filtered outside.

### 17. LAG: gaps between consecutive requests

In run `D_1000`, order the requests by request time and show, for the first ten, the gap since the previous request in milliseconds.

**Answer**

```sql
SELECT seq,
       round(t_request / 1e6, 3) AS requested_at_s,
       round((t_request - lag(t_request) OVER (ORDER BY t_request)) / 1e3, 1) AS gap_ms
FROM erasure_timeline
WHERE run_id = (SELECT run_id FROM run WHERE run_label = 'D_1000')
ORDER BY t_request
LIMIT 10;
```

```text
  seq   | requested_at_s | gap_ms 
--------+----------------+--------
 132719 |          5.311 |       
 132723 |          5.319 |    8.2
 132727 |          5.329 |   10.1
 132731 |          5.343 |   13.4
 132735 |          5.356 |   13.3
 132739 |          5.370 |   14.3
 132743 |          5.384 |   14.0
 132747 |          5.404 |   19.9
 132751 |          5.420 |   15.9
 132755 |          5.437 |   16.9
(10 rows)
```

### 18. Running total: how fast did the burst finish?

In run `D_1000`, order completed requests by `t_clean` and show a running count and the running fraction of all 50 requests that were clean by then. Show every fifth row.

**Answer**

```sql
WITH done AS (
  SELECT t_clean,
         count(*) OVER (ORDER BY t_clean ROWS BETWEEN UNBOUNDED PRECEDING AND CURRENT ROW) AS clean_so_far,
         count(*) OVER ()                                                                  AS total
  FROM erasure_timeline
  WHERE run_id = (SELECT run_id FROM run WHERE run_label = 'D_1000') AND t_clean IS NOT NULL
)
SELECT round(t_clean / 1e6, 2) AS clean_at_s, clean_so_far,
       round(clean_so_far::numeric / total, 2) AS fraction
FROM done
WHERE clean_so_far % 5 = 0
ORDER BY t_clean;
```

```text
 clean_at_s | clean_so_far | fraction 
------------+--------------+----------
       6.72 |            5 |     0.10
       7.80 |           10 |     0.20
       8.05 |           15 |     0.30
       8.29 |           20 |     0.40
       8.53 |           25 |     0.50
       8.77 |           30 |     0.60
       9.00 |           35 |     0.70
       9.94 |           40 |     0.80
      10.45 |           45 |     0.90
      10.69 |           50 |     1.00
(10 rows)
```

## Part F: Views, DDL, DML and transactions

### 19. A view, plus DDL with constraints

(a) Create a view `run_overview` with each run's label, configuration name, short commit, completion fraction and write amplification (from `metric`), and query it.
(b) Create a table `run_note` for free-text notes on runs: an identity primary key, a foreign key to `run` that deletes notes with their run, a non-empty note, and a CHECK that `severity` is one of `info`, `warning`, `error`. Insert one valid note, then try an invalid severity.

Everything runs in one transaction that is rolled back, so the catalogue keeps only its six tables. A `SAVEPOINT` lets the transaction continue after the deliberate error.

**Answer**

```sql
BEGIN;

CREATE VIEW run_overview AS
SELECT r.run_label,
       c.name                    AS config,
       left(e.git_commit, 7)     AS commit,
       round(r.completed::numeric / r.requests, 3) AS completion,
       round(m.value::numeric, 2) AS write_amplification
FROM run r
JOIN configuration c USING (configuration_id)
JOIN environment  e USING (environment_id)
LEFT JOIN metric  m ON m.run_id = r.run_id AND m."window" = 'all' AND m.op = '-' AND m.name = 'write_amplification';

SELECT * FROM run_overview ORDER BY run_label;

CREATE TABLE run_note (
  note_id  integer GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
  run_id   integer NOT NULL REFERENCES run (run_id) ON DELETE CASCADE,
  severity text    NOT NULL CHECK (severity IN ('info', 'warning', 'error')),
  note     text    NOT NULL CHECK (length(trim(note)) > 0)
);

INSERT INTO run_note (run_id, severity, note)
SELECT run_id, 'warning', 'background cleanup: 0 of 50 erasures completed within 600 s'
FROM run WHERE run_label = 'A_1000';

SAVEPOINT before_bad_insert;
INSERT INTO run_note (run_id, severity, note)
SELECT run_id, 'urgent', 'not an allowed severity' FROM run WHERE run_label = 'D_1000';
ROLLBACK TO SAVEPOINT before_bad_insert;

SELECT n.note_id, r.run_label, n.severity, n.note
FROM run_note n JOIN run r USING (run_id);

ROLLBACK;
```

```text
BEGIN
CREATE VIEW
 run_label | config | commit  | completion | write_amplification 
-----------+--------+---------+------------+---------------------
 A_1000    | A      | 62263d6 |      0.000 |               10.81
 B_1000    | B      | 62263d6 |      0.000 |               10.79
 C_1000    | C      | 62263d6 |      1.000 |               41.02
 D_1000    | D      | 62263d6 |      1.000 |               44.67
 D_10000   | D      | 62263d6 |      1.000 |              120.58
(5 rows)

CREATE TABLE
INSERT 0 1
SAVEPOINT
ERROR:  new row for relation "run_note" violates check constraint "run_note_severity_check"
DETAIL:  Failing row contains (2, 4, urgent, not an allowed severity).
ROLLBACK
 note_id | run_label | severity |                            note                             
---------+-----------+----------+-------------------------------------------------------------
       1 | A_1000    | warning  | background cleanup: 0 of 50 erasures completed within 600 s
(1 row)

ROLLBACK
```

### 20. DML in a transaction: UPDATE, DELETE with cascade, savepoint, rollback

In one transaction: mark the two runs whose names end in `_1000` and that completed no erasure as not valid with an UPDATE; set a savepoint; delete the run `B_1000` and count how many timeline and metric rows went with it (ON DELETE CASCADE); roll back to the savepoint and count again; finally roll back everything and check that nothing changed.

**Answer**

```sql
BEGIN;

UPDATE run SET valid = false WHERE run_label LIKE '%\_1000' AND completed = 0 RETURNING run_label, valid;

SAVEPOINT s1;
DELETE FROM run WHERE run_label = 'B_1000' RETURNING run_id;
SELECT (SELECT count(*) FROM run) AS runs,
       (SELECT count(*) FROM erasure_timeline) AS timeline_rows,
       (SELECT count(*) FROM metric) AS metric_rows;

ROLLBACK TO SAVEPOINT s1;
SELECT (SELECT count(*) FROM run) AS runs,
       (SELECT count(*) FROM erasure_timeline) AS timeline_rows,
       (SELECT count(*) FROM metric) AS metric_rows;

ROLLBACK;

SELECT run_label, valid FROM run ORDER BY run_id;
```

```text
BEGIN
 run_label | valid 
-----------+-------
 A_1000    | f
 B_1000    | f
(2 rows)

UPDATE 2
SAVEPOINT
 run_id 
--------
      2
(1 row)

DELETE 1
 runs | timeline_rows | metric_rows 
------+---------------+-------------
    4 |           650 |         402
(1 row)

ROLLBACK
 runs | timeline_rows | metric_rows 
------+---------------+-------------
    5 |           700 |         496
(1 row)

ROLLBACK
 run_label | valid 
-----------+-------
 A_1000    | t
 B_1000    | t
 C_1000    | t
 D_1000    | t
 D_10000   | t
(5 rows)
```

`LIKE '%\_1000'` escapes the underscore, which otherwise matches any single character. After `ROLLBACK TO SAVEPOINT` the delete is undone but the update is still pending; the final `ROLLBACK` undoes the update too.

