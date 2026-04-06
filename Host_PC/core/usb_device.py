"""
@file   core/usb_device.py
@brief  USB device abstraction: connection management and bulk data transfer.

This module provides two public interfaces:

  UsbDevice   — Represents a single connected USB device. Wraps a PyUSB
                device object and exposes connect / disconnect / read / write
                operations at the application level.

  scan_usb_devices()  — Returns a list of UsbDevice objects for every USB
                        device currently visible on the bus.

  open_device(vid, pid) — Finds a specific device by VID:PID and returns a
                          connected UsbDevice, or None on failure.

Packet construction (pack_packet) and status decoding (decode_status) are
imported from protocol.py and re-exported here for convenience.
"""

from __future__ import annotations

import struct
import usb.core
import usb.util

from core.protocol import (
    CMD_ERASE, CMD_WRITE, CMD_JUMP,
    CHUNK_SIZE, WRITE_DATA_LEN, ERASE_DATA_LEN, JUMP_DATA_LEN,
    PKT_SOF, PKT_EOF,
    TIMEOUT_TX_MS, TIMEOUT_RX_MS,
    decode_status,
)


# ---------------------------------------------------------------------------
# UsbDevice
# ---------------------------------------------------------------------------

class UsbDevice:
    """Represents a single USB device and manages its lifecycle.

    Typical usage::

        device = UsbDevice(raw_pyusb_device)
        if device.connect():
            device.transmit(data)
            response = device.receive()
            device.disconnect()

    Attributes:
        device:       The underlying PyUSB device object.
        vid:          Vendor ID as a hex string (e.g. ``'0x0370'``).
        pid:          Product ID as a hex string (e.g. ``'0x0050'``).
        manufacturer: Manufacturer string read from the device (or ``'Unknown'``).
        product:      Product string read from the device.
        ep_in:        Bulk IN endpoint, populated after :meth:`connect`.
        ep_out:       Bulk OUT endpoint, populated after :meth:`connect`.
    """

    def __init__(self, pyusb_device: usb.core.Device) -> None:
        self.device = pyusb_device
        self.vid: str = hex(pyusb_device.idVendor)
        self.pid: str = hex(pyusb_device.idProduct)

        self.manufacturer: str = "Unknown"
        self.product: str      = "Device"

        # Attempt to read human-readable strings from the device.
        try:
            self.manufacturer = usb.util.get_string(self.device, self.device.iManufacturer)
            self.product      = usb.util.get_string(self.device, self.device.iProduct)
        except Exception:
            self.product = f"USB Device [{self.vid}:{self.pid}]"

        # Endpoints are populated by connect().
        self.ep_in  = None
        self.ep_out = None

    # ------------------------------------------------------------------
    # Connection management
    # ------------------------------------------------------------------

    def connect(self) -> bool:
        """Claim the USB interface and locate the bulk IN/OUT endpoints.

        Steps performed:
          1. Release the kernel driver if it has claimed the interface.
          2. Set the active configuration.
          3. Claim interface 0.
          4. Walk the endpoint list to find EP OUT and EP IN.

        Returns:
            ``True`` if both endpoints were found and the interface is claimed.
            ``False`` otherwise.
        """
        # Release kernel driver (Linux only; silently ignored on macOS/Windows).
        try:
            if self.device.is_kernel_driver_active(0):
                self.device.detach_kernel_driver(0)
        except Exception:
            pass

        # Set active configuration (may raise if already configured).
        try:
            self.device.set_configuration()
        except Exception as exc:
            print(f"[UsbDevice] set_configuration skipped: {exc}")

        # Claim interface 0.
        try:
            usb.util.claim_interface(self.device, 0)
        except Exception as exc:
            print(f"[UsbDevice] claim_interface skipped: {exc}")

        # Discover bulk endpoints on interface (0, 0).
        try:
            cfg  = self.device.get_active_configuration()
            intf = cfg[(0, 0)]

            for ep in intf:
                direction = usb.util.endpoint_direction(ep.bEndpointAddress)
                if direction == usb.util.ENDPOINT_OUT:
                    self.ep_out = ep
                elif direction == usb.util.ENDPOINT_IN:
                    self.ep_in = ep

            if self.ep_in and self.ep_out:
                return True

            print("[UsbDevice] Connection failed: could not find EP IN + EP OUT.")
            return False

        except Exception as exc:
            print(f"[UsbDevice] connect error: {exc}")
            return False

    def disconnect(self) -> None:
        """Release all resources held for this device."""
        if self.device:
            usb.util.dispose_resources(self.device)

    # ------------------------------------------------------------------
    # Data transfer
    # ------------------------------------------------------------------

    def transmit(self, data: bytes | bytearray) -> int:
        """Write *data* to the bulk OUT endpoint.

        Args:
            data: Raw bytes to send.

        Returns:
            Number of bytes actually written.

        Raises:
            RuntimeError: If the OUT endpoint has not been initialised.
        """
        if not self.ep_out:
            raise RuntimeError("EP OUT not initialised — call connect() first.")
        return self.ep_out.write(data, timeout=TIMEOUT_TX_MS)

    def receive(self, size: int = 64) -> bytes:
        """Read up to *size* bytes from the bulk IN endpoint.

        Args:
            size: Maximum number of bytes to read.

        Returns:
            Bytes received from the device.

        Raises:
            RuntimeError: If the IN endpoint has not been initialised.
        """
        if not self.ep_in:
            raise RuntimeError("EP IN not initialised — call connect() first.")
        return self.ep_in.read(size, timeout=TIMEOUT_RX_MS)

    def flush_input(self) -> None:
        """Drain any stale data that may remain in the EP IN buffer.

        Uses a very short timeout so the loop exits as soon as the buffer
        is empty.
        """
        if self.ep_in:
            try:
                while True:
                    self.ep_in.read(64, timeout=100)
            except Exception:
                pass  # Buffer is empty — exit normally.

    # ------------------------------------------------------------------
    # Dunder helpers
    # ------------------------------------------------------------------

    def __str__(self) -> str:
        return f"{self.manufacturer} {self.product}"

    def __repr__(self) -> str:
        return f"UsbDevice(vid={self.vid}, pid={self.pid})"


