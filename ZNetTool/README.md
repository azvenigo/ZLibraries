# ZNetTool

Network diagnostics:

- `speed`, `servers`: a small Internet speed test. HTTP latency and multi-connection download and
  upload bandwidth against a CDN.
- `serve`, `genfiles`, `bench`, `push`, `probe`, `outage`: a small HTTP server, and tests of the
  HTTP file access in `zhelpers`. See [Testing HTTP file access](#testing-http-file-access).

```
ZNetTool speed [-server:NAME | -url:URL] [-duration:10] [-connections:8] [-max_mb:500]
               [-latency_samples:10] [-no_latency] [-download_only] [-json]
ZNetTool servers
```

Ctrl+C stops the test early and prints what was measured so far.

## Servers and being a good citizen

The test servers are free public services, so ZNetTool tries not to lean on any one of them:

- **Rotation.** With no `-server` or `-url`, every run sends three HEAD requests to each server in
  the table (`kServers` in `SpeedTest.h`) and takes the best of the three, keeps the servers within
  twice the best round trip (or 10 ms of it), and picks one of them at random. Three samples rather
  than one because the first request on a connection can pay HTTP/2 setup or a cold cache at the far
  end, which makes a nearby server look far away. Load spreads across nearby servers instead of
  landing on the same one every time, and a far-away server is never picked when a close one exists.
- **Failover.** A server that is down or already rate-limiting you fails its probe and is skipped.
  If the picked server fails before any data arrives, the next one is tried.
- **Data cap.** Each direction stops once `-max_mb` (default 500 MB, decimal) has moved, warm-up
  included. On a line fast enough to hit it the test simply ends early; the result is still
  computed over the time actually measured and says it was capped. `-max_mb:0` removes the cap.
- **Errors say why.** An HTTP failure reports the status, and a 429 says the server is
  rate-limiting you and when to retry (from `Retry-After`) instead of curl's generic message.

`ZNetTool servers` probes the table and prints it nearest first, marking the rotation pool.
`-server:NAME` pins one (no failover); `-url` tests any other object.

The table:

| Name | Where | Object |
|---|---|---|
| cachefly | CacheFly CDN, anycast | 100 MB file |
| cloudflare | Cloudflare CDN, anycast | `__down?bytes=25000000`, sent `no-store` |
| vultr-sjo, vultr-lax | Vultr, San Jose / Los Angeles | 100 MB file |
| linode-fremont | Linode, Fremont | 100 MB file |
| ovh-ca, ovh-fr | OVH, Quebec / France | 100 MB file |

Cloudflare's endpoint is the one `speed.cloudflare.com` uses. It is undocumented, refuses requests
of 100 MB or more (403), and rate-limits an address after heavy use (429 with a Retry-After of
several minutes): a couple of full runs back to back can be enough. It is also the only one that
reports the serving data center, in a `colo` header shown next to the server name.

Each connection requests its object again as soon as the previous copy finishes, so a fixed file
size does not limit the test. The same URL is used for latency (HEAD) and download (GET); a
`-url` target must answer HEAD and be large enough that one request lasts well over 250 ms.

## How bandwidth is calculated

Every connection runs on its own thread with its own curl handle, requesting the object again as
soon as the previous copy finishes. The receive callback adds the chunk size to one shared atomic
counter and throws the bytes away: nothing is stored, nothing touches the disk, and memory use
does not grow with the amount downloaded. `Content-Length` is never used; only bytes actually
received are counted.

The main thread reads the counter every 250 ms on a steady (monotonic) clock:

    Mbps  = bytes * 8 / seconds / 1,000,000       (decimal, as ISPs quote)
    MiB/s = bytes / seconds / 1,048,576

`Download` covers the whole timed window. `Peak` and `median` are taken over the individual 250 ms
windows, so a peak shows what the link reached in short bursts.

## Upload

Upload always goes to Cloudflare's `__up` endpoint, the one `speed.cloudflare.com` uses (`kUploadURL`
in `SpeedTest.h`). It is undocumented: it answers a POST with 200 and an empty body, and accepts
25 MB in one request. The other servers are static file hosts that take no uploads, so
`-server` and `-url` choose only the download server, and there is no failover for upload.
`-download_only` skips it. Cloudflare's rate limit counts both directions when it is also the
download server.

It runs after the download with the same connections, warm-up, 250 ms windows and `-max_mb` cap
(counted separately). Each connection POSTs 25 MB of zeros and sends the next as soon as the last is
answered, so the line stays busy apart from one round trip per 25 MB. The content does not matter:
it travels inside TLS, which nothing on the path can compress. curl's `Expect: 100-continue` is
turned off, or every request would wait for the server's go-ahead first.

Bytes are counted as curl takes them from the program, not as they leave the network card. The
operating system's send buffer runs a few MB per connection ahead of the wire, but it fills during
the warm-up and stays full, so over the timed window the count tracks what was sent. A very short
`-duration` on a slow uplink can read slightly high.

Upload is usually far lower than download, and that is the line, not the test: cable, DSL and many
fiber plans are sold asymmetric (a tenth of the download speed or less is common). Upload is also
more sensitive to Wi-Fi and to anything else sending on the LAN.

## Why several connections

