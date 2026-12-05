# Target Connection (QNX 8.0)

This file records the live QNX 8.0 target and image-specific facts verified for `claw-nx` (`claw-nx-pxl.2` and `claw-nx-pxl.24`), using **key-based SSH only** (never commit passwords or tokens).

## Connecting

```bash
ssh -o BatchMode=yes qnxuser@192.168.122.158
```

- **User:** `qnxuser` (passwordless `sudo` configured for `ALL`, including `/usr/bin/shutdown -S reboot`)
- **Host:** `192.168.122.158` (`vtnet0` on `virbr0` `192.168.122.1/24` inside `qnx/qemu/` Ubuntu 24.04 container)
- **Port:** `22`
- **Authentication:** Ed25519 / RSA SSH public key (`~/.ssh/authorized_keys` on `/data/home/qnxuser/.ssh/authorized_keys`); non-interactive `BatchMode=yes` verified.
- **Target launcher:** `cd qnx/qemu && ./qnx doctor && ./qnx boot` (`mkqnximage --run` headless in container `claw-nx-qnx-qnx-1`).

## On-Target & Reference Paths

- **On-target `claw-nx` runtime directory:** `/data/home/qnxuser/clawx` (on durable `qnx6` partition `/dev/hd0t179`)
  - Native IPC/timer probe: `/data/home/qnxuser/clawx/probe/build/clawx_ipc_probe_x86_64`
  - Unified `/dev/clawx` resmgr IPC rule daemon: `/data/home/qnxuser/clawx/daemon/build/clawx_daemon_x86_64`
  - UDP sensor ingress: `/data/home/qnxuser/clawx/ingress/build/clawx_sensor_ingress_x86_64`
  - Multi-Buoy UDP coordinator: `/data/home/qnxuser/clawx/buoy/build/clawx_buoy_coord_x86_64`
  - Local LAN light adapter: `/data/home/qnxuser/clawx/light/build/clawx_light_adapter_x86_64`
  - Durable `qnx6` outbox test suite: `/data/home/qnxuser/clawx/outbox/build/test_outbox_x86_64`
  - Low-priority Ambient Weather ingress: `/data/home/qnxuser/clawx/weather_ingress.py`
- **On-target sample projects:** `/data/home/qnxuser/projects` (`Maelstrom`, `python_graphviz`, `python_numpy`, `simple-terminal`) and `/data/home/qnxuser/repos`
- **Host read-only reference checkouts:** `/mnt/adata/opt/qnx-src/{agent-skills,aports,codelabs,epoll,mp}`

## QNX Agent Skills Pack (`claw-nx-pxl.24`)

Reference clone at `/mnt/adata/opt/qnx-src/agent-skills` with router + 6 specialist skills:
1. `qnx-porting` (**router** — always load first)
2. `qnx-platform-facts`
3. `alpine-qnx-porting`
4. `qnx-apk-packaging`
5. `aports-patch-creation`
6. `qnx-port-reporting`
7. `skill-authoring`

## Verified Image-Specific Facts (`2026-11-21`)

- **Architecture & OS identification (`uname -a`, `pidin info`):**
  - `uname -a` -> `QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64`
  - `pidin info` -> `CPU:X86_64 Release:8.0.0 FreeMem:3844MB/4095MB`, 8 vCPUs (`AMD-Zen2-Ryzen-3xxx`).
  - Scheduling caveat: QEMU guest runs under Linux host virtual-CPU scheduling (`target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`).
- **Filesystems (`mount`, `df -h`):**
  - `/dev/hd0t179 on /data type qnx6` (`32G`, `30G` free) — real `qnx6` disk filesystem supporting atomic `tmp -> fsync -> rename` durability across process restart and full OS reboot (`shutdown -S reboot`).
  - `/dev/hd0t177 on /boot type qnx6` (`825M`), `/dev/hd0t178 on /usr type qnx6` (`14G`), `ifs on / type ifs` (`17M`).
- **Python & utilities (`which python3`, `python3 --version`):**
  - `/system/bin/python3` is **Python 3.14.0** with working `ssl`, `urllib.request`, `socket`, `hashlib`, `hmac`, and `json`.
  - Note: `date` is not in default `/usr/bin` PATH on this QSTI image; use `/system/bin/python3 -c 'import time; print(time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()))'` for UTC timestamps.
  - Process termination uses QNX `slay -f <name>` (or `kill -TERM <pid>`).
- **Networking (`ifconfig`, `ping`):**
  - `vtnet0`: `192.168.122.158/24`
  - Host gateway `192.168.122.1` reachable (`0.379 ms` RTT).
  - Home LAN physical Claw Buoy `192.168.1.190` reachable directly from QNX guest (`25.653 ms` RTT).
  - External HTTPS (`rt.ambientweather.net`, `104.26.6.76:443`) reachable from QNX guest (`weather_ingress.py --once` fetched live Downtown Halifax `15.5°C` and delivered 771-byte signed `protocol/v1` UDP packet to `clawx_daemon_x86_64`).
- **Resource manager privileges (`resmgr_attach`):**
  - Attaching `/dev/clawx` globally in the pathname space requires root (`sudo /data/home/qnxuser/clawx/daemon/build/clawx_daemon_x86_64`); unprivileged runs fall back to `RESMGR_FLAG_ATTACH_LOCAL`.
