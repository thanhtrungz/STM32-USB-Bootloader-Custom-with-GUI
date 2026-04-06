/*
 * @file usb_def.h
 * @brief Definitions required for USB commnunication
 *
 *  Created on: Mar 21, 2026
 *      Author: TrungPT
 *
 * ============================================================================
 * FILE OVERVIEW
 * ============================================================================
 *
 * This file defines all data types (structs, enums, typedefs) used by the
 * USB application layer:
 *
 *   1.  USB_Speed_t                  — USB speed enum
 *   2.  USB_Setup_DataPacket_t       — SETUP packet struct (8 bytes)
 *   3.  enum usb_setup_cmd           — Standard USB request codes
 *   4.  enum usb_descriptors         — USB descriptor type codes
 *   5.  USB_Descriptors_Handle_t     — Descriptor function pointer table (vtable)
 *   6.  USB_DeviceDesc_t             — Device Descriptor (18 bytes)
 *   7.  USB_ConfigDesc_t             — Configuration Descriptor (9 bytes)
 *   8.  USB_InterfaceDesc_t          — Interface Descriptor (9 bytes)
 *   9.  USB_EndpointDesc_t           — Endpoint Descriptor (7 bytes)
 *  10.  USB_ConfigDesc_Full_t  — Full Configuration block (32 bytes)
 *  11.  enum usb_packet_pid          — USB packet PID values
 *
 * ============================================================================
 * IMPORTANT NOTE ON __attribute__((packed))
 * ============================================================================
 *
 * All structs used as USB descriptors MUST carry __attribute__((packed)) to
 * prevent the compiler from inserting padding bytes between fields. Without
 * it, the in-memory byte layout will not match the USB specification, causing
 * the Host to receive malformed descriptors.
 *
 * ============================================================================
 */

#ifndef INC_USB_DEF_H_
#define INC_USB_DEF_H_

/* Includes ------------------------------------------------------------------*/
#include <stdint.h>

/* Private variables ---------------------------------------------------------*/

/* Exported types ------------------------------------------------------------*/

/**
  * @brief  USB speed enumeration.
  *
  * @detail USB defines three operating speeds:
  *   - Low Speed  (USB_SPEED_LOW) :   1.5 Mbps — legacy mice, keyboards
  *   - Full Speed (USB_SPEED_FULL):    12 Mbps — USB 1.1, default on STM32F4
  *   - High Speed (USB_SPEED_HIGH):   480 Mbps — USB 2.0, requires external ULPI PHY
  *
  *   The STM32F411CEU6 (Black Pill) supports only Full-Speed using its
  *   embedded PHY — no external PHY chip is needed.
  */
typedef enum usb_speed {
    USB_SPEED_LOW,
    USB_SPEED_FULL,
    USB_SPEED_HIGH
} USB_Speed_t;

/**
  * @brief  Struct mapping the 8 bytes of a USB SETUP packet.
  *
  * @detail Every Control Transfer begins with an 8-byte SETUP packet.
  *         The hardware automatically stores it in hpcd->Setup[8].
  *         This struct provides named field access to each byte/word.
  *
  *         Layout per USB 2.0 spec (Table 9-2):
  *         ┌──────────────┬──────┬───────────────────────────────────────────┐
  *         │ Field        │ Size │ Description                               │
  *         ├──────────────┼──────┼───────────────────────────────────────────┤
  *         │ bmRequestType│  1   │ Direction, type, and recipient of request │
  *         │ bRequest     │  1   │ Specific request code                     │
  *         │ wValue       │  2   │ Parameter (meaning depends on bRequest)   │
  *         │ wIndex       │  2   │ Interface/EP index or Language ID         │
  *         │ wLength      │  2   │ Number of bytes in the Data Stage         │
  *         └──────────────┴──────┴───────────────────────────────────────────┘
  *
  * @note   __attribute__((packed)) is mandatory — see file overview.
  */
