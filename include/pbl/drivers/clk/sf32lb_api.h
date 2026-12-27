/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */
/* Modified for alo os by Raj Sharma, 2026. */

#pragma once

/**
 * @defgroup drivers_clk_sf32lb_api SF32LB RCC calls
 * @ingroup drivers_clk_sf32lb
 * @brief What users of the SF32LB clocks call beyond the class.
 * @{
 */

/**
 * @brief Keep clk_hpsys, its bus dividers and the DLLs running in deep WFI, for blocks clocked
 * from them.
 *
 * Deep WFI otherwise moves clk_hpsys to HRC48, divides the bus clocks down and stops the DLL
 * outputs. Counted: balance each call with pbl_clk_sf32lb_deepwfi_release().
 *
 * @return 0, or -ENOTSUP where deep WFI cannot keep the DLLs running.
 */
int pbl_clk_sf32lb_deepwfi_hold(void);

/** @brief Release a hold taken with pbl_clk_sf32lb_deepwfi_hold(). */
void pbl_clk_sf32lb_deepwfi_release(void);

/**
 * @brief Keep an audio block and its DMA running in deep WFI, on SF32LB52.
 *
 * Its deep WFI divides clk_hpsys down to 4 MHz and gates what the CPU does not use, which starves
 * them. This has it stay at 48 MHz, with the clocks forced on. Counted: balance each call with
 * pbl_clk_sf32lb_deepwfi_audio_release().
 *
 * @return 0, or -ENOTSUP on other series.
 */
int pbl_clk_sf32lb_deepwfi_audio_hold(void);

/** @brief Release a hold taken with pbl_clk_sf32lb_deepwfi_audio_hold(). */
void pbl_clk_sf32lb_deepwfi_audio_release(void);

/** @} */
