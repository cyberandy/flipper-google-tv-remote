# Google TV Remote for Flipper Zero

A Flipper Zero remote for **Chromecast with Google TV** (voice remote G9N9N) and similar Google TV devices, with **Epson projector power** over infrared.

Google TV is controlled over Bluetooth HID, so no line of sight is needed. The projector's On/Off uses the Flipper's own IR transmitter, the same way the Google remote's IR blaster does.

Runs on the official Flipper Zero firmware. Built against firmware **1.4.3 / API 87.1**.

Independent project, not affiliated with Google, Epson or Flipper Devices.

## Install and pair

1. Build it (see below) or download `google_tv_remote.fap` from the GitHub Actions artifacts.
2. Copy it to `SD Card/apps/Bluetooth/` with qFlipper.
3. On the Flipper, open **Apps > Bluetooth > Google TV**.
4. On Google TV, open **Settings > Remotes & Accessories > Pair remote or accessory** and choose `GTV <your Flipper name>`.
5. Confirm the pairing code if asked.

**Bluetooth must be on** in the Flipper's Settings > Bluetooth, or the Flipper will not advertise. On the Chromecast pairing screen, ignore the "hold Back and Home" hint, which is for Google's own remote. The Flipper appears in the list of found devices on that same screen.

The app has its own Bluetooth address and pairing, separate from the official Bluetooth Remote app. Google TV can be paired with both and shows them as two devices.

**Updating from an older version:** pair once more. Older versions used the pairing of the official Bluetooth Remote app. You can keep that one (`Control <your Flipper name>`) to use its keyboard and mouse on the TV, or remove it.

## Custom Bluetooth name

By default the Flipper shows up as `GTV <flipper name>`. To use another name, put one line of up to 16 characters in `SD Card/apps_data/google_tv_remote/name.txt`, for example `AndyFlip`. The Bluetooth address stays the same, so an existing pairing keeps working. Google TV may show the old name until you pair again.

## Controls

| Flipper button | Action |
| --- | --- |
| Arrows | D-pad, down on the TV for as long as you hold them |
| OK | Select; hold for a long press |
| Back | Back |
| Hold Back | Actions menu |
| Hold Back in the menu | Exit app |

Arrows and OK are sent as real key-down and key-up reports, so Android handles key repeat and long presses as it does with Google's own remote. Browsers with an on-screen cursor need this: their cursor speeds up only while an arrow stays down, and a long press of OK opens their scroll mode or cursor menu.

Actions menu:

| Item | Sent as |
| --- | --- |
| Home | BLE HID consumer AC Home |
| Volume + / - | BLE HID consumer volume; Left/Right in the menu also adjusts volume |
| Mute | BLE HID consumer mute |
| Play / Pause | BLE HID consumer play/pause |
| Search / Assistant | BLE HID consumer AC Search. Opens search; there is no microphone |
| Projector on (IR) | Epson power, NECext `83 55` / `90 6F` |
| Projector off (IR) | Epson power twice, 1.5 s apart, to answer the projector's "Power off?" prompt |
| Google TV power | BLE HID consumer power |
| Back to remote | Closes the menu |
| Exit app | Closes the app |

The projector actions work even when Bluetooth is not connected.

## Mapping to the Google remote

| Google remote button | Flipper app |
| --- | --- |
| D-pad, select | Arrows, OK (consumer Menu Pick, which Android maps to `DPAD_CENTER`) |
| Hold select | Hold OK |
| Back, Home | Back, menu Home |
| Assistant | menu Search / Assistant |
| Mute, side volume | menu Mute, Volume, or Left/Right in the menu |
| Power (projector) | menu Projector on / Projector off (IR) |
| YouTube, Netflix, Input | **Not supported**, see below |

## Why Google TV can see the Flipper

Google TV only lists Bluetooth accessories whose device class is a keyboard, remote or similar. For Bluetooth LE devices, Android reads that class from the Appearance field of the advertisement. The stock Flipper HID advertisement has no Appearance field, so Google TV silently hides it. This is why the built-in Bluetooth Remote app does not show up on a Chromecast.

This app starts the firmware's extra beacon from the same Bluetooth address, advertising Appearance = keyboard. The beacon runs only while the app waits for a connection.

## Why videos keep playing

When a full keyboard connects or disconnects, Android restarts every app that is not prepared for it, and a video on a web page starts from the beginning. Android calls a device a full keyboard if it has a Q key. The firmware's HID profile announces all keys and a mouse, so this app brings its own key list with only the arrows and media keys.

The official Bluetooth Remote app still announces everything, so opening or closing that one can restart a video.

## Tested with

Tested on 26 September 2026 with a Flipper Zero on official firmware 1.4.3, a Chromecast with Google TV (HD) and an Epson projector.

| Feature | Result |
| --- | --- |
| Pairing with the Chromecast, including the code confirmation | Works |
| Automatic reconnect after restarting or updating the app | Works |
| D-pad and select | Works |
| Holding arrows to scroll and holding OK for scroll mode in a TV browser (24 December 2026, firmware 1.5.1) | Works |
| Video in a TV browser keeps playing when the app opens or closes (25 December 2026, firmware 1.5.1) | Works |
| Paired next to the official Bluetooth Remote app on the same TV (25 December 2026, firmware 1.5.1) | Works |
| Projector on and Projector off over infrared | Works |
| Home, volume, mute, play/pause, search, Google TV power | Not yet confirmed |

## Limitations

**YouTube, Netflix and Input buttons are not implemented.** The Google remote sends consumer codes `0x0C0077`, `0x0C0078` and `0x0C01BB` for these. Android only maps them in its key layout for Google's own remote (`Vendor_0957_Product_0001.kl`). The Flipper SDK does not let an app change its Bluetooth vendor and product ID, so Google TV would ignore these codes from the Flipper.

**Other Epson models** may use a different power code. The firmware's projector library also lists NECext `81 03` / `F0 0F` for some Epson projectors. Change `EPSON_IR_ADDRESS` and `EPSON_IR_COMMAND` in `google_tv_remote.c` if yours does not respond.

**Volume** goes to Google TV, which forwards it to the projector or sound system only if HDMI-CEC or the remote's IR setup is configured there.

## Build

```sh
pipx install ufbt
ufbt update --branch=1.4.3
ufbt            # builds dist/google_tv_remote.fap
ufbt launch     # installs and runs it on a USB-connected Flipper (close qFlipper first)
```

## Credits and license

Special thanks to **G50 SEOktoberfest**, who gifted me my first Flipper Zero and made this project possible.

The Bluetooth setup and app structure are adapted from [flipper-apple-tv-remote](https://github.com/KronenbergBN/flipper-apple-tv-remote) by Hanns Kronenberg, which is GPL-3.0-only. This project is therefore also GPL-3.0-only. See [LICENSE](LICENSE).

Epson IR codes come from the official firmware's `projector.ir` library.
