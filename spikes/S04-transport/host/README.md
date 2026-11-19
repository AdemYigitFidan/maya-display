# tbench (S04 transport bench, throwaway spike)

Host side of the adb-reverse-TCP vs AOA (libusb bulk) comparison. Android side: `../android` (`dev.mayamirror.bench`).

## Build
    cmake -S . -B build && cmake --build build      # C++20, -O2 -Wall -Wextra; needs libusb-1.0-dev

## Run
    build/tbench --selftest                          # in-process fake tablet, no hardware
    build/tbench --mode aoa --probe                  # list 17ef/18d1 devices + AOA protocol (req 51); no handshake
    build/tbench --mode adb --test rtt|burst|throughput|cursor|all [--chunk BYTES] [--samples N] [--out F.json] [--launch]
    build/tbench --mode aoa --test ... [same]
Options: `--chunk 0` = single write (HOL), default 65536; `--samples` (burst, default 500); `--duration` (throughput, default 30 s);
`--timeout SEC` (stall timeout per ACK/write, default 60); `--wait SEC` (adb: wait for tablet, default 60); `--serial` (default HA2A6G5W, `any` allowed for aoa); `--adb PATH`.
adb mode: listens on 127.0.0.1:27183 (video) / 27184 (control) and runs `adb reverse` BEFORE the app starts (app does not reconnect); `--launch` wakes the tablet and starts the app with `--es mode adb`. Reverse rules are removed on exit.
aoa mode: if 18d1:2d00/2d01 is absent, does 51/52x6/53 handshake (MayaMirror/Bench/maya bench/1//0), waits for re-enumeration, claims the bulk interface (non-adb, has bulk IN+OUT; normally 0). The user may have to accept a permission dialog on the tablet the first time.
Output: table on stdout + JSON (default `results/<mode>-<test>-chunk<K>.json`, K = chunk/1024, or `B<bytes>`).

## Wire protocol (little-endian, identical on both transports)
- Header 16 B: `u32 len`, `u32 id` (bits 31..28 channel: 0 video, 1 control; bit 27 = "last" chunk; bits 26..0 message seq), `u64 t_send_us` (host CLOCK_MONOTONIC; the same value in every chunk of a message), then `len` payload bytes (pattern `byte[i]=(i*31+7)&0xFF`, i = offset within the message).
- Video message = one or more chunks, each with its own header (`len` = chunk size), last bit on the final one. `--chunk 0` = one header + whole payload. Control messages are one chunk (64 B payload) with last bit set.
- ACK 16 B tablet->host: `u32 0x4B434100|channel`, `u32 id` (echo of the final chunk's id, last bit included), `u64 t_send_us` (echo). Video ACK after the last byte of the last chunk; control ACK immediately. adb: ACKs come on the control socket; aoa: on bulk IN. Host masks bit 27 when matching.
- adb: video chunks are separate writev() calls on the video socket; control has its own socket. aoa: one bulk OUT; chunked mode (`--chunk N>0`) interleaves queued control messages between video chunks; single mode (`--chunk 0`) writes the video message in 1 MiB bulk transfers with no interleaving.
- Latency = ACK receive time (host CLOCK_MONOTONIC at read return) - echoed t_send_us. CPU% = process utime+stime (all threads) / wall.

## Tests
rtt: 1000x64 B control, 2 ms apart. burst: 256000/1048576/2097152 B, `--samples` each, sequential. throughput: 2 MiB blocks, 4 in flight, `--duration` s, MB/s = 1e6 B/s. cursor: 100x2 MiB video (30 ms idle gap after each) + 120 Hz 64 B control; control RTT split into "during video" (send time within video send..ACK) and "idle".
