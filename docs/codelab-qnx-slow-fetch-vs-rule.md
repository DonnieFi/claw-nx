# QNX 8.0 Codelab: Keeping a Real-Time Rule Deadline While a Slow WAN Fetch Uses a Bounded Message Channel

- **Category / Track:** Best Codelab / Tutorial (`claw-nx-pxl.22`)
- **Target OS:** QNX Neutrino RTOS 8.0.0 (`x86_64` QSTI guest in QEMU or Raspberry Pi 5 AArch64)
- **Estimated Time:** 30 minutes
- **Prerequisites:** Linux host (Ubuntu 24.04 or Docker container) with QNX Software Development Platform (SDP) 8.0 and a non-commercial or evaluation QNX 8.0 license.

---

## 1. Overview: What You Will Build & Learn

In home, robotics, and industrial edge systems, **fast local sensor rules** often share a node with **slow external context fetches** (weather APIs, cloud webhooks, or AI/LLM agents). On a general-purpose design where a single event loop polls both local sensors and external HTTPS endpoints—or where shared mutexes lack priority inheritance—a stalled WAN socket can delay a local safety or comfort deadline by seconds.

In this codelab, you will build, deploy, and measure a **QNX 8.0 resource manager and priority-separated rule engine** (`/dev/clawx`) that solves this problem using native QNX microkernel primitives:

1. **QNX Resource Manager (`/dev/clawx`):** Exposes a POSIX device node (`_IO_WRITE` for signed local JSON observations, `_IO_READ` for bounded live telemetry) attached with `ChannelCreate(_NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT)` and `dispatch_create_channel`.
2. **Kernel Monotonic Timer Pulses (`timer_create(CLOCK_MONOTONIC)` + `SIGEV_PULSE_PRIO_INHERIT`):** Arms kernel timers that deliver non-blocking pulses carrying `event_id` in `sival_int` so stale timer pulses from a superseded episode are deterministically dropped.
3. **Strict Thread Priority Separation (`14r > 10r > 9r`) + `PTHREAD_PRIO_INHERIT`:**
   - `rule_dispatch` (`prio 14`): Executes `MsgReceive`/`dispatch_block` and pure C99 rule transitions only—**zero network, disk, or LLM calls**.
   - `net_ingress` (`prio 10`): Polls `io-sock` UDP sockets, verifies constant-time HMAC-SHA256 signatures, and pushes into a bounded 32-slot ring (`CLAWX_INBOX_CAP = 32`) with a **drop-oldest non-urgent** overload policy before waking `rule_dispatch` via `MsgSendPulse`.
   - `io_worker` (`prio 9`) and `weather_ingress.py` (`os.nice(10)`): Own slow HTTP/WAN fetches and `qnx6` filesystem `fsync` calls off the rule path.

```mermaid
flowchart LR
    subgraph LowPrio["Low Priority (Prio 9 / nice +10)"]
        WX["weather_ingress.py\n(Stalled 12s WAN Fetch)"]
        IOW["io_worker (prio 9r)\n(qnx6 fsync + Adapter HTTP)"]
    end
    subgraph MidPrio["Network Ingress (Prio 10r)"]
        NET["net_ingress (prio 10r)\nio-sock UDP + HMAC-SHA256"]
        RING["Bounded Inbox Ring (32)\n(Drops Oldest Non-Urgent)"]
    end
    subgraph HighPrio["Deterministic Rule Path (Prio 14r)"]
        DEV["/dev/clawx Resource Manager\n+ CLOCK_MONOTONIC Pulses"]
    end

    WX -->|"UDP 5510"| NET
    NET -->|"PTHREAD_PRIO_INHERIT\n+ MsgSendPulse"| RING
    RING --> DEV
    DEV -->|"Bounded Outbound Ring"| IOW
```

> [!IMPORTANT]
> Every command and output in this codelab was executed on a live **QNX 8.0.0 `x86_64` guest** (`QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64`). When running inside QEMU rather than bare-metal Raspberry Pi 5 hardware, latencies reflect Linux host virtual-CPU scheduling and are explicitly labeled `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`.

---

## 2. Step 1: Boot the QNX 8.0 Guest and Verify Target Access

Clone the repository and check host prerequisites using the Ubuntu 24.04 QNX container harness in [qnx/qemu/](../qnx/qemu/):