typedef struct __attribute__((packed)) usb_setup_req {

    /*
     * @field bmRequestType (1 byte)
     *
     * Bit [4:0] — Recipient (target of the request):
     *   0 = Device      (the whole device)
     *   1 = Interface   (a specific interface)
     *   2 = Endpoint    (a specific endpoint)
     *   3 = Other
     *   4–31 = Reserved
     *
     * Bit [6:5] — Type (request category):
     *   0 = Standard    (GET_DESCRIPTOR, SET_ADDRESS, etc.)
     *   1 = Class       (HID, CDC, etc.)
     *   2 = Vendor      (custom vendor-defined)
     *   3 = Reserved
     *
     * Bit [7] — Data transfer direction:
     *   0 = Host → Device (OUT), wLength is typically 0
     *   1 = Device → Host (IN),  wLength > 0 (bytes the device will return)
     */
    uint8_t  bmRequestType;

    /*
     * @field bRequest (1 byte)
     *
     * Specific request code. When Recipient=Device and Type=Standard:
     *   0 = GET_STATUS        (read 2-byte device/interface/endpoint status)
     *   1 = CLEAR_FEATURE     (clear a feature, wValue = feature selector)
     *   3 = SET_FEATURE       (enable a feature)
     *   5 = SET_ADDRESS       (assign new USB address, wValue = address)
     *   6 = GET_DESCRIPTOR    (read a descriptor, wValue = type + index)
     *   7 = SET_DESCRIPTOR    (write a descriptor — rarely used)
     *   8 = GET_CONFIGURATION (read index of active configuration)
     *   9 = SET_CONFIGURATION (activate a configuration, wValue = config value)
     */
    uint8_t  bRequest;

    /*
     * @field wValue (2 bytes, little-endian)
     *
     * Secondary parameter whose meaning depends on bRequest:
     *   GET_DESCRIPTOR : wValue[15:8] = descriptor type, wValue[7:0] = index
     *   SET_ADDRESS    : wValue = new USB address (1–127)
     *   SET_FEATURE    : wValue = feature selector code
     */
    uint16_t wValue;

    /*
     * @field wIndex (2 bytes, little-endian)
     *
     * Tertiary parameter:
     *   GET_DESCRIPTOR(String) : wIndex = Language ID (e.g. 0x0409 = English US)
     *   Interface-level request : wIndex = Interface number
     *   Endpoint-level request  : wIndex = Endpoint address
     */
    uint16_t wIndex;

    /*
     * @field wLength (2 bytes, little-endian)
     *
     * Number of bytes to transfer in the Data Stage:
     *   = 0 : No Data Stage (Setup + Status only)
     *   > 0 : Data Stage follows with up to wLength bytes
     *
     * For GET_DESCRIPTOR: the Host may request fewer bytes than the full
     * descriptor size (e.g. wLength=8 to read bMaxPacketSize first).
     * The device must never send more than min(descriptor_size, wLength).
     */
    uint16_t wLength;

} USB_Setup_DataPacket_t;

/**
  * @brief  Standard USB device request codes (Standard Device Requests).
  *
  * @detail Used to compare against the bRequest field in a SETUP packet.
  *         Only applicable when bmRequestType.Type = Standard (0).
  *         Reference: USB 2.0 spec, Table 9-4.
  */
enum usb_setup_cmd {
    GET_STATUS          = 0,  /* Read 2-byte status of device/interface/endpoint */
    CLEAR_FEATURE       = 1,  /* Clear a feature (e.g. ENDPOINT_HALT) */
    SET_FEATURE         = 3,  /* Enable a feature */
    SET_ADDRESS         = 5,  /* Assign a new USB address to the device */
    GET_DESCRIPTOR      = 6,  /* Read a descriptor (most commonly used request) */
    SET_DESCRIPTOR      = 7,  /* Write/update a descriptor (rarely used) */
    GET_CONFIGURATION   = 8,  /* Read the index of the currently active configuration */
    SET_CONFIGURATION   = 9   /* Activate a configuration */
};

/**
  * @brief  USB descriptor type codes.
  *
  * @detail These values appear in wValue[15:8] of a GET_DESCRIPTOR request.
  *         Each descriptor type describes a different aspect of the device.
  *
  *         Typical order in which the Host reads descriptors during enumeration:
  *           1. DEVICE_DESC  — Basic info; Host reads 8 bytes first to get bMaxPacketSize
  *           2. DEVICE_DESC  — Full 18-byte read after the second Bus Reset
  *           3. CONFIG_DESC  — 9-byte read first, then full wTotalLength bytes
  *           4. STRING_DESC  — Only if iManufacturer / iProduct / iSerial are non-zero
  */
