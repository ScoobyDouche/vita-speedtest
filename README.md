# Vita Speed Test

**Version 0.0.1 alpha**

A Wi-Fi speed test for the PS Vita (HENkaku / Ensō homebrew). It measures latency,
download and upload against Cloudflare's speed test servers (speed.cloudflare.com).

## Install
1. Download `Vita_Speed_Test_v0.0.1-alpha.vpk` from
   [Releases](https://github.com/ScoobyDouche/vita-speedtest/releases).
2. Copy it to your Vita, for example over VitaShell's FTP or USB.
3. Install it with VitaShell, then launch **Vita Speed Test** from the home screen.

## Features
- **Test**: latency (best of 5, with jitter and lost pings), download and upload, with a
  live gauge and speed graphs. Choose 1 or 4 parallel connections.
- **Summary** after each test:
  - verdicts for web/YouTube, game downloads, Remote Play/streaming, online games and uploads
  - latency under load (bufferbloat) with an A-F grade
  - how long 1 GB and 3.5 GB downloads would take
  - the Cloudflare data centre you were routed to
- **Monitor**: Wi-Fi signal and latency once a second for the last 2 minutes, with lost
  pings. Walk around to find weak spots.
- **History**: every finished test is saved, with a chart of the last 30 runs. Select a
  run to show it as a QR code you can scan with your phone. The full log is at
  `ux0:data/VitaSpeedTest/history.csv`.
- **Repeat mode**: test automatically every 5, 15 or 60 minutes.
- **Units**: Mbps or MB/s.
- **Privacy mode**: hides your Wi-Fi name and location, which is useful before sharing screenshots.

## Controls
| Button | Action |
|---|---|
| L / R | switch screens (Test / Monitor / History) |
| Cross | start a test, start the monitor, or show the QR code (History) |
| Circle | cancel, stop, or stop repeating |
| Square | 1 or 4 connections (Test); hold to clear history (History) |
| Select | Mbps or MB/s |
| Left / Right | repeat interval (off / 5 / 15 / 60 min) |
| Down | privacy mode (Test); move the selection (History) |
| Up / Down | move the selection (History) |
| Triangle | exit |

PS + START takes screenshots as usual.

## Notes
- The Vita's Wi-Fi is 2.4 GHz 802.11b/g/n only. Expect results in the tens of Mbps.
- It uses plain HTTP on port 80. It needs no account or setup.
- Settings and history are stored in `ux0:data/VitaSpeedTest/`.

## Building
Needs [VitaSDK](https://vitasdk.org). Run `make` to produce `vita-speedtest.vpk`.
The version is set by `APP_VER` and `VERSION` at the top of the `Makefile`.

To regenerate the LiveArea art, run `pip install cairocffi pillow`, then
`python3 tools/make_art.py sce_sys`.

## Credits
- Font: DejaVu Sans Mono (see `assets/DejaVu-LICENSE.txt`).
- QR codes: [QR Code generator library](https://www.nayuki.io/page/qr-code-generator-library)
  by Project Nayuki (MIT).

## License
MIT. See `LICENSE`.
