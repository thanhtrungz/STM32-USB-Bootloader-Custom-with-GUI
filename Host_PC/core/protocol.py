"""
@file   core/protocol.py
@brief  Bootloader communication protocol constants shared between host and firmware.

All values here MUST stay in sync with their counterparts in the STM32 firmware:
  - PKT_SOF / PKT_EOF  →  PKT_SOF / PKT_EOF   in main.h
  - CMD_*              →  HostCmd_t enum        in main.h
  - STATUS_*           →  FLASH_Error_t enum    in flash.h
"""

# ---------------------------------------------------------------------------
# Framing bytes
# ---------------------------------------------------------------------------

PKT_SOF: int = 0xA5     # Start-of-Frame marker — first byte of every packet
PKT_EOF: int = 0x55     # End-of-Frame marker   — last byte of every packet

# ---------------------------------------------------------------------------
# Command codes  (host → device)
# ---------------------------------------------------------------------------

CMD_ERASE: int = 0x01   # Erase a Flash sector
CMD_WRITE: int = 0x02   # Write a data chunk to Flash
CMD_JUMP:  int = 0x03   # Jump to the application entry point

# ---------------------------------------------------------------------------
# Packet layout constants
# ---------------------------------------------------------------------------

CHUNK_SIZE:      int = 56   # Data bytes per CMD_WRITE packet
WRITE_DATA_LEN:  int = 60   # CMD_WRITE payload size: 4 B (address) + 56 B (data)
ERASE_DATA_LEN:  int = 1    # CMD_ERASE payload size: 1 B (sector number)
JUMP_DATA_LEN:   int = 4    # CMD_JUMP  payload size: 4 B (target address)

# ---------------------------------------------------------------------------
# Timing
# ---------------------------------------------------------------------------

TIMEOUT_TX_MS: int = 3_000   # USB write timeout (ms)
TIMEOUT_RX_MS: int = 10_000  # USB read timeout  (ms)
MAX_RETRIES:   int = 3       # Maximum retry attempts on failure

# ---------------------------------------------------------------------------
# Status codes  (device → host, 1 byte)
# Must match FLASH_Error_t in flash.h
# ---------------------------------------------------------------------------

STATUS_OK:                   int = 0x00
STATUS_WRITE_ADDR_INVALID:   int = 0x01
STATUS_WRITE_DATA_MISMATCH:  int = 0x02
STATUS_ERASE_FAILED:         int = 0x03
STATUS_ERR_WRITE_PROTECTION: int = 0x04
STATUS_ERR_ALIGNMENT:        int = 0x05
STATUS_ERR_PARALLELISM:      int = 0x06
STATUS_ERR_SEQUENCE:         int = 0x07

# Human-readable labels for every status code
STATUS_LABELS: dict[int, str] = {
    STATUS_OK:                   "OK",
    STATUS_WRITE_ADDR_INVALID:   "Write Address Invalid",
    STATUS_WRITE_DATA_MISMATCH:  "Write Data Mismatch",
    STATUS_ERASE_FAILED:         "Erase Failed",
    STATUS_ERR_WRITE_PROTECTION: "Error: Write Protection",
    STATUS_ERR_ALIGNMENT:        "Error: Alignment",
    STATUS_ERR_PARALLELISM:      "Error: Parallelism",
    STATUS_ERR_SEQUENCE:         "Error: Sequence",
}


def decode_status(status_code: int) -> str:
    """Return a human-readable string for a status code received from the device.

    Args:
        status_code: The 1-byte status value returned by the firmware.

    Returns:
        A descriptive string, or a fallback hex string for unknown codes.
    """
    return STATUS_LABELS.get(status_code, f"Unknown status: 0x{status_code:02X}")