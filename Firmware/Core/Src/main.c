/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    main.c
  * @brief   USB Bootloader for STM32F411CEU6 — main program body.
  *
  * @overview
  *   Implements a bare-metal USB Full-Speed Device (HAL PCD) that receives
  *   commands from a Python host script over Bulk Endpoint 1 and executes:
  *     - CMD_ERASE  — Erase a Flash sector.
  *     - CMD_WRITE  — Write 56 bytes of data to Flash.
  *     - CMD_JUMP   — Jump to the application at a given address.
  *
  * ─────────────────────────────────────────────────────────────────────────────
  * USB ENUMERATION FLOW (Control Transfers on EP0)
  * ─────────────────────────────────────────────────────────────────────────────
  *
  *  HOST (macOS / Linux / Windows)      DEVICE (STM32F411)
  *  ─────────────────────────────       ──────────────────
  *
  *  [1] VBUS detected → Bus Reset
  *                                      HAL_PCD_ResetCallback()
  *                                        └─ Open EP0 IN + EP0 OUT
  *                                        └─ Open EP1 IN + EP1 OUT
  *                                        └─ Arm EP0 OUT to receive SETUP
  *
  *  [2] SETUP: GET_DESCRIPTOR(Device, wLength=8)
  *      ──────────────────────────────────────►
  *                                      HAL_PCD_SetupStageCallback()
  *                                        └─ usb_GetDeviceDesc() → 8 bytes
  *
  *  [3] Token IN → host receives 8 bytes
  *      ◄──────────────────────────────────────
  *                                      HAL_PCD_DataInStageCallback()
  *                                        └─ Arm EP0 OUT for ZLP
  *
  *  [4] ZLP → Status Stage ACK
  *      ──────────────────────────────────────►
  *                                      HAL_PCD_DataOutStageCallback()
  *                                        └─ Arm EP0 OUT for next SETUP
  *
  *  [5] Bus Reset #2
  *                                      HAL_PCD_ResetCallback() (second time)
  *
  *  [6] SETUP: SET_ADDRESS
  *      ──────────────────────────────────────►
  *                                      HAL_PCD_SetupStageCallback()
  *                                        └─ Send ZLP ACK
  *                                        └─ HAL_PCD_SetAddress()
  *
  *  [7] SETUP: GET_DESCRIPTOR(Device, wLength=18)
  *      ──────────────────────────────────────►
  *                                      → 18-byte Device Descriptor
  *
  *  [8] SETUP: GET_DESCRIPTOR(Configuration)
  *      ──────────────────────────────────────►
  *                                      → 32-byte Configuration block
  *
  *  [9] Enumeration complete — device appears in System Information.
  *
  * ─────────────────────────────────────────────────────────────────────────────
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics. All rights reserved.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private defines -----------------------------------------------------------*/
/* USER CODE BEGIN PD */
/* See SRAM_START, SRAM_END, PKT_SOF, PKT_EOF in main.h */
/* USER CODE END PD */

/* Private variables ---------------------------------------------------------*/
UART_HandleTypeDef huart2;
PCD_HandleTypeDef  hpcd_USB_OTG_FS;

/* USER CODE BEGIN PV */

/*
 * @var g_deviceDesc / g_lenDeviceDesc
 * Device Descriptor (18 bytes). Sent to the host in response to
 * GET_DESCRIPTOR(Device). g_lenDeviceDesc may be clamped to wLength if
 * the host requests fewer bytes than the full descriptor (common during
 * the first GET_DESCRIPTOR where wLength = 8).
 */
USB_DeviceDesc_t g_deviceDesc;
uint16_t         g_lenDeviceDesc;

/*
 * @var g_configDesc / g_lenConfigDesc
 * Full Configuration Descriptor block (32 bytes):
 *   Configuration (9 B) + Interface (9 B) + EP1 OUT (7 B) + EP1 IN (7 B).
 * Sent in response to GET_DESCRIPTOR(Configuration).
 */
USB_ConfigDesc_Full_t g_configDesc;
uint16_t              g_lenConfigDesc;

/*
 * @var g_langIDDesc / g_lenLangIDDesc
 * String Descriptor — Language ID (4 bytes).
 * Returned for GET_DESCRIPTOR(String, index=0).
 * wLANGID0 = 0x0409 (English US).
 */
USB_StrDesc_t g_langIDDesc;
uint16_t      g_lenLangIDDesc;

/*
 * @var g_manufacturerDesc / g_lenManufacturerDesc
 * String Descriptor — Manufacturer name (String Descriptor index 1).
 */
USB_SubStrDesc_t g_manufacturerDesc;
uint16_t         g_lenManufacturerDesc;

/*
 * @var g_productDesc / g_lenProductDesc
 * String Descriptor — Product name (String Descriptor index 2).
 */
USB_SubStrDesc_t g_productDesc;
uint16_t         g_lenProductDesc;

/*
 * @var g_serialDesc / g_lenSerialDesc
 * String Descriptor — Serial number (String Descriptor index 3).
 */
USB_SubStrDesc_t g_serialDesc;
uint16_t         g_lenSerialDesc;

/*
 * @var g_productStr / g_manufacturerStr / g_serialStr
 * UTF-16LE encoded string content embedded inside the Sub-String Descriptors.
 * Each character occupies 2 bytes: ASCII value followed by 0x00.
 */