# ---------------------------------------------------------------------------
# Module-level helpers
# ---------------------------------------------------------------------------

def scan_usb_devices() -> list[UsbDevice]:
    """Return a :class:`UsbDevice` wrapper for every USB device on the bus.

    Returns:
        List of :class:`UsbDevice` objects (may be empty if no devices found).
    """
    raw_devices = usb.core.find(find_all=True)
    return [UsbDevice(dev) for dev in raw_devices]


def open_device(vid_str: str, pid_str: str) -> UsbDevice | None:
    """Find a device by VID/PID, connect to it, and return a ready :class:`UsbDevice`.

    Intended to be called from a worker thread after the user selects a device
    from the UI.

    Args:
        vid_str: Vendor ID as a hex string (e.g. ``'0x0370'``).
        pid_str: Product ID as a hex string (e.g. ``'0x0050'``).

    Returns:
        A connected :class:`UsbDevice`, or ``None`` if the device was not found
        or the connection failed.
    """
    try:
        vid = int(vid_str, 16)
        pid = int(pid_str, 16)

        raw = usb.core.find(idVendor=vid, idProduct=pid)
        if raw is None:
            return None

        device = UsbDevice(raw)
        return device if device.connect() else None

    except Exception as exc:
        print(f"[open_device] Error: {exc}")
        return None


def pack_packet(
    cmd:  int,
    sect: int        = 0,
    addr: int        = 0,
    data: bytes | None = None,) -> bytes:
    """Build a framed binary packet ready to send to the firmware.

    Packet structure per command:

    +-----------+-----+------+--------------------+-----+
    | SOF (1 B) | CMD | LEN  | PAYLOAD            | EOF |
    +===========+=====+======+====================+=====+
    | CMD_ERASE | 0x01 | 1   | sector (1 B)       | —   |
    +-----------+-----+------+--------------------+-----+
    | CMD_WRITE | 0x02 | 60  | addr (4 B LE)      | —   |
    |           |      |     | + data (56 B)      |     |
    +-----------+-----+------+--------------------+-----+
    | CMD_JUMP  | 0x03 | 4   | target addr (4 B)  | —   |
    +-----------+-----+------+--------------------+-----+

    Args:
        cmd:  Command code (``CMD_ERASE``, ``CMD_WRITE``, or ``CMD_JUMP``).
        sect: Sector number — only used for ``CMD_ERASE``.
        addr: Target flash address — used for ``CMD_WRITE`` and ``CMD_JUMP``.
        data: Payload bytes (``CHUNK_SIZE`` bytes) — only used for ``CMD_WRITE``.

    Returns:
        Packed bytes ready to pass to :meth:`UsbDevice.transmit`.
    """
    if cmd == CMD_ERASE:
        return struct.pack('<BBBBB', PKT_SOF, cmd, ERASE_DATA_LEN, sect, PKT_EOF)

    if cmd == CMD_WRITE:
        payload = (data or b'\x00' * CHUNK_SIZE)[:CHUNK_SIZE]
        # Pad to exactly CHUNK_SIZE bytes if the last chunk is shorter.
        payload = payload.ljust(CHUNK_SIZE, b'\xff')
        return struct.pack('<BBBI56sB', PKT_SOF, cmd, WRITE_DATA_LEN, addr, payload, PKT_EOF)

    if cmd == CMD_JUMP:
        return struct.pack('<BBBIB', PKT_SOF, cmd, JUMP_DATA_LEN, addr, PKT_EOF)

    raise ValueError(f"Unknown command code: 0x{cmd:02X}")