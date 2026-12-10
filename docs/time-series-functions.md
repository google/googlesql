

<!-- mdlint off(WHITESPACE_LINE_LENGTH) -->

# Time series functions

GoogleSQL supports the following time series functions.

## Function list

<table>
  <thead>
    <tr>
      <th>Name</th>
      <th>Summary</th>
    </tr>
  </thead>
  <tbody>

<tr>
  <td><a href="https://github.com/google/googlesql/blob/master/docs/time-series-functions.md#date_bucket"><code>DATE_BUCKET</code></a>
</td>
  <td>
    Gets the lower bound of the date bucket that contains a date.
  </td>
</tr>

<tr>
  <td><a href="https://github.com/google/googlesql/blob/master/docs/time-series-functions.md#datetime_bucket"><code>DATETIME_BUCKET</code></a>
</td>
  <td>
    Gets the lower bound of the datetime bucket that contains a datetime.
  </td>
</tr>

<tr>
  <td><a href="https://github.com/google/googlesql/blob/master/docs/time-series-functions.md#hop"><code>HOP</code></a>
</td>
  <td>
    Assigns each row of a table to one or more fixed-size time windows, which
    can overlap.
    
  </td>
</tr>

<tr>
  <td><a href="https://github.com/google/googlesql/blob/master/docs/time-series-functions.md#timestamp_bucket"><code>TIMESTAMP_BUCKET</code></a>
</td>
  <td>
    Gets the lower bound of the timestamp bucket that contains a timestamp.
  </td>
</tr>

<tr>
  <td><a href="https://github.com/google/googlesql/blob/master/docs/time-series-functions.md#tumble"><code>TUMBLE</code></a>
</td>
  <td>
    Assigns each row of a table to a fixed-size, non-overlapping time window.
    
  </td>
</tr>

  </tbody>
</table>

## `DATE_BUCKET`

```googlesql
DATE_BUCKET(date_in_bucket, bucket_width)
```

```googlesql
DATE_BUCKET(date_in_bucket, bucket_width, bucket_origin_date)
```

**Description**

Gets the lower bound of the date bucket that contains a date.

**Definitions**

+   `date_in_bucket`: A `DATE` value that you can use to look up a date bucket.
+   `bucket_width`: An `INTERVAL` value that represents the width of
    a date bucket. A [single interval][interval-single] with
    [date parts][interval-parts] is supported.
+   `bucket_origin_date`: A `DATE` value that represents a point in time. All
    buckets expand left and right from this point. If this argument isn't set,
    `1950-01-01` is used by default.

**Return type**

`DATE`

**Examples**

In the following example, the origin is omitted and the default origin,
`1950-01-01` is used. All buckets expand in both directions from the origin,
and the size of each bucket is two days. The lower bound of the bucket in
which `my_date` belongs is returned.

```googlesql
WITH some_dates AS (
  SELECT DATE '1949-12-29' AS my_date UNION ALL
  SELECT DATE '1949-12-30' UNION ALL
  SELECT DATE '1949-12-31' UNION ALL
  SELECT DATE '1950-01-01' UNION ALL
  SELECT DATE '1950-01-02' UNION ALL
  SELECT DATE '1950-01-03'
)
SELECT DATE_BUCKET(my_date, INTERVAL 2 DAY) AS bucket_lower_bound
FROM some_dates;

/*--------------------+
 | bucket_lower_bound |
 +--------------------+
 | 1949-12-28         |
 | 1949-12-30         |
 | 1949-12-30         |
 | 1950-01-01         |
 | 1950-01-01         |
 | 1950-01-03         |
 +--------------------*/

-- Some date buckets that originate from 1950-01-01:
-- + Bucket: ...
-- + Bucket: [1949-12-28, 1949-12-30)
-- + Bucket: [1949-12-30, 1950-01-01)
-- + Origin: [1950-01-01]
-- + Bucket: [1950-01-01, 1950-01-03)
-- + Bucket: [1950-01-03, 1950-01-05)
-- + Bucket: ...
```

In the following example, the origin has been changed to `2000-12-24`,
and all buckets expand in both directions from this point. The size of each
bucket is seven days. The lower bound of the bucket in which `my_date` belongs
is returned:

```googlesql
WITH some_dates AS (
  SELECT DATE '2000-12-20' AS my_date UNION ALL
  SELECT DATE '2000-12-21' UNION ALL
  SELECT DATE '2000-12-22' UNION ALL
  SELECT DATE '2000-12-23' UNION ALL
  SELECT DATE '2000-12-24' UNION ALL
  SELECT DATE '2000-12-25'
)
SELECT DATE_BUCKET(
  my_date,
  INTERVAL 7 DAY,
  DATE '2000-12-24') AS bucket_lower_bound
FROM some_dates;

/*--------------------+
 | bucket_lower_bound |
 +--------------------+
 | 2000-12-17         |
 | 2000-12-17         |
 | 2000-12-17         |
 | 2000-12-17         |
 | 2000-12-24         |
 | 2000-12-24         |
 +--------------------*/

-- Some date buckets that originate from 2000-12-24:
-- + Bucket: ...
-- + Bucket: [2000-12-10, 2000-12-17)
-- + Bucket: [2000-12-17, 2000-12-24)
-- + Origin: [2000-12-24]
-- + Bucket: [2000-12-24, 2000-12-31)
-- + Bucket: [2000-12-31, 2000-01-07)
-- + Bucket: ...
```

[interval-single]: https://github.com/google/googlesql/blob/master/docs/data-types.md#single_datetime_part_interval

[interval-range]: https://github.com/google/googlesql/blob/master/docs/data-types.md#range_datetime_part_interval

[interval-parts]: https://github.com/google/googlesql/blob/master/docs/data-types.md#interval_datetime_parts

## `DATETIME_BUCKET`

```googlesql
DATETIME_BUCKET(datetime_in_bucket, bucket_width)
```

```googlesql
DATETIME_BUCKET(datetime_in_bucket, bucket_width, bucket_origin_datetime)
```

