# redis-kv

A small C++17 key-value server for Linux. It listens on localhost and speaks the RESP2 array-of-bulk-strings format used by redis-cli. One thread handles the sockets and owns the hash table.

## Run it

From this directory, in Linux or WSL2:

```sh
g++ -std=c++17 -O2 -Wall -Wextra -pedantic server.cpp -o kv
./kv 6380 data.aof
```

In another terminal:

```sh
redis-cli -p 6380 SET course algorithms
redis-cli -p 6380 GET course
redis-cli -p 6380 EXPIRE course 5
sleep 5
redis-cli -p 6380 GET course     # (nil)
```

The default port is 6379 and the default log is appendonly.aof. Pass a dash as the log path to run in memory only.

## Commands

| Command | Reply |
| --- | --- |
| GET key | Value as bytes, or a null bulk string if absent |
| SET key value | OK. Replacing a key clears its expiry |
| DEL key [key ...] | Number of distinct existing keys removed |
| EXPIRE key seconds | 1 if the key existed, otherwise 0. Zero or negative seconds delete it immediately |
| PING [message] | PONG, or the supplied bytes |

Requests can arrive in pieces or share a TCP packet. Commands are case-insensitive. Keys and values can contain null bytes and newlines. Each bulk argument is limited to 1 MiB, each command to 2 MiB and 64 arguments. The project implements the commands above without authentication or clustering.

## How the code fits together

- **server.cpp** accepts nonblocking TCP connections and waits for readiness with epoll. Each client keeps its unfinished input and the unsent portion of its reply. If a client falls behind on reads, the server pauses reads from that socket until its replies drain.
- **resp.hpp** reads one request and reports how many bytes it used. An incomplete request stays in the input buffer for the next read.
- **store.hpp** keeps values in an unordered_map and expiry times in a sorted set. The loop removes due keys while idle and before each command. Refreshing a TTL or overwriting a key removes the old deadline.
- With logging enabled, each mutation is appended before the server replies. Expirations are recorded as absolute millisecond timestamps, so time spent offline counts toward the TTL. Startup replays the log and trims an incomplete final record. A file lock prevents two servers from writing to the same log. Writes go through the OS page cache. A power loss can lose recent writes, and the log grows until managed externally.

## Check it

After compiling, run:

```sh
python3 check.py
```

The script starts its own server on port 16379 and uses a temporary log. It checks byte-for-byte replies, split and pipelined requests, malformed input, expiry across restarts, and recovery from an interrupted append.

To test the connection claim, raise the file descriptor limit in the shell that launches the script. Both the client and server inherit it.

```sh
ulimit -n 32768
python3 check.py --connections 10000
```

The script holds every socket open until all 10,000 have answered PING.

## Measure throughput

Install redis-tools for redis-benchmark and redis-cli on Ubuntu. With the server running on port 6380, benchmark SET and GET separately with a shared key range:

```sh
redis-benchmark -h 127.0.0.1 -p 6380 -t set,get -n 1000000 -r 10000 -c 50 -P 1 -q
redis-benchmark -h 127.0.0.1 -p 6380 -t set,get -n 1000000 -r 10000 -c 50 -P 16 -q
```

P1 waits for each reply. P16 sends batches of 16 commands per connection. Some versions of the benchmark warn when they probe the unsupported CONFIG command. Record the SET and GET rates separately, along with the CPU, pipeline depth and whether the append log was enabled. These commands run a different experiment from the 10,000-connection check.
