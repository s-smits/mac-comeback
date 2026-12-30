# mac-comeback

Gets a hung or unreachable Mac back with nobody at its screen: it restarts itself, its FileVault disk is unlocked over SSH, its Wi-Fi returns, and if that fails you can still reach it from another Mac nearby, without a router.

It is made for a few Macs at home or in an office that work without a screen, and one Mac that stays on and looks after them.

| When | What happens | By |
| --- | --- | --- |
| A Mac hardly answers for 10 minutes | It closes the user’s programs and restarts | `hang-guard`, on that Mac |
| It is full: 95% of the programs or open files macOS allows are taken, for 10 minutes | It closes the program there is far too much of; if that does not help, the same restart | `hang-guard`, on that Mac |
| It waits at the locked FileVault disk | It gets the account password over SSH and opens the disk | `comeback.sh`, on the Mac that stays on |
| It is open, but has no network for 10 seconds | It offers its SSH from radio to radio, as AirDrop does | `near`, on every Mac |
| It has no network for 15 seconds, or outbound WAN/Tailscale stalls while online | It pauses Bluetooth (when nobody is logged in), cycles Wi-Fi with backoff (`0 -> 60 -> 180 -> 300 s`), and bounces Tailscale | `hang-guard`, `tailscale-up.sh` |
| macOS 27 keeps its audio service busy because nobody is logged in | It slows that service down until somebody logs in | `hang-guard` |
| Tailscale did not start, or stalled with `Self.Online = false` | Checked every 30 seconds locally and on demand via `--recover` / `SIGUSR1` over LAN before falling back to radio | `hang-guard`, `tailscale-up.sh`, `comeback.sh` |

In a trial with a limit of 10 minutes, a MacBook Air was back on Tailscale 67 seconds after its guard restarted it. Nobody touched it.

## What we found out

**FileVault can be opened over SSH from macOS 26.** After a restart the Mac answers SSH on the local network with `This system is locked` and takes the account password. Keys do not work there, and offering them can use up the attempts. See `man apple_ssh_and_filevault`. macOS 15 and older cannot do it.

**macOS 27 can lose 2.4 GHz after such an unlock.** One M1 MacBook Air (macOS 27.2.1, with a Bluetooth keyboard and mouse) heard no 2.4 GHz network at all after a remote unlock, while 5 GHz worked. It lasted until somebody logged in. Switching the Wi-Fi off and on did not help. Ending `bluetoothd` brought the association back, but once `bluetoothd` restarted it could jam the 2.4 GHz link back to 100% packet loss even with Bluetooth controller power at 0 and an active IP on `en0`. Pausing the fresh `bluetoothd` with `SIGSTOP` until somebody logs in keeps 2.4 GHz clean (2 to 8 ms to the router, 0% loss) and resumes Bluetooth within a second of login. An Air with macOS 26.7.5 had no such trouble.

**Starting Tailscale locally avoids waiting on LAN discovery.** The Mac app stops its tunnel when nobody is logged in. Starting `tailscale-up.sh` from `hang-guard` itself once `en*` has an address brings Tailscale up in a few seconds even if DHCP assigns a new LAN IP or mDNS is quiet; `comeback.sh` keeps calling it as a fallback.

**SSH works from radio to radio.** macOS can link two Macs directly on 5 GHz (AWDL, the link under AirDrop), without a router and with nobody logged in. `near` carries SSH over it. All 20 pairs of five Airs, with macOS 15, 26 and 27, reached each other. While a Mac looks for another one its own Wi-Fi gets a little slower: 12 ms instead of 5 ms to the router, with no lost packets.

**A full processor does not mean a hung Mac.** At load 260 without swap a Mac was 99% busy and still usable. Really hung Macs were busy, had more than 20 GB swapped out, and could hardly start a program. The guard needs all three, for every minute of the ten. A script run by launchd is no use here: it did not finish one look in 7 minutes. So the guard is one small program that stays in memory.

