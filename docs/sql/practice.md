# SQL practice set (ForgetLSM results catalogue)

Twenty exercises on the six-table catalogue (`analysis/schema.sql`), easiest first: SELECT and WHERE, joins, aggregates, GROUP BY and HAVING, subqueries, set operations, window functions, views, DDL, DML, transactions. The data is the four real pilot runs fl_bench wrote (`results/pilot/D_1000`, `D_10000`, `D_1000_before`, `D_10000_before`), loaded into schema `pilot` of database `forgetlsm`.

Every answer was run against that database by `scripts/sql_run.py practice`. The text block under each answer is psql's real output, pasted by the script, not typed by hand. Exercises that change data run inside `BEGIN ... ROLLBACK`, so the catalogue stays as loaded and the file can be regenerated.

Set up and rerun:

```
psql -d forgetlsm -c 'DROP SCHEMA IF EXISTS pilot CASCADE'     # fresh schema: run_id 1-4 as below
python3 analysis/load_catalogue.py --schema pilot --init --experiment PILOT \
    results/pilot/D_1000 results/pilot/D_10000 results/pilot/D_1000_before results/pilot/D_10000_before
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
   run_label    | requests | completed 
----------------+----------+-----------
 D_10000_before |      500 |         1
(1 row)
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
   run_label    | replay_s 
----------------+----------
 D_10000_before |     48.4
 D_10000        |     45.7
 D_1000         |     13.0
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
 132745 |   1.02
 132763 |   1.05
 132758 |   1.07
 132762 |   1.10
 132749 |   1.10
 132753 |   1.14
 132766 |   1.15
 132757 |   1.17
 132761 |   1.20
 132765 |   1.22
(10 rows)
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
   run_label    | config | encrypt |   cleanup   
----------------+--------+---------+-------------
 D_1000         | D      | t       | prioritized
 D_10000        | D      | t       | prioritized
 D_1000_before  | D      | t       | prioritized
 D_10000_before | D      | t       | prioritized
(4 rows)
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
   run_label    | config | commit  | git_dirty 
----------------+--------+---------+-----------
 D_1000         | D      | 69315ab | t
 D_10000        | D      | 69315ab | t
 D_1000_before  | D      | f13f9c6 | t
 D_10000_before | D      | f13f9c6 | t
(4 rows)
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
 PILOT         |    4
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
   run_label    | requests | completed | avg_total_s 
----------------+----------+-----------+-------------
 D_1000         |       50 |        50 |        2.15
 D_10000        |      500 |       500 |       19.87
 D_1000_before  |       50 |        50 |        2.15
 D_10000_before |      500 |         1 |        0.52
(4 rows)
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
   run_label    |      state      |  n  
----------------+-----------------+-----
 D_10000        | COMPLETED       | 500
 D_10000_before | CLEANUP_PENDING | 499
(2 rows)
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
 read_current    |         98 |        118 |    359852
 read_valid_at   |         98 |        118 |    143688
 read_bitemporal |         99 |        120 |    143436
 correct         |        243 |       1618 |     80934
 read_known_at   |        102 |        122 |     72090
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
   run_label    | replay_s 
----------------+----------
 D_10000_before |     48.4
 D_10000        |     45.7
(2 rows)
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
   run_label    |  seq   | cleanup_s 
----------------+--------+-----------
 D_1000         | 132765 |      3.17
 D_10000        | 240797 |     17.00
 D_1000_before  | 132739 |      2.66
 D_10000_before | 240757 |      0.48
(4 rows)
```

The run where only one request completed still has a row: the maximum is taken over the requests that have a `t_clean`; the others are NULL and `max` ignores them.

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
   run_label    | completed | requests |     outcome      
----------------+-----------+----------+------------------
 D_1000         |        50 |       50 | all completed
 D_10000        |       500 |      500 | all completed
 D_1000_before  |        50 |       50 | all completed
 D_10000_before |         1 |      500 | partly completed
