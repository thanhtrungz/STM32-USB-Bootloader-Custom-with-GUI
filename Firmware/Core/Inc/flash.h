/*
 * @file  flash.h
 * @brief Flash erase and program driver for STM32F411.
 *
 * Provides three operations:
 *   flash_Erase()      — Erase a single Flash sector.
 *   flash_Program()    — Write a byte array to Flash starting at a given address.
 *   flash_GetStatus()  — Read FLASH_SR and return the first error flag found.
 *
 * All operations unlock Flash before use and re-lock it on completion or
 * on any error, protecting the Flash from accidental writes.
 */

#ifndef INC_FLASH_H_
#define INC_FLASH_H_

/* Includes ------------------------------------------------------------------*/
#include <stdint.h>
#include "main.h"

/* Exported types ------------------------------------------------------------*/

/**
 * @brief  Return codes for all Flash driver functions.
 *
 * Values must stay in sync with the STATUS_* constants defined in
 * ``protocol.py`` on the host side.
 */
typedef enum flash_error {
    flash_OK                    = 0x00,  /**< Operation completed successfully */

    /* Write errors */
    flash_Write_Address_Invalid = 0x01,  /**< Address is out of range or not 4-byte aligned */
    flash_Write_Data_Mismatch   = 0x02,  /**< Read-back verification failed after write */

    /* Erase errors */
    flash_Erase_Failed          = 0x03,  /**< Sector was not fully erased (0xFF check failed) */

    /* FLASH_SR hardware error flags */
    flash_Error_Write_Protection = 0x04, /**< WRPERR — attempted write to a protected sector */
    flash_Error_Alignment        = 0x05, /**< PGAERR — address not aligned to the parallelism size */
    flash_Error_Parallelism      = 0x06, /**< PGPERR — voltage range mismatch for chosen PSIZE */
    flash_Error_Sequence         = 0x07, /**< PGSERR — write sequence error (PG not set before write) */
} FLASH_Error_t;

/* Exported function prototypes ----------------------------------------------*/

/**
 * @brief  Erase a single Flash sector.
 *
 * @param  sector_to_erase  Sector index (FLASH_SECTOR_0 … FLASH_SECTOR_7).
 * @retval flash_OK on success, or a FLASH_Error_t code on failure.
 */
FLASH_Error_t flash_Erase(uint8_t sector_to_erase);

/**
 * @brief  Write a byte array to Flash starting at @p start_addr.
 *
 * Data is written as 32-bit words (x32 parallelism, PSIZE = 0b10).
 * Each word is verified immediately after writing by reading it back.
 *
 * @param  start_addr  Target Flash address (must be 4-byte aligned).
 * @param  data        Pointer to the source data buffer.
 * @param  length      Number of bytes to write (must be a multiple of 4).
 * @retval flash_OK on success, or a FLASH_Error_t code on failure.
 */
FLASH_Error_t flash_Program(uint32_t start_addr, uint8_t *data, uint32_t length);

/**
 * @brief  Read FLASH_SR and return the first error code found.
 *
 * Error flags are checked in order of severity. Returns flash_OK if
 * no error flags are set.
 *
 * @retval FLASH_Error_t corresponding to the highest-priority set flag.
 */
FLASH_Error_t flash_GetStatus(void);

#endif /* INC_FLASH_H_ */
