/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    main.h
  * @brief   Type definitions and macros for the USB Bootloader (STM32F411CEU6).
  *
  * This header defines:
  *   - SRAM address boundaries used to validate the application's initial MSP.
  *   - Packet framing bytes (SOF / EOF) that must match the host-side values
  *     in ``protocol.py``.
  *   - HostCmd_t  — command codes sent from the host to the device.
  *   - USB_RxState_t — states of the packet parser state machine.
  *   - DataContext_t  — context struct for the packet parser.
  *   - BL_JumpState_t — three-state machine that defers the application jump
  *     until the USB ACK has been transmitted.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics. All rights reserved.
  *
  * This software is licensed under terms found in the LICENSE file in the
  * root directory of this software component. If no LICENSE file is present
  * it is provided AS-IS.
  ******************************************************************************
  */
/* USER CODE END Header */

#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32f4xx_hal.h"
#include <string.h>

/* USER CODE BEGIN Includes */
#include "usb_def.h"
#include "flash.h"
/* USER CODE END Includes */

/* Exported defines ----------------------------------------------------------*/
/* USER CODE BEGIN ED */

/**
 * @brief  SRAM address range used to validate the application's initial MSP.
 *
 * Before jumping to the application the bootloader reads the first word of
 * the application vector table (the initial MSP value) and checks that it
 * falls inside this range. An MSP outside this range indicates that the
 * target address does not contain a valid Cortex-M4 vector table.
 *
 * STM32F411CEU6: 128 KB SRAM → 0x20000000 – 0x20020000.
 */
#define SRAM_START  (0x20000000U)
#define SRAM_END    (0x20020000U)

/**
 * @brief  Packet framing bytes.
 *
 * Every command packet sent by the host begins with PKT_SOF and ends with
 * PKT_EOF. These values MUST match PKT_SOF / PKT_EOF in ``protocol.py``.
 */
#define PKT_SOF     (0xA5U)    /**< Start-of-Frame marker */
#define PKT_EOF     (0x55U)    /**< End-of-Frame marker   */

/* USER CODE END ED */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/**
 * @brief  Command codes sent by the host.
 *
 * The 1-byte command field of every packet must be one of these values.
 * They MUST stay in sync with CMD_* constants in ``protocol.py``.
 */
typedef enum host_command {
    CMD_ERASE = 0x01,   /**< Erase a Flash sector */
    CMD_WRITE = 0x02,   /**< Write 56 bytes of data to Flash */
    CMD_JUMP  = 0x03,   /**< Jump to the application at the specified address */
} HostCmd_t;

/**
 * @brief  States of the packet parser state machine.
 *
 * The parser is driven byte-by-byte from @c HAL_PCD_DataOutStageCallback.
 *
 * State transitions:
 * @code
 *   WAIT_SOF    ──(0xA5)──► GET_CMD
 *   GET_CMD     ──(cmd)───► GET_LEN
 *   GET_LEN     ──(len)───► GET_PAYLOAD   (if len > 0)
 *               ──(0)─────► WAIT_EOF      (if len == 0)
 *   GET_PAYLOAD ──(bytes)─► WAIT_EOF      (after payload_len bytes received)
 *   WAIT_EOF    ──(0x55)──► PROCESS
 *               ──(other)─► WAIT_SOF      (frame error: discard and resync)
 *   PROCESS     ──────────► (handled in main loop, then reset to WAIT_SOF)
 * @endcode
 */
typedef enum usb_rx_state {
    STATE_WAIT_SOF,     /**< Waiting for the 0xA5 Start-of-Frame byte */
    STATE_GET_CMD,      /**< Next byte is the command code */
    STATE_GET_LEN,      /**< Next byte is the payload length */
    STATE_GET_PAYLOAD,  /**< Collecting payload bytes */
    STATE_WAIT_EOF,     /**< Waiting for the 0x55 End-of-Frame byte */
    STATE_PROCESS,      /**< Packet is complete; waiting for main loop to execute it */
} USB_RxState_t;

/**
 * @brief  Context for the packet parser state machine.
 *
 * @note   @c state is declared @c volatile because it is written from the
 *         USB interrupt context (@c DataOutStageCallback) and read from the
 *         main loop.
 */
typedef struct data_context {
    volatile USB_RxState_t  state;          /**< Current parser state */
    HostCmd_t               command;        /**< Command code from the last received packet */
    uint8_t                 payload_len;    /**< Expected payload length in bytes */
    uint16_t                rx_index;       /**< Number of payload bytes received so far */
    uint8_t                 payload[256];   /**< Payload buffer */
} DataContext_t;

/**
 * @brief  Three-state machine that coordinates the application jump sequence.
 *
 * Jumping to the application must happen in the main loop, not inside the
 * USB interrupt, so that the USB ACK reaches the host before the peripheral
 * is shut down.
 *
 * Transition sequence:
 * @code
 *   IDLE ──(CMD_JUMP received)──────────────────────────► ARMED
 *   ARMED ──(DataInStageCallback: ACK sent on EP1 IN)──► TRIGGER
 *   TRIGGER ──(main loop detects state)─────────────────► bl_JumpToApp()
 * @endcode
 *
 *   BL_JUMP_IDLE    = 0: No pending jump.
 *   BL_JUMP_ARMED   = 1: CMD_JUMP received; ACK is being transmitted.
 *   BL_JUMP_TRIGGER = 2: ACK transmitted; main loop should perform the jump.
 */
typedef enum bl_jump_state {
    BL_JUMP_IDLE    = 0,
    BL_JUMP_ARMED   = 1,
    BL_JUMP_TRIGGER = 2,
} BL_JumpState_t;

/* USER CODE END ET */

/* Exported function prototypes ----------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */
/* USER CODE END EFP */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
