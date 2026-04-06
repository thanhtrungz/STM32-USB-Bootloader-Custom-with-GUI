"""
@file   main.py
@brief  PySide6 application entry point — USB Bootloader Host Tool.

Architecture overview
---------------------
MainWindow          — Main UI window. Owns the connected device reference and
                      all button-click handlers. Never does USB I/O directly;
                      it delegates every blocking operation to a worker thread.

Worker threads (QThread subclasses):
  EraseWorker       — Sends CMD_ERASE for a list of selected sectors.
  FlashWorker       — Erases the target sector then streams CMD_WRITE packets.
  JumpWorker        — Sends CMD_JUMP to transfer control to the application.

Each worker opens its own USB connection, runs its operation, and emits
signals back to the UI thread when done. The main-thread device handle is
disconnected before any worker starts and is re-opened once the worker
finishes (see _release_device / on_worker_finished).
"""

import sys
import os
from datetime import datetime

from PySide6.QtWidgets import QMainWindow, QApplication, QFileDialog, QMessageBox
from PySide6.QtCore import Qt, QThread, Signal

import core.file_parser as file_parser
import core.usb_device  as usb_device
from core.protocol import (
    CMD_ERASE, CMD_WRITE, CMD_JUMP,
    CHUNK_SIZE, STATUS_OK,
    decode_status,
)

from ui.main_window_ui import Ui_MainWindow


# ---------------------------------------------------------------------------
# Flash sector map for STM32F411
# ---------------------------------------------------------------------------

#: Maps (start_address, end_address) → sector index.
#: Used in handle_program() to derive which sector to erase from the start address.
_SECTOR_MAP: list[tuple[int, int, int]] = [
    (0x08000000, 0x08004000, 0),
    (0x08004000, 0x08008000, 1),
    (0x08008000, 0x0800C000, 2),
    (0x0800C000, 0x08010000, 3),
    (0x08010000, 0x08020000, 4),
    (0x08020000, 0x08040000, 5),
    (0x08040000, 0x08060000, 6),
    (0x08060000, 0x08080000, 7),
]

# Column indices for the sector table widget
_COL_CHECKBOX = 0
_COL_SECTOR   = 1


def _addr_to_sector(address: int) -> int:
    """Return the Flash sector index that contains *address*, or -1 if none."""
    for start, end, sector in _SECTOR_MAP:
        if start <= address < end:
            return sector
    return -1


# ---------------------------------------------------------------------------
# Worker threads
# ---------------------------------------------------------------------------

class EraseWorker(QThread):
    """Background thread: erase one or more Flash sectors via USB.

    Signals:
        log_msg (str):   Informational message to display in the UI log.
        finished (bool): True if all sectors were erased successfully.
    """

    log_msg  = Signal(str)
    finished = Signal(bool)

    def __init__(self, vid: str, pid: str, sectors: list[int]) -> None:
        """
        Args:
            vid:     Vendor ID as a hex string (e.g. ``'0x0370'``).
            pid:     Product ID as a hex string.
            sectors: List of sector indices to erase.
        """
        super().__init__()
        self.vid     = vid
        self.pid     = pid
        self.sectors = sectors

    def run(self) -> None:
        device = usb_device.open_device(self.vid, self.pid)
        if not device:
            self.log_msg.emit("Error: could not open USB device in worker thread.")
            self.finished.emit(False)
            return

        try:
            device.flush_input()
            self.log_msg.emit("Input buffer cleared. Sending erase commands...")

            for sector in self.sectors:
                self.log_msg.emit(f"Erasing sector {sector}...")
                packet = usb_device.pack_packet(CMD_ERASE, sect=sector)
                device.transmit(packet)
                response = device.receive()

                if response is not None and len(response) > 0:
                    self.log_msg.emit(f"Device response: {decode_status(response[0])}")
                    if response[0] != STATUS_OK:
                        self.finished.emit(False)
                        return
                else:
                    self.log_msg.emit("Error: no response to erase command.")
                    self.finished.emit(False)
                    return

            self.finished.emit(True)

        except Exception as exc:
            self.log_msg.emit(f"Unexpected error: {exc}")
            self.finished.emit(False)