enum usb_descriptors {
    DEVICE_DESC     = 0x01,  /* Device Descriptor (18 bytes) */
    CONFIG_DESC     = 0x02,  /* Configuration Descriptor (9 + N bytes) */
    STRING_DESC     = 0x03,  /* String Descriptor (variable length, Unicode UTF-16LE) */
    INTERFACE_DESC  = 0x04,  /* Interface Descriptor (9 bytes) — rarely requested directly */
    ENDPOINT_DESC   = 0x05,  /* Endpoint Descriptor (7 bytes) — rarely requested directly */
    HID_DESC        = 0x21,  /* HID Descriptor — HID class only */
    REPORT_DESC     = 0x22   /* HID Report Descriptor — describes HID data format */
};

/**
  * @brief  Function pointer table for dispatching USB descriptor requests.
  *
  * @detail This is a "vtable" pattern that decouples the transport layer
  *         (PCD callbacks) from the application layer (descriptor data).
  *         When a GET_DESCRIPTOR request arrives, the callback simply calls
  *         the appropriate function pointer without needing to know the content.
  *
  *         All function pointers share the same signature:
  *           uint8_t* func(USB_Speed_t speed, uint16_t* length)
  *           - speed  : current USB speed (allows speed-specific descriptors if needed)
  *           - length : [OUT] the function writes the descriptor's byte count here
  *           - return : pointer to the buffer containing the descriptor data
  *
  *         In main.c, only two entries are currently assigned:
  *           g_usb_DescHandler.GetDeviceDescriptor           = usb_GetDeviceDesc;
  *           g_usb_DescHandler.GetConfigurationStrDescriptor = usb_GetConfigStrDesc;
  *
  *         All other entries remain NULL. Calling a NULL function pointer will
  *         trigger a hard fault — assign or add NULL-guard checks before use.
  */
typedef struct usb_descriptors_handler {
    /* Returns the Device Descriptor when Host sends GET_DESCRIPTOR(Device) */
    uint8_t* (*GetDeviceDescriptor)(USB_Speed_t speed, uint16_t* length);

    /* Returns String Descriptor index 0 — Language ID string (e.g. 0x0409 = English US) */
    uint8_t* (*GetLangIDStrDescriptor)(USB_Speed_t speed, uint16_t* length);

    /* Returns the Manufacturer String Descriptor (referenced by iManufacturer) */
    uint8_t* (*GetManufacturerStrDescriptor)(USB_Speed_t speed, uint16_t* length);

    /* Returns the Product String Descriptor (referenced by iProduct) */
    uint8_t* (*GetProductStrDescriptor)(USB_Speed_t speed, uint16_t* length);

    /* Returns the Serial Number String Descriptor (referenced by iSerialNumber) */
    uint8_t* (*GetSerialDescriptor)(USB_Speed_t speed, uint16_t* length);

    /* Returns the Configuration String Descriptor (referenced by iConfiguration) */
    uint8_t* (*GetConfigurationStrDescriptor)(USB_Speed_t speed, uint16_t* length);

    /* Returns the Interface String Descriptor (referenced by iInterface) */
    uint8_t* (*GetInterfaceStrDescriptor)(USB_Speed_t speed, uint16_t* length);

    /* Returns a user-defined String Descriptor, if supported */
    uint8_t* (*GetUserStrDescriptor)(USB_Speed_t speed, uint16_t* length);

    /* Returns the BOS (Binary device Object Store) Descriptor — USB 3.x feature */
    uint8_t* (*GetBOSDescriptor)(USB_Speed_t speed, uint16_t* length);

} USB_Descriptors_Handle_t;