**A Mac can be full while it is idle.** macOS allows one user a fixed number of programs: 1,333 on an Air with 8 GB. A test that kept starting `caffeinate` most likely used them all up on two of them. They still took an SSH login, but every command, `sudo` included, ended in `exec request failed on channel 0`, for more than a day. The guard did not see it: it runs as root, for which that limit does not hold, and the processor was not busy. So it now counts the programs of each user, all programs and all open files against what macOS allows, and its log names the program there is most of. If that one kind takes half of what a user may have, the guard closes it first, three times at most, and if they come back also the program that starts them. That needs no restart, so it also works with the lid closed and on macOS 15.

**A shutdown out of memory can crash.** Two of five did, until the guard first closed the user’s programs.

**macOS 27 forgets `pmset disablesleep 1` at a restart.** The guard sets it again each time, so the Mac stays awake with its lid closed.

**The audio service of macOS 27 goes round in circles while nobody is logged in.** `audiomxd` starts a helper that refuses with `No user logged in`, takes that for a crash, and tries again at once, more than 1,000 times a second. Together with `configd`, which has to answer each time, that took about half a processor core on an M1 MacBook Air (macOS 27.2.1), for as long as nobody logged in. Starting `audiomxd` again does not help. The guard lets it run for 10 ms of every second instead, so that nothing waits for it for good, and freely as soon as somebody logs in. An Air with macOS 26.7.5 did not do this. The guard leaves the service alone while it takes less than 10% of a core.

## Install

You need, on the Mac that stays on, the Xcode Command Line Tools, and on every other Mac:

- SSH with a key, by a name that is also its Bonjour name: `ssh air-one` for `air-one.local`. Log in that way once, so that its key is known;
- `sudo` without a password for that account;
- macOS 26 or later for the unlock. The rest was tried on macOS 15, 26 and 27.

```sh
mkdir -p ~/.config/mac-comeback
cp hosts.example ~/.config/mac-comeback/hosts    # put your own Macs in it
./install.sh
./comeback.sh set air-one                        # once for every Mac; macOS asks for its password
```

Two more lines in that file change what the guards do. `minutes 20` sets another limit than 10 minutes. `keep python train.py` makes them never restart a Mac while `python` runs there with `train.py` in its arguments. Run `./install.sh` again after a change. The other limits are at the top of `src/hang-guard.c`.

Until `set` has worked for a Mac, its guard only writes down that it would have restarted it, because it would stay locked. It also restarts a Mac at most once in 12 hours. It looks at these reasons again every minute, so a Mac that still hangs is restarted once they have gone.

Leave the lid of a MacBook open a little. Locked with its lid closed it falls asleep and does not answer.

## Use

```sh
./comeback.sh in air-one            # a shell on a Mac without a network, over the radio of another one
./comeback.sh in air-one uptime     # one command
./comeback.sh forget air-one        # takes its password out again
./install.sh remove                 # takes everything off every Mac
```

| Log | On |
| --- | --- |
| `~/.local/state/mac-comeback/comeback.log` | the Mac that stays on |
| `/var/log/mac-comeback-guard.log`, `/var/log/mac-comeback-near.log` | every other Mac |

`sudo /usr/local/libexec/mac-comeback/hang-guard sample` shows how a Mac is doing now.

## Before you trust it

- **The passwords** are in the login keychain of the Mac that stays on. Every program of that account can ask for them there. They are sent only to a Mac whose key is known, and never stand in an argument or a log.
- **Unsaved work is lost** when a Mac is restarted.
- **`near` offers SSH to Macs within radio range**, only while the Mac has no network. SSH still asks for the key or the password. The installer lets this one program through the firewall.
- The radio link does not work while a Mac is still locked at FileVault. If it has no Wi-Fi at that point, only a cable helps (`cable` in the settings).
- The Bluetooth step and the slower audio service are only for a Mac where nobody is logged in.

## Test

`make test` runs the guard’s decisions on every edge, and `comeback.sh` with stand-ins for every other program. Neither touches a real Mac.