class FlashWorker(QThread):
    """Background thread: erase a sector then program a firmware image via USB.

    The erase and write steps are combined so the sector is guaranteed to be
    blank before programming begins.

    Signals:
        log_msg  (str):  Informational message to display in the UI log.
        progress (int):  Write progress as a percentage (0–100).
        finished (bool): True if programming completed without errors.
    """

    log_msg  = Signal(str)
    progress = Signal(int)
    finished = Signal(bool)

    def __init__(
        self,
        vid:        str,
        pid:        str,
        file_path:  str,
        start_addr: int,
        sector_id:  int,
    ) -> None:
        """
        Args:
            vid:        Vendor ID as a hex string.
            pid:        Product ID as a hex string.
            file_path:  Path to the firmware file (.bin or .hex).
            start_addr: Flash address where programming starts.
            sector_id:  Sector index to erase before programming.
        """
        super().__init__()
        self.vid        = vid
        self.pid        = pid
        self.file_path  = file_path
        self.start_addr = start_addr
        self.sector_id  = sector_id

    def run(self) -> None:
        device = usb_device.open_device(self.vid, self.pid)
        if not device:
            self.log_msg.emit("Error: could not open USB device in worker thread.")
            self.finished.emit(False)
            return

        try:
            device.flush_input()
            self.log_msg.emit("Input buffer cleared. Starting flash sequence...")

            # ── Step 1: Erase ────────────────────────────────────────────────
            self.log_msg.emit(f"Erasing sector {self.sector_id}...")
            erase_pkt = usb_device.pack_packet(CMD_ERASE, sect=self.sector_id)
            device.transmit(erase_pkt)
            response = device.receive()

            if response is None or len(response) == 0:
                self.log_msg.emit("Error: no response to erase command.")
                self.finished.emit(False)
                return
            if response[0] != STATUS_OK:
                self.log_msg.emit(f"Erase failed: {decode_status(response[0])}")
                self.finished.emit(False)
                return

            self.log_msg.emit("Erase OK. Starting write...")

            # ── Step 2: Load firmware image ──────────────────────────────────
            firmware = file_parser.load_firmware(self.file_path)
            total_bytes  = firmware.size
            bytes_sent   = 0
            current_addr = self.start_addr

            # ── Step 3: Write chunks ─────────────────────────────────────────
            for offset, chunk in firmware.chunk(chunk_size=CHUNK_SIZE):
                write_pkt = usb_device.pack_packet(CMD_WRITE, addr=current_addr, data=chunk)
                device.transmit(write_pkt)
                response = device.receive()

                if response is None or len(response) == 0 or response[0] != STATUS_OK:
                    self.log_msg.emit(f"Write failed at 0x{current_addr:08X}: "
                                      f"{decode_status(response[0]) if response else 'no response'}")
                    self.finished.emit(False)
                    return

                current_addr += CHUNK_SIZE
                bytes_sent   += CHUNK_SIZE

                percent = min(int(bytes_sent / total_bytes * 100), 100)
                self.progress.emit(percent)

                # Log progress roughly every 1 KB
                if bytes_sent % 1024 == 0:
                    self.log_msg.emit(f"Writing 0x{current_addr:08X}...")

            self.log_msg.emit("Programming completed successfully!")
            self.progress.emit(100)
            self.finished.emit(True)

        except Exception as exc:
            self.log_msg.emit(f"Unexpected error: {exc}")
            self.finished.emit(False)


class JumpWorker(QThread):
    """Background thread: send CMD_JUMP to launch the application via USB.

    Signals:
        log_msg  (str):  Informational message to display in the UI log.
        finished (bool): True if the jump command was acknowledged by the device.
    """

    log_msg  = Signal(str)
    finished = Signal(bool)

    def __init__(self, vid: str, pid: str, jump_addr: int) -> None:
        """
        Args:
            vid:       Vendor ID as a hex string.
            pid:       Product ID as a hex string.
            jump_addr: Application vector table address (e.g. ``0x0800C000``).
        """
        super().__init__()
        self.vid       = vid
        self.pid       = pid
        self.jump_addr = jump_addr

    def run(self) -> None:
        device = usb_device.open_device(self.vid, self.pid)
        if not device:
            self.log_msg.emit("Error: could not open USB device in worker thread.")
            self.finished.emit(False)
            return

        try:
            device.flush_input()
            self.log_msg.emit("Input buffer cleared. Sending jump command...")

            self.log_msg.emit(f"Jumping to address: {hex(self.jump_addr)}")
            jump_pkt = usb_device.pack_packet(CMD_JUMP, addr=self.jump_addr)
            device.transmit(jump_pkt)
            response = device.receive()

            if response is not None and len(response) > 0:
                self.log_msg.emit(f"Device response: {decode_status(response[0])}")
                self.finished.emit(True)
            else:
                self.log_msg.emit("Error: no response to jump command.")
                self.finished.emit(False)

        except Exception as exc:
            self.log_msg.emit(f"Unexpected error: {exc}")
            self.finished.emit(False)


# ---------------------------------------------------------------------------
# Main window
# ---------------------------------------------------------------------------