/**
  * @brief  Device Descriptor — the first and mandatory descriptor of every USB device.
  *
  * @detail Fixed size: 18 bytes (bLength is always 18).
  *         Contains the most fundamental device-level information.
  *
  *         Layout per USB 2.0 spec (Table 9-8):
  *         ┌─────────────────────┬──────┬──────────────────────────────────────┐
  *         │ Field               │ Size │ Value in this implementation          │
  *         ├─────────────────────┼──────┼──────────────────────────────────────┤
  *         │ bLength             │  1   │ 18 (0x12)                            │
  *         │ bDescriptorType     │  1   │ 0x01 (Device)                        │
  *         │ bcdUSB              │  2   │ 0x0200 (USB 2.0)                     │
  *         │ bDeviceClass        │  1   │ 0x00 (class defined per Interface)   │
  *         │ bDeviceSubClass     │  1   │ 0x00                                 │
  *         │ bDeviceProtocol     │  1   │ 0x00                                 │
  *         │ bMaxPacketSize      │  1   │ 64 (EP0 max packet size)             │
  *         │ idVendor            │  2   │ 0x0370 (user-defined)			        │
  *         │ idProduct           │  2   │ 0x0050 (user-defined)                │
  *         │ bcdDevice           │  2   │ 0x0100 (device version 1.0)          │
  *         │ iManufacturer       │  1   │ 0 (no string)                        │
  *         │ iProduct            │  1   │ 0 (no string)                        │
  *         │ iSerialNumber       │  1   │ 0 (no string)                        │
  *         │ bNumConfigurations  │  1   │ 1                                    │
  *         └─────────────────────┴──────┴──────────────────────────────────────┘
  *
  * @note   __attribute__((packed)) is mandatory to prevent padding.
  */
typedef struct __attribute__((packed)) usb_desc_device_descriptor {
    uint8_t  bLength;            /* Size of this descriptor = 18 bytes */
    uint8_t  bDescriptorType;    /* Descriptor type = 0x01 (Device) */
    uint16_t bcdUSB;             /* USB spec version: 0x0110=USB1.1, 0x0200=USB2.0 */
    uint8_t  bDeviceClass;       /* 0x00 = each Interface declares its own class
                                  * 0xFF = Vendor Specific for the whole device */
    uint8_t  bDeviceSubClass;    /* Subclass code (depends on bDeviceClass) */
    uint8_t  bDeviceProtocol;    /* Protocol code (depends on bDeviceClass) */
    uint8_t  bMaxPacketSize;     /* EP0 max packet size: must be 8, 16, 32, or 64 */
    uint16_t idVendor;           /* Vendor ID — should be registered with USB-IF */
    uint16_t idProduct;          /* Product ID — assigned by the vendor */
    uint16_t bcdDevice;          /* Device release version in BCD format */
    uint8_t  iManufacturer;      /* Index into String Descriptor table (0 = none) */
    uint8_t  iProduct;           /* Index into String Descriptor table (0 = none) */
    uint8_t  iSerialNumber;      /* Index into String Descriptor table (0 = none) */
    uint8_t  bNumConfigurations; /* Number of available configurations */
} USB_DeviceDesc_t;

/**
  * @brief  Configuration Descriptor — the header of a Configuration block.
  *
  * @detail Describes one "configuration" of the device. A device can have
  *         multiple configurations (e.g. bus-powered vs. self-powered), though
  *         most devices have only one. The Host activates a configuration via
  *         the SET_CONFIGURATION request.
  *
  *         This struct alone is 9 bytes. wTotalLength includes the bytes of all
  *         Interface and Endpoint descriptors that follow in the full block.
  *
  * @note   __attribute__((packed)) is mandatory.
  */
typedef struct __attribute__((packed)) usb_desc_config_descriptor {
    uint8_t  bLength;               /* = 9 bytes */
    uint8_t  bDescriptorType;       /* = 0x02 (Configuration) */
    uint16_t wTotalLength;          /* Total byte length of Config + Interface + Endpoint block */
    uint8_t  bNumInterfaces;        /* Number of interfaces in this configuration */
    uint8_t  bConfigurationValue;   /* Value used in SET_CONFIGURATION to select this config */
    uint8_t  iConfiguration;        /* String Descriptor index (0 = none) */
    uint8_t  bmAttributes;          /* Bit[7]=1 (reserved), Bit[6]=Self-powered,
                                     * Bit[5]=Remote Wakeup, Bit[4:0]=0
                                     * 0x80 = Bus-powered, no remote wakeup */
    uint8_t  bMaxPower;             /* Max current draw in 2mA units.
                                     * 0x32 = 50 × 2mA = 100mA */
} USB_ConfigDesc_t;