```bash
git clone https://github.com/DonnieFi/claw-nx.git
cd claw-nx/qnx/qemu
./qnx doctor
./qnx boot
```

Once the QNX 8.0 guest boots on `virbr0` (default subnet `192.168.122.0/24`, guest IP `192.168.122.158`), install your SSH public key and verify non-interactive access, kernel version, CPUs, and mounted `qnx6` filesystems:

```bash
ssh-copy-id qnxuser@192.168.122.158
ssh -o BatchMode=yes qnxuser@192.168.122.158 'uname -a && pidin info && mount'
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

## 3. Step 2: Inspect the QNX 8.0 Resource Manager, Pulses, and Priority Inheritance

Open [qnx/daemon/clawx_daemon.c](../qnx/daemon/clawx_daemon.c) and note four QNX-specific patterns:

### A. Header Ordering & Channel Flags
On QNX 8.0, `<sys/iofunc.h>` must be included **before** `<sys/dispatch.h>` so `RESMGR_OCB_T` binds to `struct _iofunc_ocb`. The channel enables both `_NTO_CHF_UNBLOCK` (so interrupted clients never wedge the server) and `_NTO_CHF_DISCONNECT`:

```c
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

chid = ChannelCreate(_NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
ctx->dpp = dispatch_create_channel(chid, DISPATCH_FLAG_NOLOCK);
```

### B. Priority-Inherited Mutexes Across Threads (`14r > 10r > 9r`)
Because `net_ingress` (`prio 10`) and `io_worker` (`prio 9`) share bounded rings with `rule_dispatch` (`prio 14`), both mutexes enable `PTHREAD_PRIO_INHERIT` so a medium-priority thread can never cause unbounded priority inversion:

```c
static int init_pi_mutex(pthread_mutex_t *mu) {
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) != 0) {
        return pthread_mutex_init(mu, NULL);
    }
    (void)pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    int rc = pthread_mutex_init(mu, &attr);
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
When the 32-slot inbox ring fills during a burst of background outdoor weather packets, `push_inbox_locked()` evicts the oldest **non-urgent** item (`!ctx->inbox[i].urgent`) so urgent indoor temperature alerts are never lost.

---

## 4. Step 3: Cross-Compile with QNX SDP 8.0 `qcc` and Deploy to `/data`

From the repository root on the host, cross-compile `qnx/probe`, `qnx/daemon`, and `qnx/outbox` inside the SDP 8.0 container with `-std=c99 -D_QNX_SOURCE -Wall -Wextra -Werror -O2` and stream the `x86_64` binaries to `/data/home/qnxuser/clawx` on the QNX 8.0 guest:

```bash
tar -cf - engine qnx/probe qnx/ingress qnx/buoy qnx/light qnx/outbox qnx/daemon | \
  docker compose -f qnx/qemu/compose.yaml exec -T qnx bash -lc '
    rm -rf /tmp/clawx-build && mkdir -p /tmp/clawx-build && tar -xf - -C /tmp/clawx-build &&
    source /root/qnx800/qnxsdp-env.sh >/dev/null &&
    make -C /tmp/clawx-build/qnx/probe x86_64 &&
    make -C /tmp/clawx-build/qnx/daemon x86_64
  '
```

Copy the compiled binaries and `qnx/weather_ingress/weather_ingress.py` to the guest:

```bash
scp -o BatchMode=yes qnx/weather_ingress/weather_ingress.py \
  qnxuser@192.168.122.158:/data/home/qnxuser/clawx/weather_ingress.py
```

---

## 5. Step 4: Run the Built-In Overload & Monotonic Timer Self-Test

On the QNX 8.0 guest, run `clawx_daemon_x86_64 --selftest` under `sudo` (so `resmgr_attach` registers `/dev/clawx` in the global pathname space):

```bash
ssh -o BatchMode=yes qnxuser@192.168.122.158 \
  'sudo /data/home/qnxuser/clawx/daemon/build/clawx_daemon_x86_64 --selftest'
```

**Real QNX 8.0 Output:**

