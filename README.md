# pi-clock

A full-screen, border-less, cursor-less clock that draws straight to X11 (Xlib + Xft).
It replaces Chromium + clocktab.com on the Pi: no browser, no window manager.
It also turns off the X screen saver and DPMS so the screen stays on.

## Build and install (on the Pi)

    sudo apt-get install --no-install-recommends build-essential pkg-config libx11-dev libxft-dev libxext-dev
    make
    sudo install -D -o clock -g clock -m 755 pi-clock /home/clock/bin/pi-clock

(Run as `clock` itself, `make install` puts it in `~/bin`. Set `BINDIR=...` to put it somewhere else.)

The default font is ABeeZee (the one the clocktab preset used), installed for the `clock` user only:

    sudo -u clock mkdir -p /home/clock/.local/share/fonts/abeezee
    cd /home/clock/.local/share/fonts/abeezee
    sudo -u clock curl -fsSLO https://github.com/google/fonts/raw/main/ofl/abeezee/ABeeZee-Regular.ttf
    sudo -u clock fc-cache -f

## Session

`nodm` auto-logs in the `clock` user and runs `~clock/.xsession`. Install `xsession` there:

    sudo install -o clock -g clock -m 755 xsession /home/clock/.xsession
    sudo systemctl restart nodm

The old Chromium session is saved as `/home/clock/.xsession.chromium.bak`.

## Options

    pi-clock [-24] [-noseconds] [-nodate] [-datefmt FMT] [-font PAT] [-datefont PAT]
             [-fg COLOR] [-datefg COLOR] [-bg COLOR]
             [-lat DEG -lon DEG] [-dayfg COLOR] [-daydatefg COLOR] [-nosuntimes]

To change them, edit the `exec` line in `~clock/.xsession`, then restart nodm.

## Sunrise and sunset

Given a location (decimal degrees, north and east positive), the clock calculates
sunrise and sunset itself, with no network access:

    exec "$HOME"/bin/pi-clock -lat 40.71 -lon -74.01

From sunrise to sunset it uses the day colors (`-dayfg`, `-daydatefg`; blue by default,
with no red). The rest of the time it uses `-fg` and `-datefg`. A small line under the date
shows the next event, such as "Sunset 5:31 PM". `-nosuntimes` hides that line.
