# Camper-van: smart hub + nodes over 10BASE-T1S

A central **hub** (touch display) talks to remote **nodes** (lights, temperature,
water tanks, HVAC) over a single-pair **10BASE-T1S** Ethernet bus using UDP/IPv4.

## Repo layout

| Path | What |
|---|---|
| `hub/zephyrproject/` | Hub firmware workspace (Zephyr, west). The app is `hub/zephyrproject/app/`. |
| `hub/pcb/`, `hub/enclosures/` | Hub hardware (placeholders) |
| `nodes/` | Node hardware and (future) firmware. See `nodes/README.md`. |
| `common/protocol/van_proto.h` | **Hub <-> node protocol, shared by both.** Plain C header. |

`zephyr/`, `modules/`, `tools/`, `bootloader/`, `.venv/`, `build*/` inside
`hub/zephyrproject/` are west-managed or generated and are git-ignored. Don't edit
the Zephyr tree; it is the Zephyr4Microchip fork pinned in `app/west.yml`.

## Hub firmware

- Board: **PIC32CX SG41 Curiosity Ultra** (`pic32cx_sg41_cult`), Cortex-M4 @ 120 MHz.
- Display: Riverdi 1024x600 **BT81x EVE** over SPI, driven by LVGL v9's `draw/eve` backend.
- Network: on-chip GMAC (RMII) + **EVB-LAN8670-RMII** T1S PHY (LAN8670 Rev C2, MDIO addr 0).
- C++17. Threads: display (`src/display/`, LVGL), network (`src/network/`, UDP),
  controls (`src/controls/`, stub). They talk through `include/events.hpp`:
  `node_update_msgq` (network -> UI), `light_cmd_msgq` (UI -> network), `ui_wake_sem`.
  **Only the display thread may call LVGL.**

### Build / flash / console (run from `hub/zephyrproject/`, venv active)

```sh
source .venv/bin/activate
west build -d build         -b pic32cx_sg41_cult app -- -DEXTRA_CONF_FILE=debug.conf  # bench build
west build -d build-release -b pic32cx_sg41_cult app                                  # van build
west flash -d build -r jlink      # always -r jlink; the board's default runner is the on-board PKoB4
tio -b 115200 /dev/ttyACM0        # console + shell (via the on-board PKoB4 USB)
```

- `app/prj.conf` = what ships. `app/debug.conf` = bench extras (shell, `net`/`mdio`
  shell commands, debug logs, `van` test command). Keep dev-only options in `debug.conf`.
- Kconfig: disable with `CONFIG_X=n`; delete a line to return to the default. Never `=0` for bools.
- VS Code: default task "west build" = bench build; "Zephyr J-Link Debug" launch uses it.

### Bench shell (debug.conf)

- `van fake hello <id>`, `van fake status <id> <temp> <on|off> [ack_seq]`: inject fake
  node packets into the hub's own UDP port. `van set <id> <on|off>`, `van nodes`.
- `net iface`, `net ping`, `net stats`, `device list`.
- PHY PLCA registers (MMD 31 via C22 regs 0x0D/0x0E): `0xCA01` CTRL0 (0x8000 = on),
  `0xCA02` CTRL1 (count<<8 | id), `0xCA03` STS (0x8000 = beacons). Read with
  `mdio write mdio 0 0x0D 0x001F`, `... 0x0E <reg>`, `... 0x0D 0x401F`, `mdio read mdio 0 0x0E`.

## Hardware gotchas (learned the hard way)

- **EVE SPI must stay on SERCOM6** (PC05/06/07): the only SERCOM that reaches those pins.
  That took over the board's I2C bus, so the MAC EEPROM nodes are deleted in the overlay
  and the hub uses fixed MAC `02:00:00:00:00:01`.
- **PC18 also resets the T1S PHY** (board routes it to the PHY header reset). EVE PD# is on
  **PB01** (J603/EXT2 pin 9) for that reason; port B is enabled in the overlay. Driving PC18
  wipes the PHY's PLCA and AN1699 config.
- Display wiring table is in `app/boards/pic32cx_sg41_cult.overlay` (SDO -> EXT2 pin 10 = PC06).
- EVE init can fail on cold power-up; `display_hardware.cpp` retries and never blocks the
  rest of the system (the EVE library busy-waits forever on a dead chip).
- The image is larger than the 448 KB MCUboot slot; fine while booting without MCUboot.

## Protocol (`common/protocol/van_proto.h` is the source of truth)

- UDP port **47000**, little-endian packed structs, 8-byte header (magic `'V'`, version 1).
- Node N: IP `192.168.10.(10+N)/24`, **PLCA ID N**, MAC `02:00:00:00:01:N`, N = 1..7 from EEPROM.
  Hub: `192.168.10.1`, PLCA ID 0 (coordinator), node count 8, TO timer 32, burst 0.
- Node: `HELLO` until `HELLO_ACK`; `STATUS` every 1 s (heartbeat; offline after ~3.5 s);
  on `SET_OUTPUT` apply it (absolute value, idempotent) and reply `STATUS` with `ack_seq`.
- Nodes must answer ARP for their own IP. Temperatures are int16 centi-degrees C.
- Changing the protocol: bump `VAN_PROTO_VERSION` or only append fields (receivers accept
  longer payloads), and update hub and nodes together.

## Nodes (planned)

- **AVR128DB48** (16 KB RAM) + FreeRTOS + **LAN865x** MAC-PHY over SPI (OA TC6).
- Stack: lwIP raw API, UDP only (uIP / hand-rolled as fallback if RAM is tight).
- Toolchain: avr-gcc (XC8 is C-only on AVR). C++ OK without STL/exceptions/RTTI.
- Bring-up order: SPI + LAN865x -> PLCA + ping -> UDP `HELLO`/`STATUS` -> hub panel goes online.

## T1S bus and PC test setup

- One twisted pair, P-P / N-N. 100 ohm termination (both jumpers) only at the two physical
  ends; open on middle nodes. Stubs <= ~10 cm.
- PC adapter: EVB-LAN8670-USB, NetworkManager profile `t1s` (192.168.10.2/24). PLCA is not
  persistent: `sudo ethtool --set-plca-cfg <if> enable on node-id 7 node-cnt 8` after each
  replug/reboot (needs a real terminal for sudo). Keep the PC off node IDs used by real nodes.
