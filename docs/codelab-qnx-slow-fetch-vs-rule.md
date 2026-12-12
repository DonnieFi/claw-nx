id: codelab-qnx-slow-fetch-vs-rule
title: QNX 8.0 Codelab: Keeping a Real-Time Rule Deadline While a Slow WAN Fetch Uses a Bounded Message Channel
summary: Build, deploy, and measure a QNX 8.0 resource manager (/dev/clawx) with CLOCK_MONOTONIC kernel timer pulses, SIGEV_PULSE_PRIO_INHERIT, PTHREAD_PRIO_INHERIT, and strict 14r > 10r > 9r thread priority separation and test a stalled WAN fetch and a blocked gateway.
categories: qnx, rtos, ipc, iot
tags: intermediate
difficulty: 2
status: published
authors: Donnie Fiander
feedback_link: https://github.com/DonnieFi/claw-nx/issues


# QNX 8.0 Codelab: Keeping a Real-Time Rule Deadline While a Slow WAN Fetch Uses a Bounded Message Channel

## Overview: What You Will Build & Learn
Duration: 3:00

> [!TIP]
> **Prerequisites:** Linux host with Docker Compose + KVM, dedicated QNX 8.0 Quickstart VM with noninteractive lab sudo, `ssh`/`scp`, and `python3` (stdlib only — zero `pip` packages required). This codelab is also served **100% offline** (zero CDN dependencies) at `/codelab.html` by `bridge/src/server.mjs`.

In home, robotics, and industrial edge systems, **fast local sensor rules** often share a node with **slow external context fetches** (weather APIs, cloud webhooks, or AI/LLM agents). On a general-purpose design where a single event loop polls both local sensors and external HTTPS endpoints—or where shared mutexes lack priority inheritance—a stalled WAN socket can delay a local safety or comfort deadline by seconds.

In this codelab, you will build, deploy, and measure a **QNX 8.0 resource manager and priority-separated rule engine** (`/dev/clawx`) that solves this problem using native QNX microkernel primitives:

1. **QNX Resource Manager (`/dev/clawx`):** Exposes a POSIX device node (`_IO_WRITE` for signed local JSON observations, `_IO_READ` for bounded live telemetry) attached with `ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT)` and `dispatch_create_channel`.
2. **Kernel Monotonic Timer Pulses (`timer_create(CLOCK_MONOTONIC)` + `SIGEV_PULSE_PRIO_INHERIT`):** Arms kernel timers that deliver non-blocking pulses carrying `event_id` in `sival_int` so stale timer pulses from a superseded episode are deterministically dropped.
3. **Strict Thread Priority Separation (`14r > 10r > 9r`) + `PTHREAD_PRIO_INHERIT`:**
   - `rule_dispatch` (`prio 14`): Executes `MsgReceive`/`dispatch_block` and pure C99 rule transitions only—**zero network, disk, or LLM calls**.
   - `net_ingress` (`prio 10`): Polls `io-sock` UDP sockets, verifies constant-time HMAC-SHA256 signatures, and pushes into a bounded 32-slot ring (`CLAWX_INBOX_CAP = 32`) with a **drop-oldest non-urgent** overload policy before waking `rule_dispatch` via `MsgSendPulse`.
   - `local_fanout` (priority 10) sends Buoy updates without waiting for HTTP or disk.
   - `io_worker` (`prio 9`) and `weather_ingress.py` (`os.nice(10)`): Own slow HTTP/WAN fetches and `qnx6` filesystem `fsync` calls off the rule path.

```mermaid
flowchart LR
    subgraph LowPrio["Low Priority (Prio 9 / nice +10)"]
        WX["weather_ingress.py\n(Stalled WAN Fetch)"]
        IOW["io_worker (prio 9r)\n(qnx6 fsync + Adapter HTTP)"]
    end
    subgraph MidPrio["Network Ingress (Prio 10r)"]
        NET["net_ingress (prio 10r)\nio-sock UDP + HMAC-SHA256"]
        RING["Bounded Inbox Ring (32)\n(Drops Oldest Non-Urgent)"]
    end
    subgraph HighPrio["Deterministic Rule Path (Prio 14r)"]
        DEV["/dev/clawx Resource Manager\n+ CLOCK_MONOTONIC Pulses"]
    end

    WX -->|"UDP --qnx-port"| NET
    NET -->|"PTHREAD_PRIO_INHERIT\n+ MsgSendPulse"| RING
    RING --> DEV
    DEV -->|"Local queue"| LOCAL["local_fanout (prio 10r)"]
    LOCAL -->|"Signed UDP"| BUOY["Claw Buoy"]
    BUOY -->|"Receipt or touch ACK"| NET
    DEV -->|"Bounded Outbound Ring"| IOW
    IOW -->|"Signed HTTP ingest"| OC["OpenClaw adapter and console"]
    OC -->|"Live escalation only"| B["openclaw/bernie for Discord and Home Assistant"]
```

