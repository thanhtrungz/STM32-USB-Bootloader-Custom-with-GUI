/*
 * @file  flash.c
 * @brief Flash erase and program driver for the STM32F411 internal Flash.
 *
 * All operations follow the same safety contract:
 *   1. Unlock Flash before the operation.
 *   2. Wait for BSY = 0 (Flash not busy).
 *   3. Clear all error flags in FLASH_SR.
 *   4. Perform the operation.
 *   5. Wait for BSY = 0 again.
 *   6. Clear the control bit (SER / PG) to prevent accidental re-trigger.
 *   7. Check FLASH_SR for error flags.
 *   8. Lock Flash.
 *
 * If any step fails the function locks Flash immediately and returns the
 * appropriate FLASH_Error_t code.
 */

#include "flash.h"


/* ── flash_Erase ─────────────────────────────────────────────────────────────
 *
 * Erase a single Flash sector. After a successful erase every byte in the
 * sector reads back as 0xFF.
 *
 * Execution flow:
 *   0. Unlock Flash.
 *   1. Wait for BSY = 0.
 *   2. Clear all previous error flags in FLASH_SR.
 *   3. Configure FLASH_CR: set SER (Sector Erase) + SNB (sector number).
 *   4. Trigger the erase by setting STRT in FLASH_CR.
 *   5. Wait for BSY = 0 (erase can take up to ~2 s for large sectors).
 *   6. Clear SER in FLASH_CR.
 *   7. Check FLASH_SR for error flags.
 *   8. Verify: read the first 64 bytes of the sector — all must be 0xFFFFFFFF.
 *   9. Lock Flash.
 * ─────────────────────────────────────────────────────────────────────────────*/
FLASH_Error_t flash_Erase(uint8_t sector_to_erase)
{
    uint32_t temp_cr;

    /* 0. Unlock Flash */
    HAL_FLASH_Unlock();

    /* 1. Wait until Flash is not busy */
    while (__HAL_FLASH_GET_FLAG(FLASH_FLAG_BSY));

    /* 2. Clear all previous error flags */
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP    | FLASH_FLAG_OPERR  | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);

    /* 3. Configure FLASH_CR: enable SER (Sector Erase) and select the sector (SNB) */
    temp_cr  = FLASH->CR;
    temp_cr  = (temp_cr & ~0x7A) | ((sector_to_erase << FLASH_CR_SNB_Pos) | FLASH_CR_SER);
    FLASH->CR = temp_cr;

    /* 4. Start the erase by setting STRT */
    FLASH->CR |= FLASH_CR_STRT;

    /* 5. Wait for the erase to complete */
    while (__HAL_FLASH_GET_FLAG(FLASH_FLAG_BSY));

    /* 6. Clear SER to prevent accidental re-erase */
    FLASH->CR &= ~FLASH_CR_SER_Msk;

    /* 7. Check for hardware error flags */
    FLASH_Error_t status = flash_GetStatus();
    if (status != flash_OK) {
        HAL_FLASH_Lock();
        return status;
    }

    /* 8. Verify the erase: scan the first 64 bytes of the sector.
     *    Every 32-bit word must read back as 0xFFFFFFFF. */
    uint32_t start_addr = 0;

    switch (sector_to_erase) {
        case FLASH_SECTOR_0: start_addr = 0x08000000; break;  /* 16 KB */
        case FLASH_SECTOR_1: start_addr = 0x08004000; break;  /* 16 KB */
        case FLASH_SECTOR_2: start_addr = 0x08008000; break;  /* 16 KB */
        case FLASH_SECTOR_3: start_addr = 0x0800C000; break;  /* 16 KB */
        case FLASH_SECTOR_4: start_addr = 0x08010000; break;  /* 64 KB */
        case FLASH_SECTOR_5: start_addr = 0x08020000; break;  /* 128 KB */
        case FLASH_SECTOR_6: start_addr = 0x08040000; break;  /* 128 KB */
        case FLASH_SECTOR_7: start_addr = 0x08060000; break;  /* 128 KB */
        default:
            HAL_FLASH_Lock();
            return flash_Write_Address_Invalid;
    }

    for (uint32_t offset = 0; offset < 64; offset += 4) {
        if (*(volatile uint32_t *)(start_addr + offset) != 0xFFFFFFFF) {
            HAL_FLASH_Lock();
            return flash_Erase_Failed;
        }
    }

    /* 9. Lock Flash */
    HAL_FLASH_Lock();

    return flash_OK;
}