One TCP connection often cannot fill a fast link. Its throughput is capped by window size over
round-trip time, it backs off on every loss, and servers may throttle per connection. Running 8
(configurable 1-32) and adding their bytes together measures the link rather than one flow. If
results keep rising as you add connections, the default is too low for your line.

## Why the warm-up is excluded

The first 1.5 seconds include DNS, TCP and TLS handshakes and TCP slow start, where each
connection is still growing its window. Counting that time would understate a fast link, and by
more the shorter the test. Measurement starts from the counter value at the end of the warm-up.
Connections are then reused for every later request, so setup cost does not recur.

## Latency

A HEAD request is sent once to open the connection, then the configured number of times on that
same connection. Each sample runs from "request ready to send" to "first response byte" (curl's
pretransfer to starttransfer times): one HTTP round trip plus server think time, with DNS, TCP
and TLS excluded. This is an application-level number and reads a little higher than ICMP ping.

Reported: min, median, average, max, and jitter. **Jitter is the mean absolute difference between
consecutive samples** (the RFC 3550 style), not the standard deviation. Headline latency is the
median, which a single slow sample does not move.

## Limitations

- The result is the throughput to one CDN data center over one path, not "your Internet speed".
  Peering, congestion at either end, Wi-Fi, other traffic on the LAN and the machine's own CPU all
  show up in the number.
- CDN selection matters. Anycast picks the data center (the `colo` shown); a busy or distant one
  gives lower numbers, and a different URL may route somewhere else entirely.
- Rotation means consecutive runs may use different servers. Pin one with `-server` to compare
  runs, e.g. before and after a router change.
- HTTP/2 is requested but not required. Some servers answer HTTP/1.1, which is fine: each
  connection is a separate TCP stream either way.
- Short tests are noisy. Use a longer `-duration` for a steadier average.

## Why results differ from Ookla, Fast.com and Cloudflare's web test

Each uses a different server (Ookla picks a nearby test server, often inside your ISP; Fast.com
uses Netflix caches; Cloudflare's page uses its own edge), different connection counts, different
warm-up handling, and different ways of summarising: some report a high percentile or trim slow
samples, where ZNetTool reports the plain average over the whole window and the peak separately.
Browser tests also add the browser's own overhead. Differences of 10-20% between tools on the same
line are normal.

## Example output

Illustrative; numbers depend on the line. The 1.09 GiB shown would need `-max_mb:0` or a higher cap.

```
Internet Speed Test
Picked from 2 nearby of 7 servers ('ZNetTool servers' lists them)
Server:   vultr-sjo - Vultr, San Jose CA
Latency:  11.4 ms   (min 10.9 / avg 11.6 / max 13.0, 10 samples)
Jitter:   1.8 ms   (mean abs difference of consecutive samples)
Download test...
[==============================] 10.0 s  941.2 Mbps
Download: 936.4 Mbps
          111.6 MiB/s
Peak:     982.1 Mbps   (median 938.0, 250 ms windows)
Data:     1.09 GiB in 10.00 s over 8 connections
Upload test (cloudflare)...
[==============================] 10.0 s  38.7 Mbps
Upload:   38.2 Mbps
          4.6 MiB/s
Peak:     41.0 Mbps   (median 38.5, 250 ms windows)
Data:     45.5 MiB in 10.00 s over 8 connections
```

`-json`:

```json
{
  "server": "vultr-sjo",
  "location": "Vultr, San Jose CA",
  "colo": "",
  "url": "https://sjo-ca-us-ping.vultr.com/vultr.com.100MB.bin",
  "connections": 8,
  "max_mb": 0,
  "cancelled": false,
  "latency_ms": {
    "samples": 10,
    "min": 10.912,
    "median": 11.400,
    "average": 11.587,
    "max": 13.021,
    "jitter": 1.803,
    "jitter_method": "mean_abs_consecutive_difference"
  },
  "download": {
    "bytes": 1170528256,
    "duration_seconds": 10.001,
    "capped": false,
    "mbps": 936.33,
    "mib_per_sec": 111.62,
    "peak_mbps": 982.10,
    "median_mbps": 938.00,
    "sample_interval_ms": 250
  },
  "upload_url": "https://speed.cloudflare.com/__up",
  "upload": {
    "bytes": 47750000,
    "duration_seconds": 10.000,
    "capped": false,
    "mbps": 38.20,
    "mib_per_sec": 4.55,
    "peak_mbps": 41.00,
    "median_mbps": 38.50,
    "sample_interval_ms": 250
  }
}
```

`upload_url` and `upload` are left out with `-download_only`, or when the run was cancelled before
the upload started.

## Testing HTTP file access

These test `ZFileHTTP`, the part of `zhelpers` that reads and writes files on a web server.

- `serve`: serves a folder over HTTP. It accepts uploads into that folder from anyone who can reach
  the port, so use it only on a network you trust.
- `genfiles`: fills a folder with test files
- `bench`: reads those files back and times it
- `push`: uploads test files and times it
- `probe`: opens one URL and says whether it can be read, and why not
- `outage`: reads one large file while the server is stopped and restarted, and checks what it read

In one window:

```
ZNetTool genfiles c:\temp\httptest -count:2000
ZNetTool serve c:\temp\httptest -port:8080
```

In another:

```
ZNetTool bench http://127.0.0.1:8080/ -count:2000
ZNetTool push http://127.0.0.1:8080/ -count:2000
```

`ZNetTool COMMAND ?` lists a command's options.