class MainWindow(QMainWindow):
    """Main application window for the USB Bootloader Host Tool.

    Responsibilities:
      - Render the UI (built by Qt Designer, loaded from Ui_MainWindow).
      - Manage the currently connected :class:`UsbDevice` reference.
      - Spawn worker threads for all blocking USB operations.
      - Keep UI controls enabled/disabled according to application state.
    """

    def __init__(self) -> None:
        super().__init__()

        self.ui = Ui_MainWindow()
        self.ui.setupUi(self)

        # Button → handler connections
        self.ui.button_browse_file.clicked.connect(self.handle_browse_file)
        self.ui.button_scan.clicked.connect(self.handle_scan_devices)
        self.ui.button_connect.clicked.connect(self.handle_connect)
        self.ui.button_start_programming.clicked.connect(self.handle_program)
        self.ui.button_jump.clicked.connect(self.handle_jump)
        self.ui.button_erase.clicked.connect(self.handle_erase)

        # Auto-fill VID/PID when the device selection changes
        self.ui.comboBox_select_port.currentIndexChanged.connect(self._update_usb_info)

        # Application state
        self.connected_device = None
        self._is_connected:   bool = False
        self._is_programming: bool = False

        self._refresh_ui()

    # ------------------------------------------------------------------
    # Logging
    # ------------------------------------------------------------------

    def _log(self, message: str) -> None:
        """Append *message* to the log widget with a timestamp prefix."""
        timestamp = datetime.now().strftime("%H:%M:%S")
        self.ui.textEdit_log.append(f"[{timestamp}] {message}")

    # ------------------------------------------------------------------
    # Button handlers
    # ------------------------------------------------------------------

    def handle_browse_file(self) -> None:
        """Open a file dialog so the user can select a firmware image."""
        file_path, _ = QFileDialog.getOpenFileName(
            self,
            "Select Firmware File",
            os.path.expanduser("~"),
            "Binary Files (*.bin);;Hex Files (*.hex);;All Files (*)",
        )

        if not file_path:
            return  # User cancelled

        self.ui.lineEdit_input_file_path.setText(file_path)

        info = file_parser.get_file_info(file_path)
        if info:
            self._log(f"File: {os.path.basename(file_path)}")
            self._log(f"Size: {info.size_bytes} bytes")
        else:
            self._log("Error: could not read file information.")

    def handle_scan_devices(self) -> None:
        """Scan the USB bus and populate the device drop-down."""
        self.ui.comboBox_select_port.clear()
        self.connected_device = None

        devices = usb_device.scan_usb_devices()
        for dev in devices:
            self.ui.comboBox_select_port.addItem(str(dev), dev)

    def handle_connect(self) -> None:
        """Toggle the USB connection to the selected device."""
        current_index = self.ui.comboBox_select_port.currentIndex()
        self.connected_device = self.ui.comboBox_select_port.itemData(current_index)

        if not self.connected_device:
            return

        if self._is_connected:
            # Disconnect
            self.connected_device.disconnect()
            self._log(f"Disconnected from {self.connected_device.product}.")

            self.ui.label_connect_status.setText("❌ DISCONNECTED")
            self.ui.button_connect.setText("Connect")
            self.ui.button_connect.setStyleSheet("font-size: 15px; text-align: center")

            self.connected_device.ep_in  = None
            self.connected_device.ep_out = None
            self.connected_device = None
            self._is_connected = False
            self._refresh_ui()
            return

        # Connect
        success = self.connected_device.connect()
        if success:
            self._is_connected = True
            self._refresh_ui()
            self.ui.label_connect_status.setText("✅ CONNECTED")
            self.ui.button_connect.setText("Disconnect")
            self.ui.button_connect.setStyleSheet("font-size: 11px; text-align: center")
            self._log(f"Connected to {self.connected_device.product}.")
        else:
            self._log("Connection failed.")

    def handle_erase(self) -> None:
        """Read the sector table and start an EraseWorker for checked sectors."""
        if not self.connected_device:
            self._log("Error: no device connected.")
            return

        # Collect checked sector IDs from the table
        sectors: list[int] = []
        for row in range(self.ui.table_sectors.rowCount()):
            checkbox = self.ui.table_sectors.item(row, _COL_CHECKBOX)
            if checkbox and checkbox.checkState() == Qt.Checked:
                item = self.ui.table_sectors.item(row, _COL_SECTOR)
                if item:
                    try:
                        sectors.append(int(item.text()))
                    except ValueError:
                        self._log(f"Error: invalid sector ID at row {row}.")

        if not sectors:
            self._log("Warning: no sectors selected for erasing.")
            return

        vid, pid = self._get_vid_pid()
        self._release_device()

        self._is_programming = True
        self._refresh_ui()

        self.erase_worker = EraseWorker(vid, pid, sectors)
        self.erase_worker.log_msg.connect(self._log)
        self.erase_worker.finished.connect(self._on_worker_finished)
        self.erase_worker.start()

    def handle_program(self) -> None:
        """Validate inputs and start a FlashWorker to program the firmware."""
        file_path = self.ui.lineEdit_input_file_path.text()
        if not self.connected_device or not file_path:
            self._log("Error: device not connected or no file selected.")
            return

        try:
            addr_text  = self.ui.lineEdit_input_start_addr.text().replace("0x", "").strip()
            start_addr = int(addr_text, 16)
        except ValueError:
            self._log("Error: invalid start address.")
            return

        sector_id = _addr_to_sector(start_addr)
        if sector_id == -1:
            self._log("Error: start address does not fall within any valid Flash sector.")
            return

        self.ui.progressBar.setValue(0)

        vid, pid = self._get_vid_pid()
        self._release_device()

        self._is_programming = True
        self._refresh_ui()

        self.flash_worker = FlashWorker(vid, pid, file_path, start_addr, sector_id)
        self.flash_worker.log_msg.connect(self._log)
        self.flash_worker.progress.connect(self.ui.progressBar.setValue)
        self.flash_worker.finished.connect(self._on_worker_finished)
        self.flash_worker.start()

    def handle_jump(self) -> None:
        """Parse the jump address and start a JumpWorker."""
        if not self.connected_device:
            self._log("Error: no device connected.")
            return

        try:
            addr_text = self.ui.lineEdit_input_start_addr.text().replace("0x", "").strip()
            jump_addr = int(addr_text, 16)
        except ValueError:
            self._log("Error: invalid jump address.")
            return

        vid, pid = self._get_vid_pid()
        self._release_device()

        self._is_programming = True
        self._refresh_ui()

        self.jump_worker = JumpWorker(vid, pid, jump_addr)
        self.jump_worker.log_msg.connect(self._log)
        self.jump_worker.finished.connect(self._on_worker_finished)
        self.jump_worker.start()

    # ------------------------------------------------------------------
    # Worker lifecycle
    # ------------------------------------------------------------------

    def _on_worker_finished(self, success: bool) -> None:
        """Called when any worker thread finishes.

        Attempts to re-open the USB device so the UI returns to a connected
        state if the device is still present on the bus.
        """
        self._is_programming = False

        vid, pid = self._get_vid_pid()
        self.connected_device = usb_device.open_device(vid, pid)

        if self.connected_device and self.connected_device.ep_in and self.connected_device.ep_out:
            self._is_connected = True
        else:
            self.connected_device = None
            self._is_connected = False
            self._log("Warning: could not reconnect to device after operation.")

        self._refresh_ui()

        if not success:
            self._log("Operation aborted due to an error.")

    # ------------------------------------------------------------------
    # UI state helpers
    # ------------------------------------------------------------------

    def _refresh_ui(self) -> None:
        """Enable or disable controls based on the current application state."""
        # Erase and Jump require a connection
        self.ui.button_erase.setEnabled(self._is_connected)
        self.ui.button_jump.setEnabled(self._is_connected)

        # Scan and Connect are locked while programming
        self.ui.button_scan.setEnabled(not self._is_programming)
        self.ui.button_connect.setEnabled(not self._is_programming)

        # Programming requires a connection and no ongoing operation
        can_program = self._is_connected and not self._is_programming
        self.ui.button_start_programming.setEnabled(can_program)

    def _update_usb_info(self) -> None:
        """Auto-fill the VID and PID fields when the selected device changes."""
        index  = self.ui.comboBox_select_port.currentIndex()
        device = self.ui.comboBox_select_port.itemData(index)

        if device:
            self.ui.textEdit_vid.setText(device.vid)
            self.ui.textEdit_pid.setText(device.pid)
        else:
            self.ui.textEdit_vid.setText("xxxx")
            self.ui.textEdit_pid.setText("xxxx")

    # ------------------------------------------------------------------
    # Internal utilities
    # ------------------------------------------------------------------

    def _get_vid_pid(self) -> tuple[str, str]:
        """Return the current (vid, pid) strings from the UI fields."""
        return (
            self.ui.textEdit_vid.toPlainText(),
            self.ui.textEdit_pid.toPlainText(),
        )

    def _release_device(self) -> None:
        """Disconnect and clear the main-thread device handle.

        Must be called before launching a worker thread so the worker can
        open its own connection to the same device.
        """
        if self.connected_device:
            self.connected_device.disconnect()
            self.connected_device = None
        self._is_connected = False

    # ------------------------------------------------------------------
    # Window events
    # ------------------------------------------------------------------

    def closeEvent(self, event) -> None:
        """Prompt the user before closing the application."""
        reply = QMessageBox.question(
            self,
            "Confirm Exit",
            "Close the application?",
            QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
            QMessageBox.StandardButton.No,
        )

        if reply == QMessageBox.StandardButton.Yes:
            event.accept()
        else:
            event.ignore()


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------

if __name__ == "__main__":
    app = QApplication(sys.argv)
    window = MainWindow()
    window.show()
    sys.exit(app.exec())