**Description**

Gets the lower bound of the datetime bucket that contains a datetime.

**Definitions**

+   `datetime_in_bucket`: A `DATETIME` value that you can use to look up a
    datetime bucket.
+   `bucket_width`: An `INTERVAL` value that represents the width of
    a datetime bucket. A [single interval][interval-single] with
    [date and time parts][interval-parts] is supported.
+   `bucket_origin_datetime`: A `DATETIME` value that represents a point in
    time. All buckets expand left and right from this point. If this argument
    isn't set, `1950-01-01 00:00:00` is used by default.

**Return type**

`DATETIME`

**Examples**

In the following example, the origin is omitted and the default origin,
`1950-01-01 00:00:00` is used. All buckets expand in both directions from the
origin, and the size of each bucket is 12 hours. The lower bound of the bucket
in which `my_datetime` belongs is returned:

```googlesql
WITH some_datetimes AS (
  SELECT DATETIME '1949-12-30 13:00:00' AS my_datetime UNION ALL
  SELECT DATETIME '1949-12-31 00:00:00' UNION ALL
  SELECT DATETIME '1949-12-31 13:00:00' UNION ALL
  SELECT DATETIME '1950-01-01 00:00:00' UNION ALL
  SELECT DATETIME '1950-01-01 13:00:00' UNION ALL
  SELECT DATETIME '1950-01-02 00:00:00'
)
SELECT DATETIME_BUCKET(my_datetime, INTERVAL 12 HOUR) AS bucket_lower_bound
FROM some_datetimes;

/*---------------------+
 | bucket_lower_bound  |
 +---------------------+
 | 1949-12-30 12:00:00 |
 | 1949-12-31 00:00:00 |
 | 1949-12-31 12:00:00 |
 | 1950-01-01 00:00:00 |
 | 1950-01-01 12:00:00 |
 | 1950-01-02 00:00:00 |
 +---------------------*/

-- Some datetime buckets that originate from 1950-01-01 00:00:00:
-- + Bucket: ...
-- + Bucket: [1949-12-30 00:00:00, 1949-12-30 12:00:00)
-- + Bucket: [1949-12-30 12:00:00, 1950-01-01 00:00:00)
-- + Origin: [1950-01-01 00:00:00]
-- + Bucket: [1950-01-01 00:00:00, 1950-01-01 12:00:00)
-- + Bucket: [1950-01-01 12:00:00, 1950-02-00 00:00:00)
-- + Bucket: ...
```

In the following example, the origin has been changed to `2000-12-24 12:00:00`,
and all buckets expand in both directions from this point. The size of each
bucket is seven days. The lower bound of the bucket in which `my_datetime`
belongs is returned:

```googlesql
WITH some_datetimes AS (
  SELECT DATETIME '2000-12-20 00:00:00' AS my_datetime UNION ALL
  SELECT DATETIME '2000-12-21 00:00:00' UNION ALL
  SELECT DATETIME '2000-12-22 00:00:00' UNION ALL
  SELECT DATETIME '2000-12-23 00:00:00' UNION ALL
  SELECT DATETIME '2000-12-24 00:00:00' UNION ALL
  SELECT DATETIME '2000-12-25 00:00:00'
)
SELECT DATETIME_BUCKET(
  my_datetime,
  INTERVAL 7 DAY,
  DATETIME '2000-12-22 12:00:00') AS bucket_lower_bound
FROM some_datetimes;

/*--------------------+
 | bucket_lower_bound |
 +--------------------+
 | 2000-12-15 12:00:00 |
 | 2000-12-15 12:00:00 |
 | 2000-12-15 12:00:00 |
 | 2000-12-22 12:00:00 |
 | 2000-12-22 12:00:00 |
 | 2000-12-22 12:00:00 |
 +--------------------*/

-- Some datetime buckets that originate from 2000-12-22 12:00:00:
-- + Bucket: ...
-- + Bucket: [2000-12-08 12:00:00, 2000-12-15 12:00:00)
-- + Bucket: [2000-12-15 12:00:00, 2000-12-22 12:00:00)
-- + Origin: [2000-12-22 12:00:00]
-- + Bucket: [2000-12-22 12:00:00, 2000-12-29 12:00:00)
-- + Bucket: [2000-12-29 12:00:00, 2000-01-05 12:00:00)
-- + Bucket: ...
```

[interval-single]: https://github.com/google/googlesql/blob/master/docs/data-types.md#single_datetime_part_interval

[interval-parts]: https://github.com/google/googlesql/blob/master/docs/data-types.md#interval_datetime_parts

## `HOP`

```googlesql
HOP(
  input_table,
  timestamp_column,
  window_size,
  step_size
  [, origin => origin_timestamp ]
)
```

**Description**

Assigns each row of a table to one or more fixed-size time windows that can
overlap, known as *hop windows*, based on a timestamp in the row. `HOP` returns
the columns of the input table, followed by two `TIMESTAMP` columns,
`WINDOW_START` and `WINDOW_END`, that contain the boundaries of a window for
each row. Because a row can be in more than one window, `HOP` returns one
output row for each window that contains the row.

**Definitions**

+   `input_table`: The table to divide into windows. Pass a table name preceded
    by the `TABLE` keyword, such as `TABLE Bids`, or a subquery enclosed in
    parentheses. If you
    call `HOP` with the
    [`CALL` pipe
    operator][hop-call-pipe-operator],
    omit this argument. `HOP` uses the pipe input table as its input
    table.
+   `timestamp_column`: A `STRING` literal that contains the path to the
    timestamp for each row, such as `'bid_time'` or `'details.bid_time'`. The
    timestamp must have the `TIMESTAMP` or
    `google.protobuf.Timestamp` type. For more information, see
    [Timestamp column
    paths][hop-timestamp-paths].
+   `window_size`: An `INTERVAL` value that represents how long each window
    lasts. The interval must be greater than or equal to `step_size` and can't
    contain `MONTH` or `YEAR` parts.