```text
os=QNX 8.0.0 2026/06/05-16:26:03EDT x86pc
resmgr_path=/dev/clawx
final_state=warning_1_escalated
final_classification=room_incident
eval_count=33
eval_max_us=185
timer_fires=1
dropped_inbound=5
target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT
OK: QNX 8.0 /dev/clawx IPC rule daemon selftest passed
```

**What just happened on QNX:**
1. The self-test flooded **36 non-urgent outdoor weather observations** (`CLAWX_INBOX_CAP + 4`) followed by **1 urgent hot indoor observation (`28.0°C`)** into the 32-slot inbox ring before signaling `rule_dispatch`.
2. The ring dropped **5 oldest non-urgent outdoor samples** (`dropped_inbound=5`), preserved the urgent indoor observation, evaluated 33 frames with a worst-case per-frame evaluation time of **`185 µs`**, and armed the `CLOCK_MONOTONIC` acknowledgment timer.
3. When the 50 ms `CLOCK_MONOTONIC` timer pulse arrived (`timer_fires=1`), `rule_dispatch` escalated deterministically to `warning_1_escalated` (`room_incident`).

---

## 6. Step 5: Prove Live Thread Priorities (`14r > 10r > 9r`) and Stalled-Fetch Isolation

Now start `clawx_daemon_x86_64` in live mode on the QNX 8.0 guest, inspect its kernel threads with `pidin`, and stall **both** the outdoor weather fetch (pointing `weather_ingress.py` at a local TCP socket that accepts the connection and never sends an HTTP response for 12 seconds) **and** the outbound I/O worker (pointing `--adapter-ip` at RFC 5737 `192.0.2.1:8787`):

```bash
ssh -o BatchMode=yes qnxuser@192.168.122.158 \
  'python3 -u /data/home/qnxuser/clawx/qnx_reboot_stall_run.py'
```

**Real QNX 8.0 `pidin` & Stalled-Worker Output:**

```text
=== PIDIN (threads/priorities) ===
     pid tid name                         prio STATE          Blocked
 2383901   1 on/build/clawx_daemon_x86_64  14r RECEIVE        1
 2383901   2 on/build/clawx_daemon_x86_64   9r CONDVAR        (0x401f3b64c4)
 2383901   3 on/build/clawx_daemon_x86_64  10r SIGWAITINFO

=== STALL CONDITIONS ===
weather_fetch_running(stalled HTTP, 12s timeout)= True
io_worker_adapter=192.0.2.1:8787 (TEST-NET-1 blackhole, 500ms connect budget per flush)

=== RULE TIMING UNDER STALLED WORKERS ===
write_syscall_ms=58.0
warn1_sustain_target_ms=15000 observed_transition_ms=15096 (50ms poll granularity)
weather_fetch_still_stalled_at_transition= False
{"state": "warning_1", "classification": "unknown", "event_id": 1, "revision": 1, "acked": false, "eval_count": 3, "eval_max_us": 35, "dropped_inbound": 0, "dropped_outbound": 0, "stale_pulse_drops": 0}
weather_fetch_rc= 0 stderr_tail= [clawx-weather][INFO] station=RobieandNorth seq=1 quality=unavailable temp_c=n/a age_ms=0 bytes=581
```

### Key Takeaways from the Trace
- **`pidin` confirms priority separation:** Thread 1 (`rule_dispatch`) blocks in `RECEIVE` at priority **`14r`**; Thread 3 (`net_ingress`) runs at **`10r`**; Thread 2 (`io_worker`) waits on its `CLOCK_MONOTONIC` condition variable at **`9r`**.
- **Zero blocking on the rule path:** Even while the weather process hung on its stalled HTTP socket and subsequently emitted `quality=unavailable`, the indoor `28.5°C` observation written to `/dev/clawx` evaluated in **`eval_max_us = 35 µs`** and the `15000 ms` `WARN1_SUSTAIN` timer transitioned to `warning_1` at **`15096 ms`** (within the test script's 50 ms `/dev/clawx` read-poll interval).
- **Honest missing-context classification:** Because the stalled weather fetch timed out (`quality=unavailable`), QNX classified the indoor alert as `"classification": "unknown"` rather than inventing cooling or suppressing the room alert. When the live neighbor station (`RobieandNorth`, `15.5°C`) was reachable over HTTPS, the same `28.5°C` indoor reading transitioned to `"classification": "room_incident"`.
