# Drivers

The driver layers of WallOS are meant to be as streamlined as possible.
There are two main parts of dealing with devices, the `Device Manager` and the `Driver Manager`.

## Device Manager

The device manager is what detects and gathers information about connected devices.
The general steps of the device manager are as follows:

1. Detects device
2. Assigns [name](device_name.md)
3. Requests driver from Driver Manager
   - If driver exists and is loaded, it passes device info off to the driver
   - If driver does not exist or isn't loaded properly, it logs the problem and continues on to next device
4. After all devices loaded, it monitors PnP

Users can enable/disable devices.
There are also several ways to get information about devices.

## Driver Manager

The driver manager's job is to match devices to the drivers that can run them, and to act as the layer of communication between drivers and the device manager.

The full details are in [driver_manager.md](driver_manager.md). In short:

1. Drivers (and dispatchers) register themselves with the driver manager.
2. When the device manager needs a driver for a device, the driver manager finds one in three steps:
   1. **Specific drivers**: drivers matched by interface flags *and* vendor/device ID (a single ID or a list of IDs).
   2. **Dispatchers**: small objects that inspect a device and recommend, in order, which drivers to try. Used when IDs alone can't tell which driver is right (for example, a family of NICs, several drivers).
   3. **Generic drivers**: catch-alls that match on interface flags only.
3. Each candidate driver's `probe()` gets the final say. The first one to accept is attached.
   - If nothing matches, it reports that to the device manager.
4. Waits in standby until the device manager needs something.

Drivers can also be bound explicitly, by driver pointer or by name, which skips matching entirely.

Users can enable/disable drivers.
> This isn't true right now, but will be eventually.
> We have very little in terms of config right now, especially compared to linux.

There are several ways to get information about drivers, including the `driver` command (`driver list`, `driver info <name>`, `driver bind <driver> <device>`, `driver bind-all`).