*(Note: `weather_ingress.py` defaults to `--qnx-port 41234` for standalone `clawx_sensor_ingress` and accepts any configured `--qnx-port` such as `5510` or `15510` when feeding `clawx_daemon --sensor-port`.)*

> [!IMPORTANT]
> The guest traces below were captured on a **QNX 8.0.0 `x86_64` guest** (`QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64`). When running inside QEMU rather than bare-metal Raspberry Pi 5 hardware, latencies reflect Linux host virtual-CPU scheduling and are explicitly labeled `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`.

---

## Step 1: Boot the QNX 8.0 Guest and Verify Target Access
Duration: 5:00

Clone the repository and check host prerequisites using the Ubuntu 24.04 QNX container harness in [qnx/qemu/](../qnx/qemu/):

```bash
git clone https://github.com/DonnieFi/claw-nx.git
cd claw-nx/qnx/qemu
./qnx doctor
./qnx install  # First setup only, after provisioning the SDP installer and licence
./qnx boot
```

Leave the boot terminal open. In a second **host** terminal at the repository root, set the DHCP address shown by the guest. You need key-based SSH and non-interactive sudo on this disposable guest. If needed, provision the public key first with `ssh-copy-id "$guest"`.

```bash
guest=qnxuser@192.168.122.158  # example only
ssh -o BatchMode=yes "$guest" 'uname -a && pidin info && mount'
```

**Expected Output (Captured on QNX 8.0.0 Guest):**

```text
QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64
CPU:X86_64 Release:8.0.0  FreeMem:3844MB/4095MB BootTime:Nov 21 18:11:42 UTC 2026
Processes: 3, Threads: 3
Processor1: 8848946 AMD-Zen2-Ryzen-3xxx Stepping 0 3593MHz FPU
...
Processor8: 8848946 AMD-Zen2-Ryzen-3xxx Stepping 0 3593MHz FPU
ifs on / type ifs
/dev/hd0t179 on /data type qnx6
/dev/hd0t177 on /boot type qnx6
/dev/hd0t178 on /usr type qnx6
/dev/shmem on /dev/shmem type shmem
```

---

## Step 2: Inspect the QNX 8.0 Resource Manager, Pulses, and Priority Inheritance
Duration: 7:00

Open [qnx/daemon/clawx_daemon.c](../qnx/daemon/clawx_daemon.c) and note four QNX-specific patterns:

### A. Header Ordering & Channel Flags
On QNX 8.0, `<sys/iofunc.h>` must be included **before** `<sys/dispatch.h>` so `RESMGR_OCB_T` binds to `struct _iofunc_ocb`. The channel prevents client messages from changing dispatch priority with `_NTO_CHF_FIXED_PRIORITY`. It also enables `_NTO_CHF_UNBLOCK` (so interrupted clients never wedge the server) and `_NTO_CHF_DISCONNECT`:

```c
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
ctx->dpp = dispatch_create_channel(chid, DISPATCH_FLAG_NOLOCK);
```

