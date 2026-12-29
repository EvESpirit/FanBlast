# FanBlast

PS5 payload that pins the cooling fan to 100% max speed while it's running and puts it back on stock auto when you stop it.

## What it does

- Talks to `/dev/icc_fan` directly (channel-0 autoservo ioctls `0xC01C8F08` / `0xC01C8F07`), keeping the rest of the 28-byte struct intact and reading it back to make sure the write took.
- Polls every second so ShellCore switching fan curves between home and games doesn't knock it back to stock (picks up whatever stock target the firmware switches to, like 86C or 91C).
- Starts at a 20C target (falls back to 25/30/35C if a firmware rejects it) and steps down toward 10C on cold boots if duty stays under ~98%, reverting to 20C if duty drops.
- Embeds a small watchdog (`FanBlast-guard.elf`) sent to local `elfldr` (`127.0.0.1:9021`) that sits on an `flock` over `/system_tmp/fanblast.lock` at 0% CPU. If you `SIGKILL` FanBlast from Payload Manager or it crashes, the lock drops, the guard restores stock fan control, notifies you, and exits.
- Logs temps and fan duty to `/system_tmp/fanblast.log` (caps at 64 KB).

## Build

Needs [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) and `xxd`. If you're targeting 14.23+, build the SDK from `master` (older releases stopped at 14.22).

```bash
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make
```

This compiles `fanblast_guard.elf`, turns it into `guard_blob.h`, and links a single `FanBlast.elf`.

## Usage

Send `FanBlast.elf` to `elfldr` on port `9021` or launch it from Payload Manager.

To stop it and restore stock auto fan control, kill `FanBlast.elf` in Payload Manager (or touch `/system_tmp/fanblast.stop`). You should get a notification once the stock target is back.

## Credits

Built with [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk). The `/dev/icc_fan` ioctl layout and the `flock` guard idea are based on [drakmor/fan_target](https://github.com/drakmor/fan_target) and [MiladRTX/Breeze](https://github.com/MiladRTX/Breeze).
