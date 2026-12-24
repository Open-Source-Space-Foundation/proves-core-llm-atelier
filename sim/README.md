# Software in the loop (SITL) on `native_sim`

The `native_sim` board builds the whole ReferenceDeployment as a Linux executable. The flight software boots, mounts its filesystem, runs its rate groups, and talks to a stock `fprime-gds` over a pseudo-terminal. You can run integration tests against it without a flight board.

What the board is made of:

- `boards/native_sim.overlay` gives every node label that `Main.cpp` and the topology use. Sensors sit on Zephyr's emulated I2C bus, GPIOs on `gpio-emul`, and the flash on a 16 MiB `sim-flash` file with the flight partition map. The SD card is a FAT flash disk on the storage partition.
- `boards/native_sim.conf` sets 10000 ticks per second like the flight boards. With native_sim's default of 100, every rate group runs 10 times too slow.
- `sim/` holds the fake devices and their bindings. `lora_sim.c` is the LoRa radio, with its air on a pty (see [Radio link](#radio-link)). `rtc_sim.c` is Zephyr's `rtc_emul.c` changed to behave like the flight RV3028 (see its header). `sensor_sim.c` serves the IMU (LSM6DSO and LIS2MDL), the RP2350 die temperature sensor and the two INA219 power monitors. `watchdog_sim.c` stands in for the external watchdog behind the JP6 jumper: it cold-reboots the sim when the Watchdog component stops toggling its pin for 44 s. `gpio_latch_sim.c` stands in for the MCP23017 that switches the face and payload power.
- `sim/` is a Zephyr module, which the root `CMakeLists.txt` adds only for native_sim boards. Each fake has a Kconfig symbol in `sim/Kconfig` that turns on when the overlay has a node with its compatible, and a source line in `sim/CMakeLists.txt`.

Devices with no emulator or fake report "device not ready", and the flight software handles that.

## Set up

You need a Linux host. You do not need the Zephyr SDK, because native_sim builds with the host `gcc`.

On x86-64, `make sim-build` builds the 32-bit `native_sim`, which needs the 32-bit toolchain:

```sh
sudo apt-get install -y gcc-multilib g++-multilib
make sim-setup
```

On any other host, such as arm64 Linux, `make sim-build` builds `native_sim/native/64`, because only x86 can run 32-bit host code. `boards/native_sim_native_64.*` link to the `native_sim` files, and `PROVESFlightControllerReference/project/config/CMakeLists.txt` doubles every F Prime OS handle size when `CONFIG_64BIT` is set, because 64-bit pointers overflow the sizes trimmed for the RP2350. Flight builds use `PlatformCfg.fpp` unchanged. Set `SIM_BOARD` to pick the board yourself.

The 64-bit build differs from flight in one more way than the 32-bit build. `long` and pointers are 8 bytes, so it cannot catch code that assumes 4. Command, event, and telemetry formats are fixed-width and do not change.

CI limitation: a pull request is checked against the 64-bit build only. The `sitl` job runs on an arm64 runner (a Raspberry Pi 500) that keeps its build between runs, which is what makes the check fast. The 32-bit build runs as `sitl-32bit` on a hosted x86 runner after each push to `main`, so code that assumes 4-byte `long` or pointers fails there, after the merge. Build the 32-bit sim on an x86-64 host before merging a change that depends on word size.

### Apple Silicon

Run the SITL in an arm64 Ubuntu VM with [Lima](https://lima-vm.io). It needs no `sudo` on the Mac.

```sh
brew install lima
limactl start --name=pcr-sim sim/lima.yaml
limactl shell pcr-sim
# in the VM
git clone https://github.com/Open-Source-Space-Foundation/proves-core-reference.git && cd proves-core-reference
make sim-setup
```

Then build and run in the VM as below. `limactl stop pcr-sim` stops the VM.

## Build

```sh
make sim-build
```

The build goes to `build-fprime-native_sim` and installs to `build-artifacts-sim`, so it never overwrites the flight build in `build-artifacts`. Later runs of `make sim-build` reuse the build directory, and regenerate it when `SIM_BOARD` names a different board. Delete it to regenerate by hand. Rebuild with `make sim-build`, because `fprime-util build` rejects a build cache whose install path differs from `settings.ini`.

## Run

The smoke run boots on a fresh flash image and checks `BootCount` across a power cut (`kill -9`) and a `WARM_RESET`. It takes about a minute.

```sh
sim/smoke.sh /tmp/sitl
```

To run the sim yourself, start it with a GDS attached, run tests, then stop it:

```sh
sim/run-sil.sh /tmp/sitl
make sim-test SIM_RUN=/tmp/sitl PYTEST_ARGS="--bare-flight-controler-board --with-watchdog-jumper"
sim/stop-sil.sh /tmp/sitl
```

To drive the sim by hand from the browser GDS, start it with `SIM_GUI=1` and open <http://127.0.0.1:5000>:

```sh
SIM_GUI=1 sim/run-sil.sh /tmp/sitl
# open http://127.0.0.1:5000, send CdhCore.cmdDisp.CMD_NO_OP, and watch the Events tab
sim/stop-sil.sh /tmp/sitl
```

`SIM_GUI_PORT` changes the port. Do not start `make gds` against the sim: it reads the flight dictionary from `fprime-gds.yml` and opens a second connection to the same pty.

### Radio link

By default the GDS talks to the sim over the F' UART (`fprime.pty`). That link has no pacing: the UART chain sends every packet as soon as it is ready, in both directions. On orbit the ground reaches the board only through the LoRa chain, where `downlinkDelay` releases one frame per `DIVIDER` + 1 ticks of the 10 Hz rate group (one per 30 s at the startup sequence's 299), nothing goes out until `lora.TRANSMIT` is enabled, and the half-duplex radio cannot hear while it transmits. A plan that works on the UART can stall on orbit.

`SIM_LINK=radio` attaches the GDS to the radio's air instead:

```sh
SIM_LINK=radio sim/run-sil.sh /tmp/sitl
make sim-test SIM_RUN=/tmp/sitl PYTEST_ARGS="--bare-flight-controler-board --with-watchdog-jumper"
sim/stop-sil.sh /tmp/sitl
```

`lora_sim.c` puts the radio's air on a second pty, `lora.pty` in the run directory, and carries the frames as the station radio does, without the 4-byte LoRa header:

- Downlink. `lora_send()` holds the modem for the frame's air time at the configured spreading factor, bandwidth and coding rate, then writes the frame.
- Uplink. The radio cuts the bytes into TC frames by the length field in each frame header. It drops a frame whose air time overlapped one of its own transmissions, and a frame that ended while receive was off.

Each frame leaves a line in the run directory. `lora_tx.log` holds `<uptime ms> <frame hex>` for every frame sent. `lora_rx.log` holds `<uptime ms> <bytes> <fate> <first 40 bytes hex>` for every uplink frame, where the fate is `received`, `collided`, `rx_off`, `oversize` or `partial`. Count `collided` lines to see how many commands the downlink cost. A command sent in the first seconds after boot ends `rx_off`, because the LoRa component has not armed receive yet.

On a fresh flash image the radio stays silent until the startup manager turns it on (`TRANSMIT_ENABLE_TICKS`) or the GDS sends `ReferenceDeployment.lora.TRANSMIT ENABLED`, and then sends one frame per 30 s, so expect a long wait for the first telemetry. Tests that wait on events need timeouts sized for the pacing, or a `downlinkDelay.DIVIDER_PRM_SET` first. In radio mode `run-sil.sh` also drains `fprime.pty`, because the UART chain still writes to it and a full pty stops the sim's clock.

The radio does not model range, fading or noise: every frame that does not collide arrives. It hands back-to-back uplink frames over as fast as the GDS writes them, without spacing them by air time. A downlink frame written while nothing reads `lora.pty` is lost, though `lora_tx.log` still lists it. A ground link model that adds those can sit between the GDS and `lora.pty`.

`run-sil.sh` appends the sim's console to `sil.log` and the GDS output to `gds.log` in the run directory. The flash image `pcr-flash.bin` stays there between runs, so state persists like it does on a board. Delete it for a fresh filesystem. The run directory also holds the sim's own `sequence_number.bin`, so the sim never touches the board's `Framing/src/sequence_number.bin`. On a fresh image, `run-sil.sh` writes `1` to it: the flight software starts with 0 as its last accepted number and rejects a frame that repeats it. `make sim-test` points the tests at the same file. `stop-sil.sh` exits 1 if the sim or the GDS is still running after it stops them.

### Edit-to-proof loop

`sim/proof.sh` takes a source change to a test result in seconds. It rebuilds, boots the new build on a fresh flash image, and runs the integration tests that match the change:

```sh
sim/proof.sh                     # tests picked from the changed files (git diff against HEAD)
sim/proof.sh mode_manager_test   # or name the test files yourself
```

A change under `Components/<Name>/` picks `<name>_test.py`. Any other source change, or a component without a test file, picks the whole suite. The last line reports the time each stage took.

Three things make it fast:

- The GDS stays up between proofs. `SIM_REUSE_GDS=1 sim/run-sil.sh` starts only the sim, and the running GDS reopens `fprime.pty`. Stop it with `sim/stop-sil.sh /tmp/sitl-proof`.
- The sim runs as fast as the host allows (`-no-rt`), pinned to one CPU with `SIM_CPU`. Zephyr threads are host threads that hand off one at a time. Across CPUs each hand-off waits for an idle CPU to wake, which holds the sim near 25 times real time. On one CPU it reaches about 125.
- The tests wait in flight time. `clock_sim.c` publishes the flight time the run directory has lived to `flight_clock.bin`, and `make sim-test` points the tests at it with `PROVES_FLIGHT_CLOCK_FILE`. Every `time.sleep()` in a test then waits on that clock, so "sleep 30 s, then check the boot count" still lets 30 s of flight time pass at any sim speed. On a board the variable is unset and the tests sleep on the wall clock.

`SIM_SPEED=20 sim/proof.sh` runs at 20 times real time instead. A wait written as an API timeout, such as `await_event(..., timeout=5)`, stays in wall-clock time. Use one for "must happen within", where more flight time does no harm. For "must not happen for 5 s", sleep and then check with `timeout=0`.

The smoke run takes the same settings: `SIM_CPU=3 SIM_ARGS=-no-rt sim/smoke.sh /tmp/sitl`.

### Ops day

`make sim-ops-day` runs a compressed day of operations (`PROVESFlightControllerReference/test/ops-day/`): boot, Beacons, authentication, telemetry dividers, files, sequences, comm-loss safe mode and the watchdog reboot that follows. It takes about 3.5 minutes and needs a fresh flash image, so give it a new run directory:

```sh
sim/run-sil.sh /tmp/ops-day
make sim-ops-day SIM_RUN=/tmp/ops-day
sim/stop-sil.sh /tmp/ops-day && rm -rf /tmp/ops-day
```

`SIM_ARGS` passes options to the executable. `-rt-ratio=N` runs N times faster than real time, and `-no-rt` runs as fast as the host allows. Run `build-fprime-native_sim/zephyr/zephyr.exe --help` for the full list. Set `SIM_CPU` as well for anything above about 20 times real time.

Ops day runs up to 10 times faster this way: `SIM_CPU=3 SIM_ARGS=-rt-ratio=10 sim/run-sil.sh /tmp/ops-day`. Above that, the D8 step loses a race: its 3 s sequence ends before the second `CS_RUN` arrives, because a command takes about 0.1 s of wall-clock time to reach the sim.

## Script the sensors

Every fake sensor reads a file in the run directory on each sample, so you can change a reading while the sim runs. Write one `<quantity> <value>...` line per quantity, in SI units.

| File | Quantities | Default |
| --- | --- | --- |
| `ina219_sys.txt` | `voltage` (V), `current` (A) | 8.2 V, 0.3 A |
| `ina219_sol.txt` | `voltage` (V), `current` (A) | 0 V, 0 A |
| `lsm6dso.txt` | `accel` (m/s², X Y Z), `gyro` (rad/s, X Y Z), `die-temp` (°C) | 1 g on Z, about 0.1 °/s gyro bias, 25 °C |
| `lis2mdl.txt` | `magn` (gauss, X Y Z) | 0.2 G on X, 0.4 G on Z |
| `die_temp.txt` | `die-temp` (°C) | 25 °C |

The INA219s report power as voltage times current. A quantity that the file leaves out reads its default, and deleting the file returns every quantity to its default. An empty file keeps the last reading. A line with a missing, non-numeric or out-of-range value leaves that quantity at its default, never half updated.

```sh
echo 'voltage 6.0' > /tmp/sitl/ina219_sys.txt    # ModeManager enters LOW_BATTERY safe mode about 10 s later
echo 'voltage 8.5' > /tmp/sitl/ina219_sys.txt    # and leaves it once the voltage recovers
printf 'gyro 0.5 0 0\n' > /tmp/sitl/lsm6dso.txt   # tumbling at 0.5 rad/s about X
```

A `fetch-error` line makes every sample fetch fail with `-EIO`, as an I2C NACK does, and keeps the last reading, as the LIS2MDL driver does. The LSM6DSO driver leaves garbage instead, so a channel read after a failed fetch is never valid. Remove the line or the file to end the fault.

```sh
echo fetch-error > /tmp/sitl/lis2mdl.txt          # ImuManager reports MagneticFieldReadFailed
```

A shell redirect truncates the file before it writes, so a sample can land in between. To change several quantities at once without that window, write a temporary file and rename it over the real one, as in `printf 'voltage 6.0\ncurrent 0.05\n' > /tmp/sitl/.ina219_sys && mv /tmp/sitl/.ina219_sys /tmp/sitl/ina219_sys.txt`.

## Known differences from flight

- The telemetry packetizer's divider sends most channels about every 5 minutes. Tests that wait for telemetry set `telemetryDelay.DIVIDER_PRM_SET 1` first.
- The solar INA219 reads 0 V and 0 A by default, because the sim has no sun.
- The sensor fakes return the values above, not sensor noise. They accept any sampling rate and ignore it.
- The sensors behind the TCA9548A mux have no emulator, so they report "device not ready" or fail to read.
- The LoRa radio has no range, fading or noise. Only its own transmissions cost it uplink frames.
- The external watchdog is always fitted, as if JP6 were bridged. It reboots the sim 44 s after the toggling stops, the time measured on a v5e bench board.
- No bootloader runs, so an OTA image written by `FlashWorker` is never swapped in, and `TRIGGER_BOOTLOADER` does nothing and never responds.
- When the sim exits at `-stop_at`, static destructors run and `CameraHandler`'s destructor crashes the process with exit code 139. Reboots and `kill` are not affected.