+   `step_size`: An `INTERVAL` value that represents how often a new window
    starts. The interval must be greater than zero and can't contain `MONTH` or
    `YEAR` parts or combine a `DAY` part with smaller parts.
+   `origin_timestamp`: A `TIMESTAMP` value for the optional `origin` named
    argument. Window boundaries are aligned to this point in time and extend
    in both directions from it. If you omit `origin`, the default is
    `1970-01-01 00:00:00 UTC`.

**Details**

`HOP` assigns rows to windows in two steps:

1.  **Define the windows.** A window starts at `origin_timestamp`, and another
    window starts every `step_size` before and after it. Each window lasts
    `window_size` and includes its start time but not its end time.
1.  **Assign each row to windows.** For each input row, `HOP` finds every
    window that contains the row's timestamp. `HOP` returns one output row for
    each of these windows, with `WINDOW_START` and `WINDOW_END` set to the
    start and end of that window.

For example, if `window_size` is 10 minutes and `step_size` is five minutes, a
new 10-minute window starts every five minutes: one window from 08:00 to
08:10, one from 08:05 to 08:15, one from 08:10 to 08:20, and so on. A row with
the timestamp 08:07 is in the first two windows, so `HOP` returns two output
rows for it.

If `window_size` is a multiple of `step_size`, each row is in exactly
`window_size / step_size` windows. Otherwise, the number of windows can differ
by one from row to row. If `window_size` is equal to `step_size`, the windows
don't overlap and each row is in exactly one window, which is the
same as [`TUMBLE`][hop-tumble] with the same `window_size` and
`origin`.

The default origin, `1970-01-01 00:00:00 UTC`, is midnight UTC on a Thursday.
As a result, by default, if `step_size` is a whole number of days, windows start
at midnight UTC, and if `step_size` is seven days, windows start on Thursdays.
To align windows differently, set `origin` to a time when you want a window to
start, such as midnight on a Monday in your time zone. Because a `DAY` part
represents exactly 24 hours, windows that are aligned to local midnight don't
stay aligned after a daylight saving time change.

`HOP` is a [passthrough table-valued
function][hop-passthrough-tvfs], so the columns, pseudocolumns, and table
aliases of the input table remain available after the call. Before it adds the
`WINDOW_START` and `WINDOW_END` columns, `HOP` removes the existing
columns, pseudocolumns, and table aliases named
`window_start` and `window_end` (case-insensitive) from the input table. As a
result, these names always refer to the columns that `HOP`
adds. For more information, see [Columns that a
passthrough table-valued function removes][hop-removed-columns].

If the input table is a [value table][hop-value-tables], the output is a
regular table instead of a value table, because `HOP` adds
columns. For more information, see [Passthrough
table-valued functions and value
tables][hop-passthrough-value-tables].

**Rules and errors**

Pass all arguments except `origin` by position. You can pass `origin` only by
name. `window_size`, `step_size`, and `origin_timestamp` can be any expressions
of the required types, but they currently can't reference columns of an outer
query.

The following rules apply:

+   If the timestamp for a row is `NULL`, `HOP` returns one output row for the
    input row, with `NULL` values for `WINDOW_START` and `WINDOW_END`.
+   `HOP` doesn't guarantee the order of output rows.

`HOP` produces an error if any of the following are true, even if your query
doesn't use `WINDOW_START` or `WINDOW_END`:

+   `timestamp_column` isn't a string literal, is `NULL` or empty, or doesn't
    follow the [timestamp column path rules][hop-timestamp-paths].
+   `window_size` or `step_size` is `NULL`, zero, or negative, or contains a
    `MONTH` or `YEAR` part.
+   `step_size` combines a `DAY` part with smaller parts.
+   `step_size` is greater than `window_size`.
+   `origin_timestamp` is `NULL`, or you pass it by position.
+   The input table is a value table whose row type isn't a
    `STRUCT` or a protocol
    buffer.

`HOP` also produces an error if a window boundary is outside the range of
`TIMESTAMP` values. This can happen for timestamps near the minimum or maximum
`TIMESTAMP` value. Depending on the query engine, `HOP` might also produce an
error if a row is in too many windows, for example, if `window_size` is much
larger than `step_size`.

<a id="hop_timestamp_column_paths"></a>

**Timestamp column paths**

The `timestamp_column` argument contains a path to the timestamp for each row.
The path consists of one or more names separated by dots (`.`):

+   The first name is the name of a column in the input
    table, or, if the input table is a value table, the
    name of a field in the row type. The column can't be a
    passthrough column, which is a column that you can access only through a
    table alias, such
    as a column that you remove with the `DROP` pipe operator.
+   Each additional name is the name of a field in the preceding
    `STRUCT` or protocol buffer value.

For example, the path `'details.bid_time'` refers to the `bid_time` field of
the `details` column.

The following rules apply to the path:

+   Column names and `STRUCT` field names are
    case-insensitive. Protocol buffer field names are
    case-sensitive.
+   Each name must match exactly one column or field. For example, if the input
    table has two columns with the first name in the path, `HOP`
    produces an error.
+   To use a name that contains characters other than ASCII letters, digits,
    and underscores, enclose the name in backticks, such as
    `` 'details.`bid time`' ``. If the first name starts with a digit, enclose
    it in backticks too. Reserved keywords don't need backticks.
+   The path can't contain array element access, such as `'prices[0]'`, or
    whitespace outside backticks. The path also can't
    refer to repeated fields, map fields, or protocol buffer
    extensions.
+   The value at the end of the path must have the `TIMESTAMP`
    type or the `google.protobuf.Timestamp`
    type. `DATE` and `DATETIME` values aren't
    supported. A protocol buffer
    field with an annotation that represents a timestamp, such as
    `[(googlesql.format) = TIMESTAMP_MICROS]`, is treated as a `TIMESTAMP`
    value.

`HOP` converts `google.protobuf.Timestamp` values to `TIMESTAMP` values
in the same way as the [`FROM_PROTO`][hop-from-proto] function.