### B. Priority-Inherited Mutexes Across Threads (`14r > 10r > 9r`)
Because `net_ingress` (`prio 10`) and `io_worker` (`prio 9`) share bounded rings with `rule_dispatch` (`prio 14`), both mutexes enable `PTHREAD_PRIO_INHERIT` ([qnx/daemon/clawx_daemon.c](../qnx/daemon/clawx_daemon.c#L280-L290)) so a medium-priority thread can never cause unbounded priority inversion:

```c
static int init_pi_mutex(pthread_mutex_t *mu) {
    pthread_mutexattr_t attr;
    int rc;
    if (pthread_mutexattr_init(&attr) != 0) {
        return pthread_mutex_init(mu, NULL);
    }
    (void)pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    rc = pthread_mutex_init(mu, &attr);
    (void)pthread_mutexattr_destroy(&attr);
    return rc;
}
```

### C. `CLOCK_MONOTONIC` Kernel Timers with `SIGEV_PULSE_PRIO_INHERIT`
Every sustain and acknowledgment deadline arms a kernel `CLOCK_MONOTONIC` timer that delivers a pulse carrying `event_id` in `sival_int`:

```c
SIGEV_PULSE_INT_INIT(
    &ev,
    ctx->coid,
    SIGEV_PULSE_PRIO_INHERIT,
    ctx->timer_pulse_codes[idx],
    (int)event_id
);
timer_create(CLOCK_MONOTONIC, &ev, &ctx->timers[idx]);
```

### D. Bounded Overload Policy (Drop Oldest Non-Urgent)
When the 32-slot inbox ring fills during a burst of background outdoor weather packets, `push_inbox_locked()` evicts the oldest **non-urgent** item (`!ctx->inbox[i].urgent`) when available. This is bounded storage, not a lossless queue.

---

## Step 3: Cross-Compile with QNX SDP 8.0 qcc and Deploy to /data
Duration: 5:00

From the host repository root, use a **dedicated, idle VM** with Python 3. Keep the boot terminal open. The [rehearsal script](../scripts/qnx-rehearsal.sh) streams build inputs into the running SDP container, builds six targets for two architectures plus the x86_64 outbox tests, deploys only the guest files and runs the matrix once. Replace the example IP. No live service credentials are needed.

```bash
scripts/qnx-rehearsal.sh "$guest" > report.json
# Set this to the exact guest directory printed on stderr, not the SDP path:
lab=/data/home/qnxuser/rehearsal.XXXXXX
```

## Step 4: Run the Built-In Overload & Monotonic Timer Self-Test
Duration: 5:00

On the QNX 8.0 guest, run `clawx_daemon_x86_64 --selftest` under `sudo` (so `resmgr_attach` registers `/dev/clawx` in the global pathname space):

```bash
ssh -o BatchMode=yes "$guest" "cd $lab && sudo -n ./daemon/build/clawx_daemon_x86_64 --selftest"
```

**Real QNX 8.0 Output:**

```text
os=QNX 8.0.0 2026/06/05-16:26:03EDT x86pc
resmgr_path=/dev/clawx
final_state=warning_1_escalated
final_classification=room_incident
eval_count=33
eval_max_us=142
timer_fires=1
dropped_inbound=5
target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT
OK: QNX 8.0 /dev/clawx IPC rule daemon selftest passed
```

**What just happened on QNX:**
1. The self-test flooded **36 non-urgent outdoor weather observations** (`CLAWX_INBOX_CAP + 4`) followed by **1 urgent hot indoor observation (`28.0°C`)** into the 32-slot inbox ring before signaling `rule_dispatch`.
2. The ring dropped **5 oldest non-urgent outdoor samples** (`dropped_inbound=5`), preserved the urgent indoor observation, evaluated 33 frames with a worst-case per-frame evaluation time of **`142–185 µs`**, and armed the `CLOCK_MONOTONIC` acknowledgment timer.
3. When the 50 ms `CLOCK_MONOTONIC` timer pulse arrived (`timer_fires=1`), `rule_dispatch` escalated deterministically to `warning_1_escalated` (`room_incident`).

---

## Step 5: Run the Tracked Stalled-Fetch & Fault-Matrix Harness on QNX 8.0
Duration: 5:00

A zero exit status covers functional scenarios. Inspect `all_within_budgets` separately and retain runs with misses. See the [repeat measurements](readiness-review.md).

Inspect the [harness](../qnx/harness/run_fault_matrix_qnx.py) result from step 3. Compare the priority snapshots before and after client traffic. Then check whether local display and ACK completed **while a telemetry POST was still waiting**. This tests a different failure from a fast HTTP 503.

```bash
python3 -c 'import json; d=json.load(open("report.json")); print(d["pidin_threads"], d["post_load_threads"], d["scenarios"][1:3], d["all_passed"], d["all_within_budgets"])'
```

**QNX 8.0 QEMU, synthetic readings, December 11 — scenario 2:**

```json
{
  "id": "2_stalled_outdoor_weather_fetch",
  "name": "Stalled outdoor weather HTTP fetch (3.0s hung socket) while 20 indoor observations evaluate",
  "passed": true,
  "samples": 20,
  "stalled_during_entire_batch": true,
  "daemon_eval_max_us": 31,
  "client_write_latency": {
    "samples": 20,
    "clock": "CLOCK_MONOTONIC",
    "unit": "us",
    "budget_us": 10000.0,
    "budget_misses": 0,
    "min_us": 140.1,
    "p50_us": 348.3,
    "p95_us": 2128.5,
    "p99_us": 2666.6,
    "max_us": 2666.6,
    "mean_us": 1077.0
  },
  "zero_llm_calls": true
}
```

### Key Takeaways from the Trace
- **Priority check:** Look for 14r (rules), two 10r threads (local output and input) and 9r (disk/HTTP). Fixed channel priority is distinct from priority inheritance on shared mutexes.
- **Stalled HTTP:** 20 indoor evaluations finished during the weather stall. In scenario 3 the simulated Buoy alert and ACK completed in 0.827 ms before the mock gateway was released. Compare your own run; this is not a Wi-Fi timing claim.
- **Honest missing-context classification:** When a stalled weather fetch times out (`quality=unavailable`), QNX classifies an indoor alert as `"classification": "unknown"` rather than inventing cooling or suppressing the room alert. When the live Downtown Halifax personal weather station (`15.5°C`) is reachable over HTTPS, a `28.5°C` indoor reading transitions to `"classification": "room_incident"`.

---

## Step 6: Try It Yourself — Interactive /dev/clawx Sandbox Challenge
Duration: 5:00

Want to poke the QNX 8.0 resource manager directly from the shell? Run this interactive challenge from the same host shell using `$guest` and `$lab` to read `/dev/clawx`, write a signed `28.5°C` `protocol/v1` observation straight into `/dev/clawx` (`_IO_WRITE`), and watch `eval_count` and `eval_max_us` update in microseconds (`_IO_READ`):

```bash
ssh -T -o BatchMode=yes "$guest" "cd $lab && sh -s" << 'EOF'
set -eu
test ! -e /dev/clawx
work=$(mktemp -d /tmp/clawx-try.XXXXXX)
sudo -n CLAWX_INDOOR_SECRET=codelab-secret CLAWX_INDOOR_KEY_ID=indoor-office \
  CLAWX_INDOOR_PEER=sensor.office.dht11 CLAWX_INDOOR_ENTITY=room.office.dht11 \
  ./daemon/build/clawx_daemon_x86_64 --bind-ip 127.0.0.1 \
  --state-dir "$work" --sensor-port 15510 >"$work/log" 2>&1 </dev/null &
child=$!
trap 'kill "$child" 2>/dev/null || true; wait "$child" || true' EXIT
sleep 1
kill -0 "$child"

echo "--- 1. BEFORE ---"
sudo cat /dev/clawx

sudo python3 -c '
import hashlib, hmac, json
msg = {
  "auth": {"key_id": "indoor-office", "mac": "", "scheme": "hmac-sha256"},
  "boot_id": "try-01", "device_id": "sensor.office.dht11", "entity_id": "room.office.dht11",
  "freshness_ttl_ms": 45000, "kind": "sensor_observation", "locality": "local_lan",
  "location_scope": "indoor", "observed_mono_ms": 1000, "observed_utc": "2026-11-21T19:55:00Z",
  "peer_id": "sensor.office.dht11", "quality": "ok",
  "readings": {"humidity_pct": 42.0, "temp_c": 28.5}, "schema_version": "1.0.0",
  "sent_mono_ms": 1000, "sent_utc": "2026-11-21T19:55:00Z", "seq": 1,
  "units": {"humidity_pct": "%RH", "temp_c": "degC"}
}
c = dict(msg); a = dict(c["auth"]); del a["mac"]; c["auth"] = a
canon = json.dumps(c, sort_keys=True, separators=(",", ":")).encode()
msg["auth"]["mac"] = hmac.new(b"codelab-secret", canon, hashlib.sha256).hexdigest()
open("/dev/clawx", "wb").write(json.dumps(msg, separators=(",", ":")).encode())
'

echo "--- 2. AFTER 28.5C WRITE (EVALUATED IN MICROSECONDS) ---"
sudo cat /dev/clawx
echo "--- 3. AFTER DEFAULT SUSTAIN ---"
sleep 16
sudo cat /dev/clawx
echo "--- 4. AFTER DEFAULT ACK WINDOW ---"
sleep 16
sudo cat /dev/clawx
EOF
```

**Observed on QNX 8.0 QEMU (December 11, synthetic sensor, real default timers):**

| Read | State | Event / revision | Evaluations |
| --- | --- | --- | ---: |
| Before input | normal | 0 / 0 | 0 |
| Immediately after input | normal | 0 / 0 | 1 |
| After 16 seconds | warning_1 | 1 / 1 | 2 |
| After another 16 seconds | warning_1_escalated | 1 / 2 | 3 |

With no outdoor sample the classification was `unknown` in both warning states. The sample TTL is 45 seconds here so it spans both 15-second windows. These are observation times, not measured timer jitter.

### Bonus Experiments to Try
1. **Compare reads 2 and 3:** Watch the kernel `CLOCK_MONOTONIC` `WARN1_SUSTAIN` timer pulse fire automatically and transition `"state"` from `"normal"` to `"warning_1"` (`"event_id": 1, "revision": 1`).
2. **Test the tamper guard:** Change `"temp_c": 28.5` to `99.9` *after* computing `msg["auth"]["mac"]` — `/dev/clawx` rejects the tampered frame with `EACCES` and `eval_count` stays unchanged.