static uint8_t g_productStr[] = {
    'S',0, 'T',0, 'M',0, '3',0, '2',0, ' ',0,
    'B',0, 'l',0, 'a',0, 'c',0, 'k',0, ' ',0,
    'P',0, 'i',0, 'l',0, 'l',0
};  /* 32 bytes */

static uint8_t g_manufacturerStr[] = {
    'W',0, 'e',0, 'A',0, 'c',0, 't',0, ' ',0,
    'S',0, 't',0, 'u',0, 'd',0, 'i',0, 'o',0
};  /* 24 bytes */

static uint8_t g_serialStr[] = {'R', 0};  /* 2 bytes */

/*
 * @var g_rawDataBuf
 * Receive buffer for EP1 OUT. The buffer is re-armed after each packet
 * inside HAL_PCD_DataOutStageCallback().
 * Size: 64 bytes (maximum bulk packet size for Full Speed USB).
 */
uint8_t g_rawDataBuf[64];

/*
 * @var g_dataCtx
 * State machine context for the packet parser.
 * Initialised to STATE_WAIT_SOF; reset after every successfully executed command.
 */
DataContext_t g_dataCtx = { .state = STATE_WAIT_SOF };

/*
 * @var g_cmdStatus
 * 1-byte status code sent back to the host after each command execution.
 * Aligned to 4 bytes as required by HAL_PCD_EP_Transmit() on Cortex-M4.
 */
uint8_t g_cmdStatus __attribute__((aligned(4)));

/*
 * @var g_jumpState / g_jumpAddress
 * Two-variable mechanism that defers the application jump out of the
 * USB interrupt context:
 *
 *   BL_JUMP_IDLE    — No pending jump.
 *   BL_JUMP_ARMED   — CMD_JUMP received; ACK is being transmitted on EP1 IN.
 *   BL_JUMP_TRIGGER — ACK successfully sent; main loop will execute the jump.
 *
 * See BL_JumpState_t in main.h for the full rationale.
 */
volatile BL_JumpState_t g_jumpState   = BL_JUMP_IDLE;
uint32_t                g_jumpAddress = 0;

/*
 * @var g_descHandler
 * Descriptor dispatch table (vtable). Each function pointer is called when
 * the host issues a GET_DESCRIPTOR request for the corresponding type.
 *
 * IMPORTANT: Populate all used entries BEFORE calling HAL_PCD_Start() to
 * avoid a race condition where a SETUP packet arrives before the table is ready.
 * NULL entries will cause a Hard Fault if called — add NULL-guard checks or
 * ensure all used entries are assigned.
 */
USB_Descriptors_Handle_t g_descHandler;

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_USART2_UART_Init(void);
static void MX_USB_OTG_FS_PCD_Init(void);

/* USER CODE BEGIN PFP */
uint8_t* usb_GetDeviceDesc(USB_Speed_t speed, uint16_t* length);
uint8_t* usb_GetConfigDesc(USB_Speed_t speed, uint16_t* length);
uint8_t* usb_GetLangIDStrDesc(USB_Speed_t speed, uint16_t* length);
uint8_t* usb_GetManufacturerStrDesc(USB_Speed_t speed, uint16_t* length);
uint8_t* usb_GetProductStrDesc(USB_Speed_t speed, uint16_t* length);
uint8_t* usb_GetSerialStrDesc(USB_Speed_t speed, uint16_t* length);
void     usb_TransmitData(uint8_t ep_addr, uint8_t* data, uint32_t len);
void     usb_ReceiveData(uint8_t ep_addr, uint8_t* data, uint32_t len);
void     usb_SetAddress(uint8_t device_addr);

void pkt_ParseByte(uint8_t byte);
void cmd_Execute(void);

void bl_JumpToApp(uint32_t app_address);
void bl_Cleanse(void);
/* USER CODE END PFP */


/* ── main ────────────────────────────────────────────────────────────────────*/

int main(void)
{
    /* USER CODE BEGIN 1 */

    /* Populate the descriptor vtable BEFORE starting the USB hardware.
     * If a SETUP packet arrives immediately after HAL_PCD_Start(), the
     * callbacks must already have valid function pointers. */
    g_descHandler.GetDeviceDescriptor           = usb_GetDeviceDesc;
    g_descHandler.GetConfigurationStrDescriptor = usb_GetConfigDesc;
    g_descHandler.GetLangIDStrDescriptor        = usb_GetLangIDStrDesc;
    g_descHandler.GetManufacturerStrDescriptor  = usb_GetManufacturerStrDesc;
    g_descHandler.GetProductStrDescriptor       = usb_GetProductStrDesc;
    g_descHandler.GetSerialDescriptor           = usb_GetSerialStrDesc;

    /* USER CODE END 1 */

    HAL_Init();
    SystemClock_Config();

    MX_GPIO_Init();
    MX_USART2_UART_Init();
    MX_USB_OTG_FS_PCD_Init();

    /* USER CODE BEGIN 2 */

    /* Enable the USB interrupt and start listening on the bus. */
    HAL_PCD_Start(&hpcd_USB_OTG_FS);

    /* Assert the 1.5 kΩ pull-up on D+ to signal a Full-Speed Device to the host.
     * The host will issue a Bus Reset shortly after. */
    HAL_PCD_DevConnect(&hpcd_USB_OTG_FS);

    /* USER CODE END 2 */

    /* ── Main Loop ──────────────────────────────────────────────────────────*/
    while (1)
    {
        /* Execute a command once the parser has assembled a complete packet. */
        if (g_dataCtx.state == STATE_PROCESS) {
            cmd_Execute();

            /* Reset the parser so it is ready for the next packet.
             * Disable interrupts during the write to avoid a race with
             * HAL_PCD_DataOutStageCallback(). */
            __disable_irq();
            g_dataCtx.state = STATE_WAIT_SOF;
            __enable_irq();
            usb_ReceiveData(0x01, g_rawDataBuf, 64);
        }

        /* Perform the application jump once the ACK has been sent to the host. */
        if (g_jumpState == BL_JUMP_TRIGGER) {
            g_jumpState = BL_JUMP_IDLE;
            bl_JumpToApp(g_jumpAddress);
        }
    }
}