If any value along the path is `NULL`, or if a protocol buffer field along the
path isn't set, the timestamp for the row is `NULL`, even if the field has a
default value.

**Return type**

`TABLE`

**Examples**

The following example assigns each bid to the 10-minute windows that contain
the time of the bid. A window starts every five minutes, so each bid appears in
two windows:

```googlesql
WITH Bids AS (
  SELECT TIMESTAMP '2025-01-01 08:07:00' AS bid_time, 'B' AS item, 2 AS price UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:11:00', 'D', 3 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:17:00', 'F', 6
)
SELECT item, window_start, window_end
FROM HOP(TABLE Bids, 'bid_time', INTERVAL 10 MINUTE, INTERVAL 5 MINUTE)
ORDER BY bid_time, window_start;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*------+---------------------------------------------+---------------------------------------------+
 | item | window_start                                | window_end                                  |
 +------+---------------------------------------------+---------------------------------------------+
 | B    | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:10:00.000 America/Los_Angeles |
 | B    | 2025-01-01 08:05:00.000 America/Los_Angeles | 2025-01-01 08:15:00.000 America/Los_Angeles |
 | D    | 2025-01-01 08:05:00.000 America/Los_Angeles | 2025-01-01 08:15:00.000 America/Los_Angeles |
 | D    | 2025-01-01 08:10:00.000 America/Los_Angeles | 2025-01-01 08:20:00.000 America/Los_Angeles |
 | F    | 2025-01-01 08:10:00.000 America/Los_Angeles | 2025-01-01 08:20:00.000 America/Los_Angeles |
 | F    | 2025-01-01 08:15:00.000 America/Los_Angeles | 2025-01-01 08:25:00.000 America/Los_Angeles |
 +------+---------------------------------------------+---------------------------------------------*/
```

The following example computes moving totals: the total price and number of
bids in 10-minute windows that start every five minutes. Because the windows
overlap, each bid counts toward two windows:

```googlesql
WITH Bids AS (
  SELECT TIMESTAMP '2025-01-01 08:05:00' AS bid_time, 'A' AS item, 4 AS price UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:07:00', 'B', 2 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:09:00', 'C', 5 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:11:00', 'D', 3 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:13:00', 'E', 1 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:17:00', 'F', 6 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:35:00', 'G', 7
)
SELECT window_start, window_end, SUM(price) AS total_price, COUNT(*) AS num_bids
FROM HOP(TABLE Bids, 'bid_time', INTERVAL 10 MINUTE, INTERVAL 5 MINUTE)
GROUP BY window_start, window_end
ORDER BY window_start;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*---------------------------------------------+---------------------------------------------+-------------+----------+
 | window_start                                | window_end                                  | total_price | num_bids |
 +---------------------------------------------+---------------------------------------------+-------------+----------+
 | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:10:00.000 America/Los_Angeles | 11          | 3        |
 | 2025-01-01 08:05:00.000 America/Los_Angeles | 2025-01-01 08:15:00.000 America/Los_Angeles | 15          | 5        |
 | 2025-01-01 08:10:00.000 America/Los_Angeles | 2025-01-01 08:20:00.000 America/Los_Angeles | 10          | 3        |
 | 2025-01-01 08:15:00.000 America/Los_Angeles | 2025-01-01 08:25:00.000 America/Los_Angeles | 6           | 1        |
 | 2025-01-01 08:30:00.000 America/Los_Angeles | 2025-01-01 08:40:00.000 America/Los_Angeles | 7           | 1        |
 | 2025-01-01 08:35:00.000 America/Los_Angeles | 2025-01-01 08:45:00.000 America/Los_Angeles | 7           | 1        |
 +---------------------------------------------+---------------------------------------------+-------------+----------*/
```

In the following example, the window size of 10 minutes isn't a multiple of
the step size of four minutes, so the number of windows for each bid depends on
its timestamp. Bid `C` is in three windows, and bid `D` is in two windows:

```googlesql
WITH Bids AS (
  SELECT TIMESTAMP '2025-01-01 08:09:00' AS bid_time, 'C' AS item UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:11:00', 'D'
)
SELECT item, window_start, window_end
FROM HOP(TABLE Bids, 'bid_time', INTERVAL 10 MINUTE, INTERVAL 4 MINUTE)
ORDER BY bid_time, window_start;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*------+---------------------------------------------+---------------------------------------------+
 | item | window_start                                | window_end                                  |
 +------+---------------------------------------------+---------------------------------------------+
 | C    | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:10:00.000 America/Los_Angeles |
 | C    | 2025-01-01 08:04:00.000 America/Los_Angeles | 2025-01-01 08:14:00.000 America/Los_Angeles |
 | C    | 2025-01-01 08:08:00.000 America/Los_Angeles | 2025-01-01 08:18:00.000 America/Los_Angeles |
 | D    | 2025-01-01 08:04:00.000 America/Los_Angeles | 2025-01-01 08:14:00.000 America/Los_Angeles |
 | D    | 2025-01-01 08:08:00.000 America/Los_Angeles | 2025-01-01 08:18:00.000 America/Los_Angeles |
 +------+---------------------------------------------+---------------------------------------------*/
```

The following example calls `HOP` with the `CALL` pipe operator, and uses
`origin` to start windows one minute after each multiple of five minutes:

```googlesql
WITH Bids AS (
  SELECT TIMESTAMP '2025-01-01 08:07:00' AS bid_time, 'B' AS item, 2 AS price UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:11:00', 'D', 3 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:17:00', 'F', 6
)
FROM Bids
|> CALL HOP(
     'bid_time',
     INTERVAL 10 MINUTE,
     INTERVAL 5 MINUTE,
     origin => TIMESTAMP '2025-01-01 08:01:00')
|> AGGREGATE SUM(price) AS total_price GROUP BY window_start, window_end
|> ORDER BY window_start;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*---------------------------------------------+---------------------------------------------+-------------+
 | window_start                                | window_end                                  | total_price |
 +---------------------------------------------+---------------------------------------------+-------------+
 | 2025-01-01 08:01:00.000 America/Los_Angeles | 2025-01-01 08:11:00.000 America/Los_Angeles | 2           |
 | 2025-01-01 08:06:00.000 America/Los_Angeles | 2025-01-01 08:16:00.000 America/Los_Angeles | 5           |
 | 2025-01-01 08:11:00.000 America/Los_Angeles | 2025-01-01 08:21:00.000 America/Los_Angeles | 9           |
 | 2025-01-01 08:16:00.000 America/Los_Angeles | 2025-01-01 08:26:00.000 America/Los_Angeles | 6           |
 +---------------------------------------------+---------------------------------------------+-------------*/
```

