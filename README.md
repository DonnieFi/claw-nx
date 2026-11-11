# claw-nx

[![Stars](https://img.shields.io/github/stars/DonnieFi/claw-nx?style=flat-square&logo=github)](https://github.com/DonnieFi/claw-nx/stargazers)
[![Forks](https://img.shields.io/github/forks/DonnieFi/claw-nx?style=flat-square&logo=github)](https://github.com/DonnieFi/claw-nx/network/members)
[![Issues](https://img.shields.io/github/issues/DonnieFi/claw-nx?style=flat-square)](https://github.com/DonnieFi/claw-nx/issues)
[![License](https://img.shields.io/github/license/DonnieFi/claw-nx?style=flat-square)](https://github.com/DonnieFi/claw-nx)
[![Hackathon](https://img.shields.io/badge/QNX%20Global%20Hackathon-2026-FF443A?style=flat-square)](https://qnx.devpost.com/)
[![OpenClaw](https://img.shields.io/badge/OpenClaw-family-FF443A?style=flat-square)](https://github.com/openclaw/openclaw)
[![QNX](https://img.shields.io/badge/QNX-8.0-black?style=flat-square)](https://www.qnx.com/)
[![ESP32](https://img.shields.io/badge/ESP32-Claw%20Buoy-blue?style=flat-square)](https://github.com/DonnieFi/claw-buoy)
[![Raspberry Pi](https://img.shields.io/badge/Raspberry%20Pi-4-C51A4A?style=flat-square&logo=raspberry-pi)](https://www.raspberrypi.com/)

**QNX turns non-native microcontrollers and ESP-class devices into participants in the OpenClaw ecosystem.**

OpenClaw is the flexible agent layer. Most of the interesting physical nodes (ESP32 Claw Buoy, ESP8266 modules, simple sensor boards) are not native OpenClaw citizens. QNX on the Pi sits in the middle as the real-time fabric: it talks directly to those microcontrollers over UART/GPIO, handles sensor timing and local logging with hard guarantees, and can force safe states or overrides without waiting for the agent. When OpenClaw is available it can still see the data and drive higher-level behavior; when it isn’t, QNX keeps the system continuous.

![claw-nx banner](banner.png)

## QNX Global Hackathon 2026

Entry for the [QNX Global Hackathon: The power to shape the world](https://qnx.devpost.com/).

- **Deadline**: December 15, 2026, 2:00 pm EST
- **Platform**: QNX SDP 8.0 (QNX Everywhere), free for non-commercial use
- **Prize pool**: $50,000 across categories

### Categories (streams)

- Robotics & Medical — real-time applications where timing, safety, or reliability is critical
- Automotive & Mobility — software-defined vehicle and other mobility applications
- Low-level Software — board support components or device drivers (QNX DDK)
- Developer Tooling & Host Tools — tools that make building for QNX easier
- Open-Source Contribution & Ports — porting existing open-source projects or contributing upstream

claw-nx targets the Robotics & Medical and Low-level Software streams by giving OpenClaw a deterministic real-time foundation and a bridge for non-native microcontroller nodes.

## Layers

![layers](layers.png)

| Layer | Owns | Depends on |
|-------|------|------------|
| OpenClaw | Adaptive reasoning, external data, screen suggestions | Network + LLM (optional) |
| QNX | Sensor timing, local log, fault/override decisions | Nothing external |
| ESP (Claw Buoy or 8266) | Physical UI and sensors | UART or Wi-Fi to the layers above |

## Data flow

![dataflow](dataflow.png)

DHT11 → QNX (log + decide) →  
- Deterministic path: screen / LED (no tokens, continuity)  
- Bridge path: UART → ESP8266 → OpenClaw (when available)

## Scenarios

![scenarios](scenarios.png)

1. **Normal** — sensor → QNX → OpenClaw → screen  
2. **Fault** — QNX asserts immediately and forces safe state  
3. **Agent offline** — QNX continues alone; bridge goes quiet  
4. **Bridge** — ESP8266 (not a native OpenClaw node) still participates via QNX

## Hardware

- Raspberry Pi 4 (2 GB+ supported; 1 GB not officially supported) running QNX Everywhere QSTI, headless  
- DHT11 on GPIO  
- ESP8266 as UART bridge  
- Claw Buoy (ESP32 + screen) as the native OpenClaw node  

Local tree: `/mnt/adata/opt/claw-nx`  
Work tracked with Beads.

## Status

Early scaffolding for the QNX Global Hackathon.