/* ── HAL PCD Callbacks ───────────────────────────────────────────────────────*/

/**
  * @brief  [HAL PCD Callback] Called when a USB Bus Reset is detected.
  *
  * @detail A Bus Reset occurs at least twice during normal enumeration:
  *   - First time:  the host detects a new device on the bus.
  *   - Second time: after the host reads bMaxPacketSize from the first
  *                  8 bytes of the Device Descriptor.
  *
  *   This callback MUST:
  *   1. Open EP0 IN and EP0 OUT — without EP0, the hardware cannot process
  *      SETUP packets and enumeration cannot proceed.
  *   2. Open EP1 IN and EP1 OUT for the bootloader Bulk transfers.
  *   3. Arm EP0 OUT to receive the next SETUP packet.
  *
  * @param  hpcd  Pointer to the PCD handle.
  */
void HAL_PCD_ResetCallback(PCD_HandleTypeDef *hpcd)
{
    HAL_PCD_EP_Open(hpcd, 0x00, 64, EP_TYPE_CTRL);  /* EP0 OUT — Control */
    HAL_PCD_EP_Open(hpcd, 0x80, 64, EP_TYPE_CTRL);  /* EP0 IN  — Control */
    HAL_PCD_EP_Open(hpcd, 0x01, 64, EP_TYPE_BULK);  /* EP1 OUT — Bulk (host → device) */
    HAL_PCD_EP_Open(hpcd, 0x81, 64, EP_TYPE_BULK);  /* EP1 IN  — Bulk (device → host) */

    HAL_PCD_EP_Receive(hpcd, 0x00, NULL,           0);   /* Arm EP0 for next SETUP  */
    HAL_PCD_EP_Receive(hpcd, 0x01, g_rawDataBuf, 64);    /* Arm EP1 for DATA packet */
}

/**
  * @brief  [HAL PCD Callback] Called when a SETUP packet is received on EP0.
  *
  * @detail Every Control Transfer begins with an 8-byte SETUP packet stored
  *         automatically in hpcd->Setup[8] by the hardware.
  *
  *         Handles three standard requests:
  *
  *   GET_DESCRIPTOR (bRequest = 6)
  *     wValue[15:8] = descriptor type:
  *       0x01 = DEVICE_DESC   → up to 18 bytes
  *       0x02 = CONFIG_DESC   → 32-byte Configuration block
  *       0x03 = STRING_DESC   → wValue[7:0] = string index (0–3)
  *     Actual bytes sent = min(descriptor_size, wLength).
  *
  *   SET_ADDRESS (bRequest = 5)
  *     1. Send a ZLP ACK on the current address.
  *     2. HAL_PCD_SetAddress() switches to the new address after the ZLP.
  *
  *   SET_CONFIGURATION (bRequest = 9)
  *     Open EP1 IN/OUT and send a ZLP ACK.
  *
  * @note   Runs in interrupt context — avoid blocking operations.
  * @param  hpcd  Pointer to the PCD handle.
  */