<!-- mdlint off(WHITESPACE_LINE_LENGTH) -->

[hop-call-pipe-operator]: https://github.com/google/googlesql/blob/master/docs/pipe-syntax.md#call_pipe_operator

[hop-timestamp-paths]: #hop_timestamp_column_paths

[hop-tumble]: https://github.com/google/googlesql/blob/master/docs/time-series-functions.md#tumble

[hop-passthrough-tvfs]: https://github.com/google/googlesql/blob/master/docs/query-syntax.md#passthrough_tvfs

[hop-removed-columns]: https://github.com/google/googlesql/blob/master/docs/query-syntax.md#passthrough_tvf_removed_columns

[hop-value-tables]: https://github.com/google/googlesql/blob/master/docs/data-model.md#value_tables

[hop-passthrough-value-tables]: https://github.com/google/googlesql/blob/master/docs/query-syntax.md#passthrough_tvf_value_tables

[hop-from-proto]: https://github.com/google/googlesql/blob/master/docs/protocol_buffer_functions.md#from_proto

<!-- mdlint on -->

## `TIMESTAMP_BUCKET`

```googlesql
TIMESTAMP_BUCKET(timestamp_in_bucket, bucket_width)
```

```googlesql
TIMESTAMP_BUCKET(timestamp_in_bucket, bucket_width, bucket_origin_timestamp)
```

**Description**

Gets the lower bound of the timestamp bucket that contains a timestamp.

**Definitions**

+   `timestamp_in_bucket`: A `TIMESTAMP` value that you can use to look up a
    timestamp bucket.
+   `bucket_width`: An `INTERVAL` value that represents the width of
    a timestamp bucket. A [single interval][interval-single] with
    [date and time parts][interval-parts] is supported.
+   `bucket_origin_timestamp`: A `TIMESTAMP` value that represents a point in
    time. All buckets expand left and right from this point. If this argument
    isn't set, `1950-01-01 00:00:00` is used by default.

**Return type**

`TIMESTAMP`

**Examples**

In the following example, the origin is omitted and the default origin,
`1950-01-01 00:00:00` is used. All buckets expand in both directions from the
origin, and the size of each bucket is 12 hours. The default time zone,
which is implementation defined, is included in the results. The lower bound of the
bucket in which `my_timestamp` belongs is returned:

```googlesql
WITH some_timestamps AS (
  SELECT TIMESTAMP '1949-12-30 13:00:00.00' AS my_timestamp UNION ALL
  SELECT TIMESTAMP '1949-12-31 00:00:00.00' UNION ALL
  SELECT TIMESTAMP '1949-12-31 13:00:00.00' UNION ALL
  SELECT TIMESTAMP '1950-01-01 00:00:00.00' UNION ALL
  SELECT TIMESTAMP '1950-01-01 13:00:00.00' UNION ALL
  SELECT TIMESTAMP '1950-01-02 00:00:00.00'
)
SELECT TIMESTAMP_BUCKET(my_timestamp, INTERVAL 12 HOUR) AS bucket_lower_bound
FROM some_timestamps;

-- Display of results may differ, depending upon the environment and
-- time zone where this query was executed.
/*---------------------------------------------+
 | bucket_lower_bound                          |
 +---------------------------------------------+
 | 1949-12-30 12:00:00.000 America/Los_Angeles |
 | 1949-12-31 00:00:00.000 America/Los_Angeles |
 | 1949-12-31 12:00:00.000 America/Los_Angeles |
 | 1950-01-01 00:00:00.000 America/Los_Angeles |
 | 1950-01-01 12:00:00.000 America/Los_Angeles |
 | 1950-01-02 00:00:00.000 America/Los_Angeles |
 +---------------------------------------------*/

-- Some timestamp buckets that originate from 1950-01-01 00:00:00:
-- + Bucket: ...
-- + Bucket: [1949-12-30 00:00:00.00 UTC, 1949-12-30 12:00:00.00 UTC)
-- + Bucket: [1949-12-30 12:00:00.00 UTC, 1950-01-01 00:00:00.00 UTC)
-- + Origin: [1950-01-01 00:00:00.00 UTC]
-- + Bucket: [1950-01-01 00:00:00.00 UTC, 1950-01-01 12:00:00.00 UTC)
-- + Bucket: [1950-01-01 12:00:00.00 UTC, 1950-02-00 00:00:00.00 UTC)
-- + Bucket: ...
```

In the following example, the origin has been changed to `2000-12-24 12:00:00`,
and all buckets expand in both directions from this point. The size of each
bucket is seven days. The default time zone, which is implementation defined, is included
in the results. The lower bound of the bucket in which `my_timestamp`
belongs is returned:

```googlesql
WITH some_timestamps AS (
  SELECT TIMESTAMP '2000-12-20 00:00:00.00' AS my_timestamp UNION ALL
  SELECT TIMESTAMP '2000-12-21 00:00:00.00' UNION ALL
  SELECT TIMESTAMP '2000-12-22 00:00:00.00' UNION ALL
  SELECT TIMESTAMP '2000-12-23 00:00:00.00' UNION ALL
  SELECT TIMESTAMP '2000-12-24 00:00:00.00' UNION ALL
  SELECT TIMESTAMP '2000-12-25 00:00:00.00'
)
SELECT TIMESTAMP_BUCKET(
  my_timestamp,
  INTERVAL 7 DAY,
  TIMESTAMP '2000-12-22 12:00:00.00') AS bucket_lower_bound
FROM some_timestamps;

-- Display of results may differ, depending upon the environment and
-- time zone where this query was executed.
/*---------------------------------------------+
 | bucket_lower_bound                          |
 +---------------------------------------------+
 | 2000-12-15 12:00:00.000 America/Los_Angeles |
 | 2000-12-15 12:00:00.000 America/Los_Angeles |
 | 2000-12-15 12:00:00.000 America/Los_Angeles |
 | 2000-12-22 12:00:00.000 America/Los_Angeles |
 | 2000-12-22 12:00:00.000 America/Los_Angeles |
 | 2000-12-22 12:00:00.000 America/Los_Angeles |
 +---------------------------------------------*/

-- Some timestamp buckets that originate from 2000-12-22 12:00:00:
-- + Bucket: ...
-- + Bucket: [2000-12-08 12:00:00.00 UTC, 2000-12-15 12:00:00.00 UTC)
-- + Bucket: [2000-12-15 12:00:00.00 UTC, 2000-12-22 12:00:00.00 UTC)
-- + Origin: [2000-12-22 12:00:00.00 UTC]
-- + Bucket: [2000-12-22 12:00:00.00 UTC, 2000-12-29 12:00:00.00 UTC)
-- + Bucket: [2000-12-29 12:00:00.00 UTC, 2000-01-05 12:00:00.00 UTC)
-- + Bucket: ...
```

[interval-single]: https://github.com/google/googlesql/blob/master/docs/data-types.md#single_datetime_part_interval

[interval-parts]: https://github.com/google/googlesql/blob/master/docs/data-types.md#interval_datetime_parts

## `TUMBLE`

```googlesql
TUMBLE(
  input_table,
  timestamp_column,
  window_size
  [, origin => origin_timestamp ]
)
```

**Description**

Assigns each row of a table to a fixed-size, non-overlapping time window, known
as a *tumbling window*, based on a timestamp in the row. `TUMBLE` returns the
columns of the input table, followed by two `TIMESTAMP` columns,
`WINDOW_START` and `WINDOW_END`, that contain the boundaries of the window for
each row.

**Definitions**

+   `input_table`: The table to divide into windows. Pass a table name preceded
    by the `TABLE` keyword, such as `TABLE Bids`, or a subquery enclosed in
    parentheses. If you
    call `TUMBLE` with the
    [`CALL` pipe
    operator][tumble-call-pipe-operator], omit this argument. `TUMBLE` uses the pipe input table
    as its input table.
+   `timestamp_column`: A `STRING` literal that contains the path to the
    timestamp for each row, such as `'bid_time'` or `'details.bid_time'`. The
    timestamp must have the `TIMESTAMP` or
    `google.protobuf.Timestamp` type. For more information, see
    [Timestamp column
    paths][tumble-timestamp-paths].
+   `window_size`: An `INTERVAL` value that represents the duration of each
    window. The interval must be greater than zero and can't contain `MONTH` or
    `YEAR` parts or combine a `DAY` part with smaller parts.
+   `origin_timestamp`: A `TIMESTAMP` value for the optional `origin` named
    argument. Window boundaries are aligned to this point in time and extend
    in both directions from it. If you omit `origin`, the default is
    `1970-01-01 00:00:00 UTC`.

**Details**

`TUMBLE` divides time into consecutive windows of equal size, without gaps or
overlaps. Window boundaries are at `origin_timestamp + N * window_size`, where
`N` is any integer. Each window includes its start time but not its end time.
For each input row, `TUMBLE` returns exactly one output row, in which
`WINDOW_START` and `WINDOW_END` are the boundaries of the window that contains
the row's timestamp. For a row with the timestamp `ts`,
`WINDOW_START` is equal to
`TIMESTAMP_BUCKET(ts, window_size, origin_timestamp)`. For more information, see
[`TIMESTAMP_BUCKET`][tumble-timestamp-bucket].

The default origin, `1970-01-01 00:00:00 UTC`, is midnight UTC on a Thursday.
As a result, by default, windows that are a whole number of days long start at
midnight UTC, and seven-day windows start on Thursdays. To align windows
differently, set `origin` to a time when you want a window to start, such as
midnight on a Monday in your time zone. Because a `DAY` part represents exactly
24 hours, windows that are aligned to local midnight don't stay aligned after a
daylight saving time change.

`TUMBLE` is a [passthrough table-valued
function][tumble-passthrough-tvfs], so the columns, pseudocolumns, and table
aliases of the input table remain available after the call. Before it adds the
`WINDOW_START` and `WINDOW_END` columns, `TUMBLE` removes the existing
columns, pseudocolumns, and table aliases named
`window_start` and `window_end` (case-insensitive) from the input table. As a
result, these names always refer to the columns that `TUMBLE`
adds. For more information, see [Columns that a
passthrough table-valued function removes][tumble-removed-columns].

If the input table is a [value table][tumble-value-tables], the output is a
regular table instead of a value table, because `TUMBLE` adds
columns. For more information, see [Passthrough
table-valued functions and value
tables][tumble-passthrough-value-tables].

**Rules and errors**

Pass all arguments except `origin` by position. You can pass `origin` only by
name. `window_size` and `origin_timestamp` can be any expressions of the
required types, but they currently can't reference columns of an outer query.

The following rules apply:

+   If the timestamp for a row is `NULL`, `WINDOW_START` and `WINDOW_END` are
    `NULL` for that row.
+   `TUMBLE` doesn't guarantee the order of output rows.

`TUMBLE` produces an error if any of the following are true, even if your
query doesn't use `WINDOW_START` or `WINDOW_END`:

+   `timestamp_column` isn't a string literal, is `NULL` or empty, or doesn't
    follow the [timestamp column path rules][tumble-timestamp-paths].
+   `window_size` is `NULL`, zero, or negative, contains a `MONTH` or `YEAR`
    part, or combines a `DAY` part with smaller parts.