/* ── flash_Program ───────────────────────────────────────────────────────────
 *
 * Write @p length bytes from @p data to Flash starting at @p start_addr.
 *
 * Data is written in 32-bit words (x32 parallelism, PSIZE = 0b10 = FLASH_CR_PSIZE_1).
 * Each word is verified immediately after writing by reading it back and
 * comparing it to the expected value.
 *
 * Execution flow:
 *   0. Validate address alignment (must be 4-byte aligned for x32 writes).
 *   1. Unlock Flash.
 *   2. Wait for BSY = 0.
 *   3. Clear all previous error flags.
 *   4. Configure FLASH_CR: set PG (Program) + PSIZE_1 (x32).
 *   5. Write each 32-bit word; wait for BSY after each write; verify.
 *   6. Clear PG in FLASH_CR.
 *   7. Check FLASH_SR for error flags.
 *   8. Lock Flash.
 * ─────────────────────────────────────────────────────────────────────────────*/
FLASH_Error_t flash_Program(uint32_t start_addr, uint8_t *data, uint32_t length)
{
    uint32_t temp_cr;

    /* 0. Address must be 4-byte aligned (required for x32 parallelism) */
    if (start_addr % 4 != 0) {
        return flash_Write_Address_Invalid;
    }

    /* 1. Unlock Flash */
    HAL_FLASH_Unlock();

    /* 2. Wait until Flash is not busy */
    while (__HAL_FLASH_GET_FLAG(FLASH_FLAG_BSY));

    /* 3. Clear all previous error flags */
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP    | FLASH_FLAG_OPERR  | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);

    /* 4. Configure FLASH_CR: PG (Program enable) + PSIZE_1 (32-bit word writes) */
    temp_cr  = FLASH->CR;
    temp_cr  = (temp_cr & ~0x301) | (FLASH_CR_PSIZE_1 | FLASH_CR_PG);
    FLASH->CR = temp_cr;

    /* 5. Write data word by word, verify each word immediately */
    for (uint32_t i = 0; i + 3 < length; i += 4) {
        uint32_t word = (uint32_t)data[i]
                      | ((uint32_t)data[i + 1] << 8)
                      | ((uint32_t)data[i + 2] << 16)
                      | ((uint32_t)data[i + 3] << 24);

        *(volatile uint32_t *)(start_addr + i) = word;

        /* Wait for the write to complete */
        while (__HAL_FLASH_GET_FLAG(FLASH_FLAG_BSY));

        /* Read-back verification */
        if (*(volatile uint32_t *)(start_addr + i) != word) {
            HAL_FLASH_Lock();
            return flash_Write_Data_Mismatch;
        }
    }

    /* 6. Clear PG to prevent accidental writes */
    FLASH->CR &= ~FLASH_CR_PG_Msk;

    /* 7. Check for hardware error flags */
    FLASH_Error_t status = flash_GetStatus();
    if (status != flash_OK) {
        HAL_FLASH_Lock();
        return status;
    }

    /* 8. Lock Flash */
    HAL_FLASH_Lock();

    return flash_OK;
}


/* ── flash_GetStatus ─────────────────────────────────────────────────────────
 *
 * Read FLASH_SR and return the error code for the first set flag.
 * Flags are tested in order of severity (Write Protection first).
 * Returns flash_OK if no error flags are set.
 * ─────────────────────────────────────────────────────────────────────────────*/
FLASH_Error_t flash_GetStatus(void)
{
    uint32_t sr = FLASH->SR;

    if (sr & FLASH_SR_WRPERR)  return flash_Error_Write_Protection;
    if (sr & FLASH_SR_PGAERR)  return flash_Error_Alignment;
    if (sr & FLASH_SR_PGPERR)  return flash_Error_Parallelism;
    if (sr & FLASH_SR_PGSERR)  return flash_Error_Sequence;
    if (sr & FLASH_SR_OPERR)   return flash_Write_Data_Mismatch;

    return flash_OK;
}