void HAL_PCD_SetupStageCallback(PCD_HandleTypeDef *hpcd)
{
    USB_Setup_DataPacket_t *setup_pkt = (USB_Setup_DataPacket_t *)hpcd->Setup;

    /* ── CASE 1: GET_DESCRIPTOR ─────────────────────────────────────────── */
    if (setup_pkt->bRequest == GET_DESCRIPTOR)
    {
        switch ((setup_pkt->wValue) >> 8)   /* wValue[15:8] = descriptor type */
        {
        case DEVICE_DESC:
            g_descHandler.GetDeviceDescriptor(USB_SPEED_FULL, &g_lenDeviceDesc);
            if (g_lenDeviceDesc > setup_pkt->wLength)
                g_lenDeviceDesc = setup_pkt->wLength;
            usb_TransmitData(0, (uint8_t *)&g_deviceDesc, g_lenDeviceDesc);
            break;

        case CONFIG_DESC:
            g_descHandler.GetConfigurationStrDescriptor(USB_SPEED_FULL, &g_lenConfigDesc);
            if (g_lenConfigDesc > setup_pkt->wLength)
                g_lenConfigDesc = setup_pkt->wLength;
            usb_TransmitData(0, (uint8_t *)&g_configDesc, g_lenConfigDesc);
            break;

        case STRING_DESC:
            /* wValue[7:0] = string index (pre-defined in the Device Descriptor) */
            switch ((uint8_t)(setup_pkt->wValue))
            {
            case 0:   /* Language ID */
                g_descHandler.GetLangIDStrDescriptor(USB_SPEED_FULL, &g_lenLangIDDesc);
                if (g_lenLangIDDesc > setup_pkt->wLength) g_lenLangIDDesc = setup_pkt->wLength;
                usb_TransmitData(0, (uint8_t *)&g_langIDDesc, g_lenLangIDDesc);
                break;

            case 1:   /* Manufacturer */
                g_descHandler.GetManufacturerStrDescriptor(USB_SPEED_FULL, &g_lenManufacturerDesc);
                if (g_lenManufacturerDesc > setup_pkt->wLength) g_lenManufacturerDesc = setup_pkt->wLength;
                usb_TransmitData(0, (uint8_t *)&g_manufacturerDesc, g_lenManufacturerDesc);
                break;

            case 2:   /* Product */
                g_descHandler.GetProductStrDescriptor(USB_SPEED_FULL, &g_lenProductDesc);
                if (g_lenProductDesc > setup_pkt->wLength) g_lenProductDesc = setup_pkt->wLength;
                usb_TransmitData(0, (uint8_t *)&g_productDesc, g_lenProductDesc);
                break;

            case 3:   /* Serial Number */
                g_descHandler.GetSerialDescriptor(USB_SPEED_FULL, &g_lenSerialDesc);
                if (g_lenSerialDesc > setup_pkt->wLength) g_lenSerialDesc = setup_pkt->wLength;
                usb_TransmitData(0, (uint8_t *)&g_serialDesc, g_lenSerialDesc);
                break;
            }
            break;

        case INTERFACE_DESC: break;  /* Rarely requested directly by the host */
        case ENDPOINT_DESC:  break;  /* Rarely requested directly by the host */
        case HID_DESC:       break;  /* TODO: implement if HID class is added  */
        case REPORT_DESC:    break;  /* TODO: implement if HID class is added  */
        }
    }

    /* ── CASE 2: SET_ADDRESS ────────────────────────────────────────────── */
    else if (setup_pkt->bRequest == SET_ADDRESS)
    {
        /* Send ZLP ACK on the current address first, then switch to the new one. */
        usb_TransmitData(0, NULL, 0);
        usb_SetAddress(setup_pkt->wValue);
    }

    /* ── CASE 3: SET_CONFIGURATION ──────────────────────────────────────── */
    else if (setup_pkt->bRequest == SET_CONFIGURATION)
    {
        if (setup_pkt->wValue == 1)   /* Must match bConfigurationValue in the descriptor */
        {
            HAL_PCD_EP_Open(&hpcd_USB_OTG_FS, 0x81, 64, EP_TYPE_BULK);  /* EP1 IN  */
            HAL_PCD_EP_Open(&hpcd_USB_OTG_FS, 0x01, 64, EP_TYPE_BULK);  /* EP1 OUT */

            hpcd->State = HAL_PCD_STATE_READY;

            usb_ReceiveData(0x01, g_rawDataBuf, 64);  /* Arm EP1 OUT */
            usb_TransmitData(0, NULL, 0);             /* ZLP ACK     */
        }
    }
}

/**
  * @brief  [HAL PCD Callback] Called when a DATA OUT packet has been received.
  *
  * @detail Triggered in two scenarios:
  *   1. EP0 (epnum=0): Host sent a ZLP — Status Stage of a Control Read transfer.
  *      Action: Re-arm EP0 OUT for the next SETUP packet.
  *
  *   2. EP1 (epnum=1): Host sent a bootloader command packet.
  *      Action: Feed each received byte into the packet parser state machine.
  *              Re-arm EP1 OUT only if the parser has not yet reached STATE_PROCESS
  *              (avoids overwriting g_rawDataBuf while the main loop reads it).
  *
  * @param  hpcd   Pointer to the PCD handle.
  * @param  epnum  Endpoint number that received data.
  */
void HAL_PCD_DataOutStageCallback(PCD_HandleTypeDef *hpcd, uint8_t epnum)
{
    if (epnum == 0)
    {
        /* Re-arm EP0 OUT to receive the next SETUP packet. */
        usb_ReceiveData(0, NULL, 0);
    }
    else if (epnum == 1)
    {
        uint32_t rx_count = HAL_PCD_EP_GetRxCount(hpcd, 0x01);

        /* Pass every received byte through the packet parser. */
        for (uint32_t i = 0; i < rx_count; i++) {
            pkt_ParseByte(g_rawDataBuf[i]);
        }

        /* Re-arm EP1 OUT for the next packet, unless a complete packet is
         * waiting in STATE_PROCESS (main loop will re-arm after execution). */
        if (g_dataCtx.state != STATE_PROCESS) {
            usb_ReceiveData(0x01, g_rawDataBuf, 64);
        }
    }
}

/**
  * @brief  [HAL PCD Callback] Called after a DATA IN packet has been sent.
  *
  * @detail Triggered after:
  *   - Device sent descriptor data (response to GET_DESCRIPTOR).
  *   - Device sent a ZLP ACK (response to SET_ADDRESS / SET_CONFIGURATION).
  *   - Device sent a 1-byte status ACK (response to CMD_ERASE / CMD_WRITE / CMD_JUMP).
  *
  *   For CMD_JUMP: once the ACK has been delivered, transition g_jumpState to
  *   BL_JUMP_TRIGGER so the main loop can safely shut down USB and jump.
  *   The jump must NOT happen inside this interrupt — the USB stack would not
  *   have time to complete the transfer handshake.
  *
  * @param  hpcd   Pointer to the PCD handle.
  * @param  epnum  Endpoint number that finished transmitting.
  */
