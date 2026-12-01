# SIM Toolkit

System SIM/cellular management built with the ztOS SDK (`com.zerone.simtoolkit`).
The Crown default image and peripheral kit install it under
`/usr/local/lib/ztos/apps/`; the app list, native Settings and automatic locked-SIM
prompt all open the same application.

The four SDK pages show SIM/network state, CS/PS/EPS and reported cell information,
bounded local signal history, and explicit PIN/APN/network operations. It reads
the running networking daemon's status rather than issuing extra radio polls for
each UI refresh. Unknown measurements stay unavailable.

PIN operations use the existing root-owned control FIFO. Every request is
explicit, fields are cleared after submission, pending requests cannot be sent
again, and neither PINs nor cell identities enter signal history. The automatic
prompt closes after the SIM is observed ready. PUK is displayed without PUK
attempts. Network changes ask for confirmation and are blocked during a call.

The APN selector uses the installed carrier list. Manual profiles are scoped to
the current SIM network; switching to automatic clears the manual authentication
fields. The APN file remains root/wheel-only. The app does not directly open
modem device nodes, execute operator STK applets or guess PIN/PUK values.

Build with `ztos-sdk build` from this directory. The ordinary SDK install command
installs per user; system-image integration is in `installer/ztos_installer/build.py`
and `scripts/extend-crownlte-kit.sh`. `crown-sim` remains as a compatibility
launcher/watcher. `--unlock`, `--pin` and `--apn` open the corresponding view.

Tests:

```sh
python3 devices/samsung-crownlte/tests/test_sim_toolkit.py
make -C ztmetro check-sim-pin check-sim-radio check-call-state
```

GUI tests run with PySide6/offscreen. File-control tests require Linux. All
credential controls are mocked or use simulated transports; tests never enter
a real SIM PIN. On the prototype, UI/touch, live cell/RSSI data and the read-only
PIN-facility query are confirmed. Actual change/enable/disable operations still
require a user-run physical acceptance test with the correct SIM PIN.
