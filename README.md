# Controller Utils

Adds support for tracking the 2026 Steam Controller on Steam Frame over Bluetooth.
It uses the Frame's cameras to track the controller's IR LED and the
controller's motion sensors to follow its movement.

The app displays a 3D controller model in VR. You can navigate Steam's UI with a
laser pointer or touchpad cursor, and type with both touchpads. Steam Controller
tracking also works while Frame's own controllers are being tracked.

![Controller Utils running on Steam Frame](docs/controller-utils.png)

Tracking relies on a single IR LED. It can become unstable or drift when the LED
is hidden from the headset's cameras. Position tracking recovers when you hold
the controller with the LED visible to the headset again.

The app supports SteamOS stable and beta. SteamOS and SteamVR updates can break
tracking and require an app update. I'll try to maintain this at least until
Valve releases official tracking support for the Steam Controller.

The app is experimental.

## Install

Open a terminal on Frame and run:

```sh
curl -fsSL https://raw.githubusercontent.com/kallupx/controller-utils/main/packaging/bootstrap.py | python3 -
```

The script detects your SteamOS channel, downloads the latest release, verifies
it and installs the app.
Installation asks for confirmation and may ask for your password, then briefly
restarts Steam and SteamVR. Set a password with `passwd` first if you haven't already.

Open Controller Utils from Frame's app drawer (+). Pair your gamepad with Frame,
leave Enable tracking on and follow the headset prompts.

The app starts with SteamVR after its first launch. Change this in App settings.

## Troubleshooting tracking

If v0.3.0 stays at **Palm + LED** with the LED visible in passthrough, try
**SteamVR Settings → Camera → Anti-Flicker → 50Hz**. The released v0.3.0 misses
the images it needs to see your hands when Frame uses 60Hz camera timing.
After installing v0.3.1, you can restore your usual Anti-Flicker setting.

If tracking shows **Resource temporarily unavailable** or **timed out**, put
Frame on, wait for its own tracking to wake up and leave the gamepad connected.
If the error persists while wearing Frame, restart SteamVR. For a bug report,
include the SteamOS channel, Anti-Flicker setting, and the time the error appeared.
You can read the SteamVR log for the current boot in Konsole with
`journalctl --user -b -u steamvr.service --since '10 minutes ago'`.

If the error appeared in Konsole **during installation**, check the `Setup log`
path printed by the install command. If another setup is running, let it finish
before starting one again.

## Debug logs

Turn on **Debug logging** in the **App** tab, reproduce the issue, then turn
logging off. Attach the `controller-utils-debug-*.txt` file from **Downloads**
to your bug report.

## Controls

| Input | Action |
| --- | --- |
| R4 | Toggle UI control with the SteamVR dashboard open |
| Right pad | Move the cursor, release to return to the laser |
| Right trigger, right pad press, or R1 | Click |
| Left trigger, left pad press, or right stick click | Right-click |
| B | Back |
| Right stick or left pad | Scroll |
| View + Menu, hold 1 second then release | Realign heading |
| View + Menu, hold 5 seconds | Restart tracking |
| Steam + X | Open the keyboard |
| Steam, tap | Open or close the dashboard |
| Steam + R1 | Take a screenshot |
| Steam + L1 | Switch between the Frame and Arcturus passthrough cameras |
| Steam, hold 1 second then release | Recenter the view |
| Steam, double press | Toggle passthrough |

Open **Bindings** to change a shortcut, add an alternate, clear a slot or restore
defaults. Hold the buttons together to capture a chord. Each shortcut slot can
use Press, Double tap, or Hold. A new Hold fires when you release after one
second. Reset restores the original timing, including the five-second tracking
restart. Click, right-click, and Back keep their normal press and release
behavior. Custom button shortcuts are active in the dashboard so controller
buttons stay available to games.
The Steam Shortcuts switch in **Controls** gates screenshot, camera switching,
recenter and passthrough. Steam tap and the keyboard shortcut still work with
the switch off. Camera switching requires an attached Arcturus Vision Camera
and Camera Control from its app.

With UI control on, look at the keyboard and touch either pad to type. Both pads
control the typing cursors. Typing stays active while you look away. Release both
pads to aim again.

## Updates and removal

Enable **Automatic updates** in App settings to download signed updates and
install them while the Frame is idle. To update manually, select
**Check for updates**, then **Install update** when it appears. If an older
version can't update in the app, run the install command above.

To uninstall, choose **Exit app**, then run:

```sh
curl -fsSL https://raw.githubusercontent.com/kallupx/controller-utils/main/packaging/bootstrap.py | python3 - --uninstall
```

Removal asks for administrator access. Updates and removal keep settings and
per-controller calibration in `~/.local/share/controller-utils/app-data`.

For installations using the old `controllertracking` directory, uninstall with
`~/.local/share/controllertracking/app/uninstall.sh`.

## Build

The [CI workflow](.github/workflows/checks.yml) lists the required compilers,
libraries and tools. With those installed:

```sh
python3 -m venv .venv
.venv/bin/pip install -r requirements-dev.txt
export PATH="$PWD/.venv/bin:$PATH"
make -j4 all
make check-format
make check
make -j4 check-sanitize
```

Desktop builds support automated tests. Headset binaries require ARM64 and
Frame-compatible system libraries.

## License

Code is [MIT licensed](LICENSE). The bundled Valve controller model is
CC BY-NC-SA 4.0, so the complete bundle has noncommercial artwork restrictions.
Textures are CC BY 4.0 and the Kenney icon is CC0. See [artwork credits](assets/README.md)
and the [OpenVR license](third_party/openvr/LICENSE).

This project is not affiliated with Valve.
