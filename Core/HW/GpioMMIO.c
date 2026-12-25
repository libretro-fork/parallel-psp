/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <string.h>

#include "Core/HW/GpioMMIO.h"

enum {
	/* The "interrupt triggered" status word (what syscon.prx's Syscon_cmd() polls, along with all
	 * interrupt-capable GPIO pins - only pin 4, the syscon "response ready" line, is ever actually
	 * driven here since that's the only one this MMIO model needs). */
	REG_INTR_STATUS = 0x020,
	REG_INTR_ACK    = 0x024
};

static u32 gpio_regs[0x100 / 4];

u32 gpio_mmio_read(u32 address)
{
	return gpio_regs[(address - GPIO_MMIO_BASE) / 4];
}

void gpio_mmio_write(u32 address, u32 value)
{
	const u32 offset = address - GPIO_MMIO_BASE;

	/* Acknowledging an interrupt clears the corresponding bit(s) in the triggered-status
	 * register, rather than storing the acknowledge value itself - matches uofw's usage
	 * (GpioAcquireIntr writes the same bit it's acknowledging) and JPCSP's
	 * acknowledgeInterrupt(). */
	if (offset == REG_INTR_ACK)
		gpio_regs[REG_INTR_STATUS / 4] &= ~value;
	else
		gpio_regs[offset / 4] = value;
}

/* Real PSP Syscon command bytes (from JPCSP's sceSyscon.java, which lists the full real set -
 * only the ones vsh_module's boot path is known to need are actually handled specially here). */
enum {
	CMD_NOP         = 0x00,
	CMD_READ_CLOCK  = 0x09,
	CMD_READ_ALARM  = 0x0A,
	CMD_WRITE_CLOCK = 0x20,
	CMD_WRITE_ALARM = 0x22
};

/* Packet layout (shared between TX and RX, matching uofw's Syscon_cmd() and JPCSP's
 * MMIOHandlerSyscon): byte 0 = command (TX) / status (RX), byte 1 = length in bytes
 * (including these first two), bytes 2.. = payload, byte [length] = checksum
 * (~sum(bytes[0..length-1]) & 0xFF). */
#define DATA_SIZE 16
static u8 data[DATA_SIZE];
static int data_index;
static int response_len;
static bool data_left;
/* Whatever was last written with CMD_WRITE_ALARM. */
static u32 alarm;

static void process_command(void)
{
	u8 sum = 0;
	int len, i;

	switch (data[0])
	{
	case CMD_READ_CLOCK:
		/* No real hardware clock modeled - always reports zero, matching JPCSP's fallback. */
		memset(&data[3], 0, 4);
		len = 7;
		break;
	case CMD_READ_ALARM:
		memcpy(&data[3], &alarm, 4);
		len = 7;
		break;
	case CMD_WRITE_ALARM:
		memcpy(&alarm, &data[2], 4);
		len = 3;
		break;
	default:
		/* CMD_WRITE_CLOCK isn't modeled - accept and ignore, same as JPCSP's writeClock(). */
		len = 3;
		break;
	}

	data[0] = 0x13;     /* the Baryon's status */
	data[1] = (u8)len;
	/* Sub-status byte: must not be 0x80 or 0x81 (uofw's Syscon_cmd() treats those as
	 * SYSCON_RES_80/81 and retries the whole command) - 0x82 is what JPCSP's own fallback
	 * path uses for exactly this reason. */
	data[2] = 0x82;
	for (i = 0; i < len; i++)
		sum += data[i];
	data[len] = (u8)~sum;

	data_index   = 0;
	response_len = len;
	data_left    = true;

	/* Signals "response ready" the way real hardware raising GPIO4 would - see
	 * uofw's Syscon_cmd(), which polls exactly this bit after triggering a command. */
	gpio_regs[REG_INTR_STATUS / 4] |= 0x10;
}

u32 syscon_mmio_read(u32 address)
{
	u32 value = 0;

	switch (address - SYSCON_MMIO_BASE)
	{
	case 0x008:
		if (data_index + 1 < DATA_SIZE)
			value = (data[data_index] << 8) | data[data_index + 1];
		data_index += 2;
		if (data_index > response_len)
		{
			data_index = 0;
			data_left  = false;
		}
		return value;
	case 0x00C:
		/* bit 0: no error. bit 2: more response data available. */
		return data_left ? 5 : 1;
	}
	return 0;
}

void syscon_mmio_write(u32 address, u32 value)
{
	switch (address - SYSCON_MMIO_BASE)
	{
	case 0x004:
		if (value & 4)
			data_index = 0;
		if (value & 2)
			process_command();
		break;
	case 0x008:
		if (data_index + 1 < DATA_SIZE)
		{
			data[data_index]     = (value >> 8) & 0xFF;
			data[data_index + 1] = value & 0xFF;
			data_index          += 2;
		}
		break;
	}
}