/**
  * @brief  Interface Descriptor — describes one interface within a configuration.
  *
  * @detail A configuration can contain multiple interfaces. Each interface is an
  *         independent set of endpoints serving one logical function (e.g. an
  *         Audio device may have an Audio Control interface and an Audio Streaming
  *         interface as two separate entries).
  *
  *         Size: 9 bytes.
  *
  */
typedef struct __attribute__((packed)) usb_desc_interface_descriptor {
    uint8_t  bLength;              /* = 9 bytes */
    uint8_t  bDescriptorType;      /* = 0x04 (Interface) */
    uint8_t  bInterfaceNumber;     /* Zero-based index of this interface */
    uint8_t  bAlternateSetting;    /* Alternate setting index (0 = default) */
    uint8_t  bNumEndpoints;        /* Number of endpoints used (excluding EP0) */
    uint8_t  bInterfaceClass;      /* Class code: 0xFF = Vendor Specific */
    uint8_t  bInterfaceSubClass;   /* Subclass code */
    uint8_t  bInterfaceProtocol;   /* Protocol code */
    uint8_t  iInterface;           /* String Descriptor index (0 = none) */
} USB_InterfaceDesc_t;

/**
  * @brief  Endpoint Descriptor — describes one endpoint within an interface.
  *
  * @detail Each endpoint is a one-way data pipe between Host and Device.
  *         EP0 does not need its own descriptor (covered by Device Descriptor).
  *
  *         Size: 7 bytes.
  *
  *         bEndpointAddress bit layout:
  *           Bit[3:0] = Endpoint number (0–15)
  *           Bit[6:4] = Reserved (must be 0)
  *           Bit[7]   = Direction: 0=OUT (Host→Device), 1=IN (Device→Host)
  *
  *         bmAttributes bit layout:
  *           Bit[1:0] = Transfer type:
  *                      00 = Control
  *                      01 = Isochronous
  *                      10 = Bulk
  *                      11 = Interrupt
  *           Bit[7:2] = Reserved (for non-Isochronous endpoints)
  *
  */
typedef struct __attribute__((packed)) usb_desc_ep_descriptor {
    uint8_t  bLength;           /* = 7 bytes */
    uint8_t  bDescriptorType;   /* = 0x05 (Endpoint) */
    uint8_t  bEndpointAddress;  /* EP address: Bit[3:0]=EP number, Bit[7]=direction */
    uint8_t  bmAttributes;      /* Bit[1:0]: transfer type — 0x02 = Bulk */
    uint16_t wMaxPacketSize;    /* Maximum packet size in bytes */
    uint8_t  bInterval;         /* Polling interval (only for Interrupt/Isochronous) */
} USB_EndpointDesc_t;

/**
  * @brief  Full Configuration Descriptor block — all related descriptors in one struct.
  *
  * @detail When the Host sends GET_DESCRIPTOR(Configuration), the device must
  *         return all associated descriptors as a single contiguous block:
  *
  *         Offset  Struct                Size  Description
  *         ──────  ──────────────────    ────  ──────────────────────────────
  *          0      USB_ConfigDesc_t       9    Configuration Descriptor
  *          9      USB_InterfaceDesc_t    9    Interface 0 Descriptor
  *          18     USB_EndpointDesc_t     7    EP1 OUT Descriptor
  *          25     USB_EndpointDesc_t     7    EP1 IN Descriptor
  *         ──────                        ────
  *         Total                         32   bytes = wTotalLength in Config Descriptor
  *
  * @note   __attribute__((packed)) here ensures no padding between the sub-structs.
  *         However, the sub-structs themselves (USB_InterfaceDesc_t, USB_EndpointDesc_t)
  *         also need their own packed attribute to prevent internal field padding.
  */