(4 rows)
```

### 15. CTE with an ordered-set aggregate

Using a CTE that computes the five step durations per request, show for each run the median of each step in milliseconds (one decimal). Use only completed requests.

**Answer**

```sql
WITH steps AS (
  SELECT run_id,
         t_authorized  - t_request     AS eligibility,
         t_blocked     - t_authorized  AS block,
         t_key_removed - t_blocked     AS key_removal,
         t_tombstoned  - t_key_removed AS tombstone,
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
   run_label    | eligibility_ms | block_ms | key_ms | tombstone_ms | cleanup_ms 
----------------+----------------+----------+--------+--------------+------------
 D_1000         |          562.3 |      7.7 |    9.9 |          6.8 |     1814.4
 D_10000        |         6968.8 |      5.5 |    8.1 |          5.4 |    13204.5
 D_1000_before  |          566.8 |      8.3 |   12.7 |          8.6 |     1611.4
 D_10000_before |            7.9 |      9.1 |   10.9 |          8.3 |      483.8
(4 rows)
```

`percentile_cont` interpolates between the two middle values; the catalogue's `metric` table uses nearest rank instead, so the two can differ slightly. `D_10000_before` has only one completed request, so its "medians" are that one request's durations.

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
   run_label    |  seq   | total_s | rnk 
----------------+--------+---------+-----
 D_1000         | 132765 |    4.43 |   1
 D_1000         | 132761 |    3.37 |   2
 D_1000         | 132757 |    3.36 |   3
 D_10000        | 241252 |   23.18 |   1
 D_10000        | 241248 |   23.17 |   2
 D_10000        | 241244 |   23.16 |   3
 D_10000_before | 240757 |    0.52 |   1
 D_1000_before  | 132766 |    3.09 |   1
 D_1000_before  | 132762 |    3.08 |   2
 D_1000_before  | 132758 |    3.06 |   3
(10 rows)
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
 132719 |          4.992 |       
 132718 |          5.003 |   11.1
 132723 |          5.004 |    1.5
 132722 |          5.009 |    4.7
 132727 |          5.012 |    3.3
 132726 |          5.024 |   12.1
 132717 |          5.026 |    2.1
 132731 |          5.031 |    4.7
 132730 |          5.040 |    9.3
 132721 |          5.044 |    3.3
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
       6.46 |            5 |     0.10
       7.26 |           10 |     0.20
       7.57 |           15 |     0.30
       7.82 |           20 |     0.40
       8.10 |           25 |     0.50
       8.36 |           30 |     0.60
       8.56 |           35 |     0.70
      11.14 |           40 |     0.80
      11.63 |           45 |     0.90
      11.80 |           50 |     1.00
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
SELECT run_id, 'warning', 'before the ADR-23 fix: 1 of 500 erasures completed'
FROM run WHERE run_label = 'D_10000_before';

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
   run_label    | config | commit  | completion | write_amplification 
----------------+--------+---------+------------+---------------------
 D_1000         | D      | 69315ab |      1.000 |               44.31
 D_10000        | D      | 69315ab |      1.000 |               87.59
 D_10000_before | D      | f13f9c6 |      0.002 |               34.98
 D_1000_before  | D      | f13f9c6 |      1.000 |               37.56
(4 rows)

CREATE TABLE
INSERT 0 1
SAVEPOINT
ERROR:  new row for relation "run_note" violates check constraint "run_note_severity_check"
DETAIL:  Failing row contains (2, 1, urgent, not an allowed severity).
ROLLBACK
 note_id |   run_label    | severity |                        note                        
---------+----------------+----------+----------------------------------------------------
       1 | D_10000_before | warning  | before the ADR-23 fix: 1 of 500 erasures completed
(1 row)

ROLLBACK
```

### 20. DML in a transaction: UPDATE, DELETE with cascade, savepoint, rollback

In one transaction: mark the two `_before` runs as not valid with an UPDATE; set a savepoint; delete the run `D_10000_before` and count how many timeline and metric rows went with it (ON DELETE CASCADE); roll back to the savepoint and count again; finally roll back everything and check that nothing changed.

**Answer**

```sql
BEGIN;

UPDATE run SET valid = false WHERE run_label LIKE '%\_before' RETURNING run_label, valid;

SAVEPOINT s1;
DELETE FROM run WHERE run_label = 'D_10000_before' RETURNING run_id;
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
   run_label    | valid 
----------------+-------
 D_1000_before  | f
 D_10000_before | f
(2 rows)

UPDATE 2
SAVEPOINT
 run_id 
--------
      4
(1 row)

DELETE 1
 runs | timeline_rows | metric_rows 
------+---------------+-------------
    3 |           600 |         328
(1 row)

ROLLBACK
 runs | timeline_rows | metric_rows 
------+---------------+-------------
    4 |          1100 |         423
(1 row)

ROLLBACK
   run_label    | valid 
----------------+-------
 D_1000         | t
 D_10000        | t
 D_1000_before  | t
 D_10000_before | t
(4 rows)
```

`LIKE '%\_before'` escapes the underscore, which otherwise matches any single character. After `ROLLBACK TO SAVEPOINT` the delete is undone but the update is still pending; the final `ROLLBACK` undoes the update too.

