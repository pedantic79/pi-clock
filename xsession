#!/bin/sh
# X session for the clock kiosk, started by nodm as the `clock` user.
# X runs only the clock: no window manager, no browser.
# Options (see `pi-clock -h`), e.g.: exec "$HOME"/bin/pi-clock -24 -noseconds
exec "$HOME"/bin/pi-clock