typedef struct __attribute__((packed)) {
    USB_ConfigDesc_t    config;     /* Configuration Descriptor (9 bytes) */
    USB_InterfaceDesc_t interface;  /* Interface Descriptor (9 bytes) */
    USB_EndpointDesc_t  ep1_out;    /* EP1 OUT Bulk Descriptor (7 bytes) */
    USB_EndpointDesc_t  ep1_in;     /* EP1 IN  Bulk Descriptor (7 bytes) */
} USB_ConfigDesc_Full_t;

typedef struct __attribute__((packed)) usb_desc_string_descriptor {
    uint8_t  bLength;           /* = 4 bytes */
    uint8_t  bDescriptorType;   /* = 0x03 (String) */
    uint16_t wLANGID0;  		/* Language Code Zero (e.g. 0x0409 English - US) */
} USB_StrDesc_t;

typedef struct __attribute__((packed)) usb_desc_sub_string_descriptor {
    uint8_t  bLength;           /* 52 bytes */
    uint8_t  bDescriptorType;   /* = 0x03 (String) */
    uint8_t  bString[32];	  	/* Unicode Encoded String, UTF16LE */
} USB_SubStrDesc_t;

/**
  * @brief  USB Packet ID (PID) values.
  *
  * @detail Every USB packet begins with a 1-byte PID that identifies the packet type.
  *         The PID byte encodes a 4-bit type field plus its 4-bit bitwise complement
  *         (for error detection):
  *           PID byte = type[3:0] | (~type[3:0] << 4)
  *
  *         PIDs are grouped into four categories:
  *
  *   TOKEN packets — sent by the Host to initiate a transaction:
  *     OUT   (0x87): Host is about to send data to the Device
  *     IN    (0x96): Host wants to receive data from the Device
  *     SETUP (0xB4): Host is sending a SETUP packet (starts a Control Transfer)
  *     SOF   (0xA5): Start of Frame — broadcast every 1ms (Full Speed)
  *     PING  (0x2D): Host checks if Device is ready to receive (USB 2.0 HS only)
  *     SPLIT (0x1E): Used with Transaction Translators in USB Hubs
  *
  *   DATA packets — carry the payload:
  *     DATA0 (0xC3): Data packet with data toggle bit = 0
  *     DATA1 (0xD2): Data packet with data toggle bit = 1
  *     DATA2 (0xE1): Used with High-Speed Isochronous transfers
  *     MDATA (0xF0): Used with High-Speed Isochronous transfers
  *
  *   HANDSHAKE packets — Device response after receiving a DATA packet:
  *     ACK   (0x4B): Data received successfully
  *     NAK   (0x5A): Device not ready (buffer full or empty) — Host will retry
  *     NYET  (0x69): Not Yet — used with High Speed after a PING token
  *     STALL (0x78): Endpoint is in an error state; Host must send CLEAR_FEATURE to recover
  *
  *   SPECIAL:
  *     PRE/ERR (0x3C): Preamble for Low-Speed downstream traffic (or Error in Split transactions)
  *
  * @note  This enum is provided for reference and debugging purposes.
  *        The USB OTG hardware handles all PID generation and checking automatically —
  *        application code never needs to manipulate PID values directly.
  */
enum usb_packet_pid {
    /* TOKEN packets */
    TOKEN_SPLIT     = 0x1E,
    TOKEN_PING      = 0x2D,
    TOKEN_OUT       = 0x87,
    TOKEN_IN        = 0x96,
    TOKEN_SOF       = 0xA5,
    TOKEN_SETUP     = 0xB4,

    /* DATA packets */
    DATA_DATA0      = 0xC3,
    DATA_DATA1      = 0xD2,
    DATA_DATA2      = 0xE1,
    DATA_MDATA      = 0xF0,

    /* HANDSHAKE packets */
    HANDSHAKE_ACK   = 0x4B,
    HANDSHAKE_NAK   = 0x5A,
    HANDSHAKE_NYET  = 0x69,
    HANDSHAKE_STALL = 0x78,

    /* SPECIAL */
    SPECIAL_PRE_ERR = 0x3C
};

#endif /* INC_USB_DEF_H_ */