void HAL_PCD_DataInStageCallback(PCD_HandleTypeDef *hpcd, uint8_t epnum)
{
    if (epnum == 0)
    {
        /* Open EP0 OUT to receive the ZLP Status Stage from the host. */
        usb_ReceiveData(0, NULL, 0);
    }
    else if (epnum == 1)
    {
        /* If a jump is pending and the ACK just finished, signal the main loop. */
        if (g_jumpState == BL_JUMP_ARMED) {
            g_jumpState = BL_JUMP_TRIGGER;
        }
    }
}


/* ── USB Descriptor Builders ─────────────────────────────────────────────────*/

/**
  * @brief  Build the Device Descriptor and return a pointer to it.
  *
  * @detail The Device Descriptor (18 bytes) is the first descriptor the host
  *         requests during enumeration. Key fields:
  *           - bcdUSB = 0x0200        → USB 2.0 compliant
  *           - bDeviceClass = 0x00    → class declared at Interface level
  *           - bMaxPacketSize = 64    → EP0 maximum packet size
  *           - idVendor = 0x0370      → user-defined VID
  *           - idProduct = 0x0050     → user-defined PID
  *           - iManufacturer = 1      → points to String Descriptor index 1
  *           - iProduct = 2           → points to String Descriptor index 2
  *           - iSerialNumber = 3      → points to String Descriptor index 3
  *
  * @param  speed   USB speed (USB_SPEED_FULL for STM32F411).
  * @param  length  [OUT] Set to sizeof(USB_DeviceDesc_t) = 18 bytes.
  * @retval Pointer to g_deviceDesc.
  */
uint8_t* usb_GetDeviceDesc(USB_Speed_t speed, uint16_t *length)
{
    if (speed == USB_SPEED_FULL)
    {
        g_deviceDesc.bLength            = 18;
        g_deviceDesc.bDescriptorType    = 0x01;
        g_deviceDesc.bcdUSB             = 0x0200;
        g_deviceDesc.bDeviceClass       = 0x00;
        g_deviceDesc.bDeviceSubClass    = 0x00;
        g_deviceDesc.bDeviceProtocol    = 0x00;
        g_deviceDesc.bMaxPacketSize     = 64;
        g_deviceDesc.idVendor           = 0x0370;
        g_deviceDesc.idProduct          = 0x0050;
        g_deviceDesc.bcdDevice          = 0x0100;
        g_deviceDesc.iManufacturer      = 0x01;
        g_deviceDesc.iProduct           = 0x02;
        g_deviceDesc.iSerialNumber      = 0x03;
        g_deviceDesc.bNumConfigurations = 0x01;

        *length = sizeof(g_deviceDesc);  /* = 18 bytes */
    }

    return (uint8_t *)&g_deviceDesc;
}

/**
  * @brief  Build the full Configuration Descriptor block and return a pointer to it.
  *
  * @detail GET_DESCRIPTOR(Configuration) requires the device to return all
  *         associated descriptors as a single contiguous block:
  *
  *         Offset  Size  Descriptor
  *         ──────  ────  ──────────────────────────────────
  *          0       9    Configuration Descriptor
  *          9       9    Interface Descriptor
  *          18      7    EP1 OUT Descriptor (Bulk, host→device)
  *          25      7    EP1 IN  Descriptor (Bulk, device→host)
  *         ──────  ────
  *         Total   32   bytes = wTotalLength
  *
  *         Notable fields:
  *           - bInterfaceClass = 0xFF → Vendor Specific (no standard class driver)
  *           - bNumEndpoints   = 2    → EP1 IN + EP1 OUT
  *           - bMaxPower       = 0x32 → 50 × 2 mA = 100 mA
  *
  * @param  speed   USB speed.
  * @param  length  [OUT] Set to sizeof(USB_ConfigDesc_Full_t) = 32 bytes.
  * @retval Pointer to g_configDesc.
  */
