# SFP Simulator

Out-of-tree linux drivers for simulating an SFP module in software, for testing the kernel's SFP support with known EEPROM contents and without swapping modules.

The simulated module is seen by the unmodified `sfp` driver: it reads the EEPROM from a simulated I2C bus, and the cage signals from simulated GPIOs.

It can be compiled like any out-of-tree kernel modules, by invoking `make` in the project directory.

The kernel must have `CONFIG_I2C_SLAVE=y` and `CONFIG_I2C_SLAVE_EEPROM` enabled.

## Modules

### i2c-sim: Simulated I2C Bus

A virtual I2C adapter. Transfers on the bus are delivered to the I2C target backends registered on it, e.g. `i2c-slave-eeprom`.

    i2c_sim: i2c-sim {
    	compatible = "i2c-simulator";
    	#address-cells = <1>;
    	#size-cells = <0>;
    };

Simulated devices are added and removed at runtime through the adapter's sysfs files, with 0x1000 added to the address:

    echo slave-24c02 0x1050 > /sys/bus/i2c/devices/i2c-N/new_device
    cat dump.bin > /sys/bus/i2c/devices/N-1050/slave-eeprom
    echo 0x1050 > /sys/bus/i2c/devices/i2c-N/delete_device

They can be declared in device-tree as child nodes of the bus, too (0x40000000 = `I2C_OWN_SLAVE_ADDRESS`):

    eeprom@50 {
    	compatible = "linux,slave-24c02";
    	reg = <0x40000050>;
    };

The bus is not specific to SFP. Ordinary client drivers can bind at the same address:

    echo 24c02 0x50 > /sys/bus/i2c/devices/i2c-N/new_device

### sfp-sim: Simulated SFP Cage Signals

A GPIO controller providing the control signals of an SFP cage:

| GPIO | Signal     | Behaviour                                                |
|------|------------|----------------------------------------------------------|
| 0    | mod-def0   | low while a device answers at address 0x50 on the I2C bus |
| 1    | los        | set through sysfs file `los`                             |
| 2    | tx-fault   | set through sysfs file `tx_fault`                        |
| 3    | tx-disable | read back through sysfs file `tx_disable`                |

    sfp_sim: sfp-sim {
    	compatible = "sfp-simulator";
    	i2c-bus = <&i2c_sim>;
    	gpio-controller;
    	#gpio-cells = <2>;
    };

The sysfs files are located at `/sys/bus/platform/devices/<node name>/`.

### sfp-sim-overlay: Overlay Manager

Applies and removes device-tree overlays at runtime, so that an SFP cage of the running system can be switched between its real module and a simulated one.
After each change the affected cages are probed again.

Overlays are loaded from `/lib/firmware/sfp-sim/<name>.dtbo`, and controlled through the files in `/sys/devices/faux/sfp-sim-overlay/`:

    echo lx2162a-clearfog-sfp-at > apply
    cat applied
    echo lx2162a-clearfog-sfp-at > remove

Unloading the module removes all applied overlays.

The kernel must have `CONFIG_OF_OVERLAY=y`. It logs a memory leak warning for each property that an overlay changes, this is expected.

## Overlays

The `overlays` directory has one overlay for each SFP cage of each board, named `<board>-<cage>`:

| Board                | Cages                                  |
|----------------------|----------------------------------------|
| lx2160a-clearfog-cx  | sfp-0 ... sfp-3                        |
| lx2160a-honeycomb    | sfp-0 ... sfp-3                        |
| lx2160a-half-twins   | sfp-1 ... sfp-4, sfp-9 ... sfp-20      |
| lx2162a-clearfog     | sfp-at, sfp-ab, sfp-bt, sfp-bb         |

Each overlay adds a simulated bus `i2c-sim-<cage>` and simulated signals `sfp-sim-<cage>`, and connects the cage to them.
They are compiled together with the modules, and are to be installed to `/lib/firmware/sfp-sim/`.

## Simulating a Module

On a running system, apply the overlay for the cage:

    echo lx2162a-clearfog-sfp-at > /sys/devices/faux/sfp-sim-overlay/apply

Alternatively connect the cage to the simulated bus and signals in the device-tree of the board:

    sfp {
    	compatible = "sff,sfp";
    	i2c-bus = <&i2c_sim>;
    	mod-def0-gpios = <&sfp_sim 0 GPIO_ACTIVE_LOW>;
    	los-gpios = <&sfp_sim 1 GPIO_ACTIVE_HIGH>;
    	tx-fault-gpios = <&sfp_sim 2 GPIO_ACTIVE_HIGH>;
    	tx-disable-gpios = <&sfp_sim 3 GPIO_ACTIVE_HIGH>;
    };

Insert a module, with EEPROM contents e.g. from `ethtool -m ethX raw on`. The bus is found at `/sys/bus/platform/devices/i2c-sim-<cage>/i2c-N`:

    echo slave-24c02 0x1050 > /sys/bus/i2c/devices/i2c-N/new_device
    cat dump.bin > /sys/bus/i2c/devices/N-1050/slave-eeprom

Remove it:

    echo 0x1050 > /sys/bus/i2c/devices/i2c-N/delete_device

A module with diagnostics needs a second device at address 0x51.

## Sample EEPROM Dumps

The `sfp-data` directory holds dumps of real modules, named `<vendor>-<part number>-<serial number>`:

- `.bin`: the 256 bytes read from address 0x50
- `-diag.bin`: a snapshot of the 256 bytes read from address 0x51, for modules with diagnostics

`ethtool -m ethX raw on` prints both, one after the other.

| Module | Description | EEPROM | Diagnostics |
| --- | --- | --- | --- |
| FS SFP-10G-PC005 | 10G SFP+ passive copper cable, 0.5m | [F2433702819-1](sfp-data/fs-sfp-10g-pc005-f2433702819-1.bin) | not supported |
| FS SFPP-AO02 | 10G SFP+ active optical cable, 2m | [C2405395578-1](sfp-data/fs-sfpp-ao02-c2405395578-1.bin) | missing |
| FS QSFP-100G-4SAC03 | 100G QSFP28 to 4x 25G SFP28 active copper breakout cable, 3m, SFP28 end | [C2508578372-1](sfp-data/fs-qsfp-100g-4sac03-c2508578372-1.bin) | not supported |
| FS Q-4SPC02 | 40G QSFP+ to 4x 10G SFP+ passive copper breakout cable, SFP+ end | [C1903142280-1](sfp-data/fs-q-4spc02-c1903142280-1.bin) | not supported |
| FS SFP-LOOP-10G | 10G SFP+ loopback module | [C2501330123](sfp-data/fs-sfp-loop-10g-c2501330123.bin) | [C2501330123](sfp-data/fs-sfp-loop-10g-c2501330123-diag.bin) |
| FS SFP-LOOP-25G | 25G SFP28 loopback module | [C2501330125](sfp-data/fs-sfp-loop-25g-c2501330125.bin) | not supported |