+   `origin_timestamp` is `NULL`, or you pass it by position.
+   The input table is a value table whose row type isn't a
    `STRUCT` or a protocol
    buffer.

`TUMBLE` also produces an error if a window boundary that the query uses is
outside the range of `TIMESTAMP` values. This can happen for timestamps near the
minimum or maximum `TIMESTAMP` value.

<a id="tumble_timestamp_column_paths"></a>

**Timestamp column paths**

The `timestamp_column` argument contains a path to the timestamp for each row.
The path consists of one or more names separated by dots (`.`):

+   The first name is the name of a column in the input
    table, or, if the input table is a value table, the
    name of a field in the row type. The column can't be a
    passthrough column, which is a column that you can access only through a
    table alias, such
    as a column that you remove with the `DROP` pipe operator.
+   Each additional name is the name of a field in the preceding
    `STRUCT` or protocol buffer value.

For example, the path `'details.bid_time'` refers to the `bid_time` field of
the `details` column.

The following rules apply to the path:

+   Column names and `STRUCT` field names are
    case-insensitive. Protocol buffer field names are
    case-sensitive.
+   Each name must match exactly one column or field. For example, if the input
    table has two columns with the first name in the path, `TUMBLE`
    produces an error.
+   To use a name that contains characters other than ASCII letters, digits,
    and underscores, enclose the name in backticks, such as
    `` 'details.`bid time`' ``. If the first name starts with a digit, enclose
    it in backticks too. Reserved keywords don't need backticks.
+   The path can't contain array element access, such as `'prices[0]'`, or
    whitespace outside backticks. The path also can't
    refer to repeated fields, map fields, or protocol buffer
    extensions.
+   The value at the end of the path must have the `TIMESTAMP`
    type or the `google.protobuf.Timestamp`
    type. `DATE` and `DATETIME` values aren't
    supported. A protocol buffer
    field with an annotation that represents a timestamp, such as
    `[(googlesql.format) = TIMESTAMP_MICROS]`, is treated as a `TIMESTAMP`
    value.

`TUMBLE` converts `google.protobuf.Timestamp` values to `TIMESTAMP` values
in the same way as the [`FROM_PROTO`][tumble-from-proto] function.

If any value along the path is `NULL`, or if a protocol buffer field along the
path isn't set, the timestamp for the row is `NULL`, even if the field has a
default value.

**Return type**

`TABLE`

**Examples**

The following example assigns each bid to a 10-minute window, based on the
time of the bid:

```googlesql
WITH Bids AS (
  SELECT TIMESTAMP '2025-01-01 08:05:00' AS bid_time, 'A' AS item, 4 AS price UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:07:00', 'B', 2 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:09:00', 'C', 5 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:11:00', 'D', 3 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:13:00', 'E', 1 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:17:00', 'F', 6 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:35:00', 'G', 7
)
SELECT item, window_start, window_end
FROM TUMBLE(TABLE Bids, 'bid_time', INTERVAL 10 MINUTE)
ORDER BY bid_time;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*------+---------------------------------------------+---------------------------------------------+
 | item | window_start                                | window_end                                  |
 +------+---------------------------------------------+---------------------------------------------+
 | A    | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:10:00.000 America/Los_Angeles |
 | B    | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:10:00.000 America/Los_Angeles |
 | C    | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:10:00.000 America/Los_Angeles |
 | D    | 2025-01-01 08:10:00.000 America/Los_Angeles | 2025-01-01 08:20:00.000 America/Los_Angeles |
 | E    | 2025-01-01 08:10:00.000 America/Los_Angeles | 2025-01-01 08:20:00.000 America/Los_Angeles |
 | F    | 2025-01-01 08:10:00.000 America/Los_Angeles | 2025-01-01 08:20:00.000 America/Los_Angeles |
 | G    | 2025-01-01 08:30:00.000 America/Los_Angeles | 2025-01-01 08:40:00.000 America/Los_Angeles |
 +------+---------------------------------------------+---------------------------------------------*/
```

The following example computes the total price and number of bids in each
10-minute window. Windows without bids don't appear in the results:

```googlesql
WITH Bids AS (
  SELECT TIMESTAMP '2025-01-01 08:05:00' AS bid_time, 'A' AS item, 4 AS price UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:07:00', 'B', 2 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:09:00', 'C', 5 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:11:00', 'D', 3 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:13:00', 'E', 1 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:17:00', 'F', 6 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:35:00', 'G', 7
)
SELECT window_start, window_end, SUM(price) AS total_price, COUNT(*) AS num_bids
FROM TUMBLE(TABLE Bids, 'bid_time', INTERVAL 10 MINUTE)
GROUP BY window_start, window_end
ORDER BY window_start;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*---------------------------------------------+---------------------------------------------+-------------+----------+
 | window_start                                | window_end                                  | total_price | num_bids |
 +---------------------------------------------+---------------------------------------------+-------------+----------+
 | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:10:00.000 America/Los_Angeles | 11          | 3        |
 | 2025-01-01 08:10:00.000 America/Los_Angeles | 2025-01-01 08:20:00.000 America/Los_Angeles | 10          | 3        |
 | 2025-01-01 08:30:00.000 America/Los_Angeles | 2025-01-01 08:40:00.000 America/Los_Angeles | 7           | 1        |
 +---------------------------------------------+---------------------------------------------+-------------+----------*/
```

The following example uses `origin` to start windows five minutes after each
multiple of 10 minutes:

```googlesql
WITH Bids AS (
  SELECT TIMESTAMP '2025-01-01 08:05:00' AS bid_time, 'A' AS item, 4 AS price UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:07:00', 'B', 2 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:09:00', 'C', 5 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:11:00', 'D', 3 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:13:00', 'E', 1 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:17:00', 'F', 6 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:35:00', 'G', 7
)
SELECT window_start, window_end, SUM(price) AS total_price
FROM
  TUMBLE(
    TABLE Bids,
    'bid_time',
    INTERVAL 10 MINUTE,
    origin => TIMESTAMP '2025-01-01 08:05:00')
GROUP BY window_start, window_end
ORDER BY window_start;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*---------------------------------------------+---------------------------------------------+-------------+
 | window_start                                | window_end                                  | total_price |
 +---------------------------------------------+---------------------------------------------+-------------+
 | 2025-01-01 08:05:00.000 America/Los_Angeles | 2025-01-01 08:15:00.000 America/Los_Angeles | 15          |
 | 2025-01-01 08:15:00.000 America/Los_Angeles | 2025-01-01 08:25:00.000 America/Los_Angeles | 6           |
 | 2025-01-01 08:35:00.000 America/Los_Angeles | 2025-01-01 08:45:00.000 America/Los_Angeles | 7           |
 +---------------------------------------------+---------------------------------------------+-------------*/
```

In the following example, the timestamp is a field in a `STRUCT` column, so
`timestamp_column` contains a path:

```googlesql
WITH Bids AS (
  SELECT 'A' AS item, STRUCT(TIMESTAMP '2025-01-01 08:05:00' AS bid_time, 'web' AS channel) AS details UNION ALL
  SELECT 'D', STRUCT(TIMESTAMP '2025-01-01 08:11:00', 'mobile')
)
SELECT item, details.channel, window_start, window_end
FROM TUMBLE(TABLE Bids, 'details.bid_time', INTERVAL 10 MINUTE)
ORDER BY item;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*------+---------+---------------------------------------------+---------------------------------------------+
 | item | channel | window_start                                | window_end                                  |
 +------+---------+---------------------------------------------+---------------------------------------------+
 | A    | web     | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:10:00.000 America/Los_Angeles |
 | D    | mobile  | 2025-01-01 08:10:00.000 America/Los_Angeles | 2025-01-01 08:20:00.000 America/Los_Angeles |
 +------+---------+---------------------------------------------+---------------------------------------------*/
```

The following example calls `TUMBLE` with the `CALL` pipe operator, which
passes the pipe input table as the input table:

```googlesql
WITH Bids AS (
  SELECT TIMESTAMP '2025-01-01 08:05:00' AS bid_time, 'A' AS item, 4 AS price UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:07:00', 'B', 2 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:09:00', 'C', 5 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:11:00', 'D', 3 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:13:00', 'E', 1 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:17:00', 'F', 6 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:35:00', 'G', 7
)
FROM Bids
|> CALL TUMBLE('bid_time', INTERVAL 10 MINUTE)
|> AGGREGATE SUM(price) AS total_price GROUP BY window_start, window_end
|> ORDER BY window_start;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*---------------------------------------------+---------------------------------------------+-------------+
 | window_start                                | window_end                                  | total_price |
 +---------------------------------------------+---------------------------------------------+-------------+
 | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:10:00.000 America/Los_Angeles | 11          |
 | 2025-01-01 08:10:00.000 America/Los_Angeles | 2025-01-01 08:20:00.000 America/Los_Angeles | 10          |
 | 2025-01-01 08:30:00.000 America/Los_Angeles | 2025-01-01 08:40:00.000 America/Los_Angeles | 7           |
 +---------------------------------------------+---------------------------------------------+-------------*/
```

The following example finds the largest 10-minute total in each 30-minute
window by aggregating the output of one `TUMBLE` call and passing the result to
another `TUMBLE` call:

```googlesql
WITH Bids AS (
  SELECT TIMESTAMP '2025-01-01 08:05:00' AS bid_time, 'A' AS item, 4 AS price UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:07:00', 'B', 2 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:09:00', 'C', 5 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:11:00', 'D', 3 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:13:00', 'E', 1 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:17:00', 'F', 6 UNION ALL
  SELECT TIMESTAMP '2025-01-01 08:35:00', 'G', 7
)
FROM Bids
|> CALL TUMBLE('bid_time', INTERVAL 10 MINUTE)
|> AGGREGATE SUM(price) AS total_price GROUP BY window_start AS ten_minute_start
|> CALL TUMBLE('ten_minute_start', INTERVAL 30 MINUTE)
|> AGGREGATE MAX(total_price) AS max_10_minute_total GROUP BY window_start, window_end
|> ORDER BY window_start;

-- Display of results may differ, depending upon the environment and time zone where this query was executed.
/*---------------------------------------------+---------------------------------------------+---------------------+
 | window_start                                | window_end                                  | max_10_minute_total |
 +---------------------------------------------+---------------------------------------------+---------------------+
 | 2025-01-01 08:00:00.000 America/Los_Angeles | 2025-01-01 08:30:00.000 America/Los_Angeles | 11                  |
 | 2025-01-01 08:30:00.000 America/Los_Angeles | 2025-01-01 09:00:00.000 America/Los_Angeles | 7                   |
 +---------------------------------------------+---------------------------------------------+---------------------*/
```

<!-- mdlint off(WHITESPACE_LINE_LENGTH) -->

[tumble-call-pipe-operator]: https://github.com/google/googlesql/blob/master/docs/pipe-syntax.md#call_pipe_operator

[tumble-timestamp-paths]: #tumble_timestamp_column_paths

[tumble-timestamp-bucket]: https://github.com/google/googlesql/blob/master/docs/time-series-functions.md#timestamp_bucket

[tumble-passthrough-tvfs]: https://github.com/google/googlesql/blob/master/docs/query-syntax.md#passthrough_tvfs

[tumble-removed-columns]: https://github.com/google/googlesql/blob/master/docs/query-syntax.md#passthrough_tvf_removed_columns

[tumble-value-tables]: https://github.com/google/googlesql/blob/master/docs/data-model.md#value_tables

[tumble-passthrough-value-tables]: https://github.com/google/googlesql/blob/master/docs/query-syntax.md#passthrough_tvf_value_tables

[tumble-from-proto]: https://github.com/google/googlesql/blob/master/docs/protocol_buffer_functions.md#from_proto

<!-- mdlint on -->