uint8_t* usb_GetConfigDesc(USB_Speed_t speed, uint16_t *length)
{
    if (speed == USB_SPEED_FULL)
    {
        /* Configuration Descriptor (9 bytes) */
        g_configDesc.config.bLength             = 0x09;
        g_configDesc.config.bDescriptorType     = 0x02;
        g_configDesc.config.wTotalLength        = sizeof(USB_ConfigDesc_Full_t);
        g_configDesc.config.bNumInterfaces      = 0x01;
        g_configDesc.config.bConfigurationValue = 0x01;
        g_configDesc.config.iConfiguration      = 0x00;
        g_configDesc.config.bmAttributes        = 0x80;  /* Bus-powered; Bit[7]=1 (reserved) */
        g_configDesc.config.bMaxPower           = 0x32;  /* 100 mA */

        /* Interface Descriptor (9 bytes) */
        g_configDesc.interface.bLength            = 0x09;
        g_configDesc.interface.bDescriptorType    = 0x04;
        g_configDesc.interface.bInterfaceNumber   = 0x00;
        g_configDesc.interface.bAlternateSetting  = 0x00;
        g_configDesc.interface.bNumEndpoints      = 0x02;
        g_configDesc.interface.bInterfaceClass    = 0xFF;  /* Vendor Specific */
        g_configDesc.interface.bInterfaceSubClass = 0x00;
        g_configDesc.interface.bInterfaceProtocol = 0x00;
        g_configDesc.interface.iInterface         = 0x00;

        /* EP1 OUT Descriptor (7 bytes) — receives data from host */
        g_configDesc.ep1_out.bLength          = 0x07;
        g_configDesc.ep1_out.bDescriptorType  = 0x05;
        g_configDesc.ep1_out.bEndpointAddress = 0x01;  /* EP1, OUT (bit 7 = 0) */
        g_configDesc.ep1_out.bmAttributes     = 0x02;  /* Bulk */
        g_configDesc.ep1_out.wMaxPacketSize   = 0x40;  /* 64 bytes */
        g_configDesc.ep1_out.bInterval        = 0x00;

        /* EP1 IN Descriptor (7 bytes) — sends data to host */
        g_configDesc.ep1_in.bLength          = 0x07;
        g_configDesc.ep1_in.bDescriptorType  = 0x05;
        g_configDesc.ep1_in.bEndpointAddress = 0x81;  /* EP1, IN (bit 7 = 1) */
        g_configDesc.ep1_in.bmAttributes     = 0x02;  /* Bulk */
        g_configDesc.ep1_in.wMaxPacketSize   = 0x40;  /* 64 bytes */
        g_configDesc.ep1_in.bInterval        = 0x00;

        *length = sizeof(g_configDesc);  /* = 32 bytes */
    }

    return (uint8_t *)&g_configDesc;
}

uint8_t* usb_GetLangIDStrDesc(USB_Speed_t speed, uint16_t *length)
{
    if (speed == USB_SPEED_FULL)
    {
        g_langIDDesc.bLength         = 4;
        g_langIDDesc.bDescriptorType = 0x03;
        g_langIDDesc.wLANGID0        = 0x0409;  /* English US */
        *length = sizeof(g_langIDDesc);
    }
    return (uint8_t *)&g_langIDDesc;
}

uint8_t* usb_GetManufacturerStrDesc(USB_Speed_t speed, uint16_t *length)
{
    if (speed == USB_SPEED_FULL)
    {
        g_manufacturerDesc.bLength         = 2 + sizeof(g_manufacturerStr);
        g_manufacturerDesc.bDescriptorType = 0x03;
        memcpy(g_manufacturerDesc.bString, g_manufacturerStr, sizeof(g_manufacturerStr));
        *length = sizeof(g_manufacturerDesc);
    }
    return (uint8_t *)&g_manufacturerDesc;
}

uint8_t* usb_GetProductStrDesc(USB_Speed_t speed, uint16_t *length)
{
    if (speed == USB_SPEED_FULL)
    {
        g_productDesc.bLength         = 2 + sizeof(g_productStr);
        g_productDesc.bDescriptorType = 0x03;
        memcpy(g_productDesc.bString, g_productStr, sizeof(g_productStr));
        *length = sizeof(g_productDesc);
    }
    return (uint8_t *)&g_productDesc;
}

uint8_t* usb_GetSerialStrDesc(USB_Speed_t speed, uint16_t *length)
{
    if (speed == USB_SPEED_FULL)
    {
        g_serialDesc.bLength         = 2 + sizeof(g_serialStr);
        g_serialDesc.bDescriptorType = 0x03;
        memcpy(g_serialDesc.bString, g_serialStr, sizeof(g_serialStr));
        *length = sizeof(g_serialDesc);
    }
    return (uint8_t *)&g_serialDesc;
}


/* ── USB Transport Wrappers ──────────────────────────────────────────────────*/

/**
  * @brief  Queue data for transmission on the specified endpoint (non-blocking).
  *
  * @detail Places data into the TX FIFO. The hardware transmits it when the
  *         host issues a Token IN for that endpoint.
  *         HAL_PCD_DataInStageCallback() fires once the transfer is complete.
  *
  * @param  ep_addr  Endpoint address (0x00 = EP0, 0x81 = EP1 IN, …).
  * @param  data     Pointer to the data buffer (NULL for a ZLP).
  * @param  len      Number of bytes to send (0 = send a Zero-Length Packet).
  */
void usb_TransmitData(uint8_t ep_addr, uint8_t *data, uint32_t len)
{
    HAL_PCD_EP_Transmit(&hpcd_USB_OTG_FS, ep_addr, data, len);
}

/**
  * @brief  Arm an endpoint to receive data from the host (non-blocking).
  *
  * @detail HAL_PCD_DataOutStageCallback() fires once data is received.
  *         Pass data=NULL and len=0 to arm for a ZLP (Status Stage).
  *
  * @param  ep_addr  Endpoint address (0x00 = EP0, 0x01 = EP1 OUT, …).
  * @param  data     Pointer to the receive buffer (NULL for ZLP).
  * @param  len      Size of the receive buffer in bytes (0 for ZLP).
  */
void usb_ReceiveData(uint8_t ep_addr, uint8_t *data, uint32_t len)
{
    HAL_PCD_EP_Receive(&hpcd_USB_OTG_FS, ep_addr, data, len);
}

/**
  * @brief  Assign a new USB address to the device.
  *
  * @detail The new address takes effect only AFTER the ZLP ACK for the
  *         SET_ADDRESS request has been successfully sent. HAL handles
  *         this ordering internally.
  *
  * @param  device_addr  New USB address (1–127), assigned by the host.
  */
void usb_SetAddress(uint8_t device_addr)
{
    HAL_PCD_SetAddress(&hpcd_USB_OTG_FS, device_addr);
}


/* ── Packet Parser & Command Executor ───────────────────────────────────────*/

/**
  * @brief  Feed one byte into the packet parser state machine.
  *
  * @detail Called from HAL_PCD_DataOutStageCallback() for every byte
  *         received on EP1 OUT. The state machine progresses through:
  *
  *   WAIT_SOF    → (0xA5) → GET_CMD
  *   GET_CMD     → store cmd → GET_LEN
  *   GET_LEN     → store len → GET_PAYLOAD (if len > 0) or WAIT_EOF
  *   GET_PAYLOAD → collect bytes → WAIT_EOF (when payload_len bytes received)
  *   WAIT_EOF    → (0x55) → PROCESS ; else → WAIT_SOF (resync on error)
  *
  * @param  byte  Byte received from USB EP1 OUT.
  */
void pkt_ParseByte(uint8_t byte)
{
    switch (g_dataCtx.state)
    {
    case STATE_WAIT_SOF:
        if (byte == PKT_SOF) {
            g_dataCtx.state    = STATE_GET_CMD;
            g_dataCtx.rx_index = 0;
        }
        break;

    case STATE_GET_CMD:
        g_dataCtx.command = (HostCmd_t)byte;
        g_dataCtx.state   = STATE_GET_LEN;
        break;

    case STATE_GET_LEN:
        g_dataCtx.payload_len = byte;
        g_dataCtx.state = (byte > 0) ? STATE_GET_PAYLOAD : STATE_WAIT_EOF;
        break;

    case STATE_GET_PAYLOAD:
        g_dataCtx.payload[g_dataCtx.rx_index++] = byte;
        if (g_dataCtx.rx_index >= g_dataCtx.payload_len) {
            g_dataCtx.state = STATE_WAIT_EOF;
        }
        break;

    case STATE_WAIT_EOF:
        g_dataCtx.state = (byte == PKT_EOF) ? STATE_PROCESS : STATE_WAIT_SOF;
        break;

    default:
        g_dataCtx.state = STATE_WAIT_SOF;
        break;
    }
}

/**
  * @brief  Execute the command assembled by pkt_ParseByte().
  *
  * @detail Called from the main loop when g_dataCtx.state == STATE_PROCESS.
  *         Always replies to the host with a 1-byte status code on EP1 IN.
  *
  *         Payload layout per command:
  *           CMD_ERASE: payload[0]         = sector number
  *           CMD_WRITE: payload[0..3]      = target address (little-endian)
  *                      payload[4..59]     = 56 bytes of data
  *           CMD_JUMP:  payload[0..3]      = jump address (little-endian)
  */
void cmd_Execute(void)
{
    switch (g_dataCtx.command)
    {
    case CMD_ERASE:
    {
        g_cmdStatus = (uint8_t)flash_Erase(g_dataCtx.payload[0]);
        usb_TransmitData(0x81, &g_cmdStatus, 1);
        break;
    }

    case CMD_WRITE:
    {
        uint32_t addr = (uint32_t)g_dataCtx.payload[0]
                      | ((uint32_t)g_dataCtx.payload[1] << 8)
                      | ((uint32_t)g_dataCtx.payload[2] << 16)
                      | ((uint32_t)g_dataCtx.payload[3] << 24);

        uint8_t *data = &g_dataCtx.payload[4];

        g_cmdStatus = (uint8_t)flash_Program(addr, data, 56);
        usb_TransmitData(0x81, &g_cmdStatus, 1);
        break;
    }

    case CMD_JUMP:
    {
        g_jumpAddress = (uint32_t)g_dataCtx.payload[0]
                      | ((uint32_t)g_dataCtx.payload[1] << 8)
                      | ((uint32_t)g_dataCtx.payload[2] << 16)
                      | ((uint32_t)g_dataCtx.payload[3] << 24);

        g_cmdStatus = (uint8_t)flash_OK;
        usb_TransmitData(0x81, &g_cmdStatus, 1);

        /* Mark the jump as pending. The actual jump happens in the main loop
         * after DataInStageCallback promotes g_jumpState to BL_JUMP_TRIGGER,
         * guaranteeing the ACK reaches the host before USB is shut down. */
        g_jumpState = BL_JUMP_ARMED;
        break;
    }

    default:
        break;
    }
}


/* ── Bootloader Jump ─────────────────────────────────────────────────────────*/

/**
  * @brief  Jump to the application located at @p app_address.
  *
  * @detail Standard Cortex-M4 application jump sequence:
  *   1. Validate: read the initial MSP from word 0 of the vector table;
  *      it must fall within SRAM_START–SRAM_END.
  *   2. Disable all interrupts.
  *   3. Clean up USB and peripherals (bl_Cleanse).
  *   4. Update VTOR to the application's vector table.
  *   5. Restore the application's Main Stack Pointer.
  *   6. Read the Reset Handler address from word 1 of the vector table.
  *   7. Re-enable interrupts and call the Reset Handler.
  *
  * @note   Returns immediately without jumping if the initial MSP is not
  *         within the valid SRAM range.
  *
  * @param  app_address  Start address of the application's vector table
  *                      (e.g. 0x0800C000).
  */
void bl_JumpToApp(uint32_t app_address)
{
    /* Validate: initial MSP must reside in SRAM */
    uint32_t initial_msp = *(volatile uint32_t *)app_address;
    if ((initial_msp < SRAM_START) || (initial_msp > SRAM_END)) {
        return;
    }

    __disable_irq();
    bl_Cleanse();

    /* Redirect the Vector Table Offset Register to the application */
    SCB->VTOR = app_address;

    /* Restore the application's Main Stack Pointer */
    __set_MSP(initial_msp);

    /* Fetch the Reset Handler address (second word of the vector table) */
    uint32_t reset_handler_addr = *(volatile uint32_t *)(app_address + 4);
    void (*app_reset_handler)(void) = (void *)reset_handler_addr;

    __enable_irq();
    app_reset_handler();
}

/**
  * @brief  Shut down USB and HAL peripherals before jumping to the application.
  *
  * @detail Disables the USB interrupt, disconnects D+, de-initialises the USB
  *         peripheral, resets RCC and HAL, and stops SysTick so the application
  *         can initialise everything from scratch.
  *
  * @note   Must be called with interrupts disabled (__disable_irq()).
  */
void bl_Cleanse(void)
{
    HAL_NVIC_DisableIRQ(OTG_FS_IRQn);
    HAL_PCD_DevDisconnect(&hpcd_USB_OTG_FS);
    HAL_PCD_DeInit(&hpcd_USB_OTG_FS);
    HAL_RCC_DeInit();
    HAL_DeInit();

    SysTick->CTRL = 0;
    SysTick->LOAD = 0;
    SysTick->VAL  = 0;
}

/* USER CODE END 4 */


/* ── HAL-generated peripheral init (auto-generated by CubeMX) ───────────────*/

void SystemClock_Config(void)
{
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    RCC_OscInitStruct.HSEState       = RCC_HSE_ON;
    RCC_OscInitStruct.PLL.PLLState   = RCC_PLL_ON;
    RCC_OscInitStruct.PLL.PLLSource  = RCC_PLLSOURCE_HSE;
    RCC_OscInitStruct.PLL.PLLM       = 15;
    RCC_OscInitStruct.PLL.PLLN       = 144;
    RCC_OscInitStruct.PLL.PLLP       = RCC_PLLP_DIV8;
    RCC_OscInitStruct.PLL.PLLQ       = 5;
    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK) Error_Handler();

    RCC_ClkInitStruct.ClockType      = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK
                                     | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    RCC_ClkInitStruct.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_ClkInitStruct.AHBCLKDivider  = RCC_SYSCLK_DIV1;
    RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
    RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;
    if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_1) != HAL_OK) Error_Handler();
}

static void MX_USART2_UART_Init(void)
{
    huart2.Instance          = USART2;
    huart2.Init.BaudRate     = 115200;
    huart2.Init.WordLength   = UART_WORDLENGTH_8B;
    huart2.Init.StopBits     = UART_STOPBITS_1;
    huart2.Init.Parity       = UART_PARITY_NONE;
    huart2.Init.Mode         = UART_MODE_TX_RX;
    huart2.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    huart2.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&huart2) != HAL_OK) Error_Handler();
}

static void MX_USB_OTG_FS_PCD_Init(void)
{
    hpcd_USB_OTG_FS.Instance                 = USB_OTG_FS;
    hpcd_USB_OTG_FS.Init.dev_endpoints       = 4;
    hpcd_USB_OTG_FS.Init.speed               = PCD_SPEED_FULL;
    hpcd_USB_OTG_FS.Init.dma_enable          = DISABLE;
    hpcd_USB_OTG_FS.Init.phy_itface          = PCD_PHY_EMBEDDED;
    hpcd_USB_OTG_FS.Init.Sof_enable          = DISABLE;
    hpcd_USB_OTG_FS.Init.low_power_enable    = DISABLE;
    hpcd_USB_OTG_FS.Init.lpm_enable          = DISABLE;
    hpcd_USB_OTG_FS.Init.vbus_sensing_enable = DISABLE;
    hpcd_USB_OTG_FS.Init.use_dedicated_ep1   = DISABLE;
    if (HAL_PCD_Init(&hpcd_USB_OTG_FS) != HAL_OK) Error_Handler();

    /* STM32F411 total FIFO: 1.25 KB = 320 words */
    HAL_PCDEx_SetRxFiFo(&hpcd_USB_OTG_FS, 0x80);    /* Shared RX FIFO: 128 words = 512 bytes */
    HAL_PCDEx_SetTxFiFo(&hpcd_USB_OTG_FS, 0, 0x40); /* EP0 TX FIFO:   64 words  = 256 bytes */
    HAL_PCDEx_SetTxFiFo(&hpcd_USB_OTG_FS, 1, 0x40); /* EP1 TX FIFO:   64 words  = 256 bytes */
}

static void MX_GPIO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOH_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();

    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_13, GPIO_PIN_RESET);

    GPIO_InitStruct.Pin   = GPIO_PIN_13;
    GPIO_InitStruct.Mode  = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull  = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);
}

void Error_Handler(void)
{
    __disable_irq();
    while (1) {}
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
    /* User can add their own implementation here. */
}
#endif
