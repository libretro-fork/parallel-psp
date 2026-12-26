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
#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Data/Text/Translate.h"
#include "Common/LogC.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/InfraDNS.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceNetApctl.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/HLE/SystemParam.h"
#include "Core/MemMapC.h"

/* What the game wants */
enum
{
	NETCONF_CONNECT_APNET      = 0,
	NETCONF_STATUS_APNET       = 1,
	NETCONF_CONNECT_ADHOC      = 2,
	NETCONF_CONNECT_APNET_LAST = 3,
	NETCONF_CREATE_ADHOC       = 4,
	NETCONF_JOIN_ADHOC         = 5
};

/* Needs testing. */
#define INIT_DELAY_US      200000
#define SHUTDOWN_DELAY_US  200000
#define CONNECT_TIMEOUT_US 15000000  /* To match the timeout on Adhoc Server side (SERVER_USER_TIMEOUT) */

typedef struct
{
	char group_name[8];
	s32 timeout;
} netconf_data_t;

typedef struct
{
	pspUtilityDialogCommon common;
	s32 action;             /* NETCONF_* */
	u32 data;               /* netconf_data_t */
	s32 hotspot;            /* Flag to allow hotspot connections */
	s32 hotspot_connected;  /* Flag to check if a hotspot connection is active */
	s32 wifi_spot;          /* Flag to allow WIFI connections */
} netconf_request_t;

static netconf_request_t request;
static u32 request_ptr;
static int conn_result = -1;
static u64 start_time;
/* The groups there are: a block of user memory with their size, and SceNetAdhocctlScanInfoEmu for each */
static u32 scan_infos;
static int scan_step;
static bool show_no_wlan;
static bool dns_ready;

static pspUtilityDialogCommon *netconf_common(void)
{
	return &request.common;
}

static void netconf_reset(void)
{
	memset(&request, 0, sizeof(request));
	request_ptr  = 0;
	conn_result  = -1;
	start_time   = 0;
	scan_infos   = 0;
	scan_step    = 0;
	show_no_wlan = false;
	dns_ready    = false;
}

static int netconf_init(u32 address)
{
	static const u32 sizes[] = { 0x38, 0x40, 0x44 };
	psp_dialog_t *dialog     = &netconf_dialog;
	int error;

	/* Already running */
	if (dialog->status != SCE_UTILITY_STATUS_NONE)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	error = dialog_check_request(address, sizes, ARRAY_SIZE(sizes));
	if (error < 0)
		return error;
	if (!dialog_read_request(address, &request, sizeof(request)))
		return SCE_KERNEL_ERROR_BAD_ARGUMENT;  /* untested, it's misaligned */
	request_ptr = address;

	NOTICE_LOG(LOG_sceUtility, "Netconf dialog init");
	dns_ready = false;
	/* We'll need it later. */
	infra_dns_start();
	/* Connected, unless it's cancelled. */
	request.common.result = 0;

	dialog_start_init(dialog, INIT_DELAY_US);

	/* Eat any keys pressed before the dialog inited. */
	dialog_init_common(dialog);
	dialog_update_buttons(dialog);

	conn_result  = -1;
	scan_infos   = 0;
	scan_step    = 0;
	start_time   = coretiming_us();
	show_no_wlan = !config_wlan_enabled();

	dialog_start_fade(dialog, true);
	return 0;
}

static void finish(void)
{
	dialog_start_fade(&netconf_dialog, false);
	dialog_change_status(&netconf_dialog, SCE_UTILITY_STATUS_FINISHED, SHUTDOWN_DELAY_US);
}

static void draw_background(void)
{
	psp_dialog_t *dialog = &netconf_dialog;

	PPGeDrawRect(0, 0, 480, 272, dialog_color(dialog, 0xC0C8B2AC));
	dialog_draw_banner(dialog, translate_dialog("Network Connection", NULL));
	/* TODO: Draw animated circle as processing indicator */
	PPGeDrawImage(456, 248, 20.0f, 20.0f, 1, 10, 1, 10, 10, 10, dialog_color(dialog, 0xFFFFFFFF));
}

static void draw_no_wlan(void)
{
	psp_dialog_t *dialog = &netconf_dialog;
	const int cancel     = dialog_cancel_button();
	ppge_style_t style;

	PPGeDrawRect(0, 0, 480, 272, dialog_color(dialog, 0x63636363));
	dialog_draw_banner(dialog, translate_dialog("Network Connection", NULL));
	dialog_text_style(dialog, &style, PPGE_ALIGN_CENTER, 0.5f);
	PPGeDrawTextWrapped(translate_error_named("WirelessSwitchOffError", "A connection error has occurred.\nThe Wireless switch on the PSP system is off (network is disabled)."), 241, 132, 254.0f, 0, &style);
	dialog_text_style(dialog, &style, PPGE_ALIGN_LEFT, 0.5f);
	PPGeDrawAtlasImage(cancel == CTRL_CIRCLE ? "I_CIRCLE" : "I_CROSS", 255, 240, 20, 20, &style);
	PPGeDrawText(translate_dialog("Cancel", NULL), 285, 243, &style);

	if (dialog_pressed(dialog, cancel))
	{
		finish();
		/* TODO: When the dialog is aborted, does it really set the result to this?
		 * It seems to make Phantasy Star Portable 2 happy, so it should be okay for now. */
		request.common.result = SCE_UTILITY_DIALOG_RESULT_ABORT;
	}
}

static void update_infrastructure(void)
{
	psp_dialog_t *dialog = &netconf_dialog;
	const u32 state      = netApctlState;
	dialog_message_t message;

	draw_background();

	memset(&message, 0, sizeof(message));
	if (state == PSP_NET_APCTL_STATE_GOT_IP || state == PSP_NET_APCTL_STATE_GETTING_IP)
		message.text = translate_dialog("ObtainingIP", "Obtaining IP address.\nPlease wait...");
	else
	{
		/* Skipping the Select Connection screen since we only have 1 fake profile */
		message.text = translate_dialog("ConnectingAP", "Connecting to the access point.\nPlease wait...");
	}
	message.name1  = translate_dialog("ConnectionName", "Connection Name");
	message.value1 = netApctlInfo.name;
	message.name2  = translate_dialog("SSID", NULL);
	message.value2 = netApctlInfo.ssid;
	dialog_draw_message(dialog, &message);
	dialog_draw_buttons(dialog, DS_BUTTON_CANCEL, translate_dialog("Cancel", NULL));

	/* The dialog stays visible until the network reaches the state PSP_NET_APCTL_STATE_GOT_IP,
	 * *AND* we know the DNS server. */
	if (state == PSP_NET_APCTL_STATE_GOT_IP && dns_ready)
	{
		if (dialog->pending_status != SCE_UTILITY_STATUS_FINISHED)
			finish();
	}
	else if (state == PSP_NET_APCTL_STATE_DISCONNECTED && conn_result < 0)
	{
		/* Simulate a connection using the first network configuration entry. */
		hle_push_call("sceNetApctl", "sceNetApctlConnect");
		conn_result = sceNetApctlConnect(1);
	}

	/* There's a Cancel button, so let it work if the connection doesn't come. */
	if (dialog->pending_status != SCE_UTILITY_STATUS_FINISHED && dialog_pressed(dialog, dialog->cancel_button))
	{
		finish();
		request.common.result = SCE_UTILITY_DIALOG_RESULT_ABORT;
		/* Or the connect started above would carry on, and the game find itself connected. */
		if (conn_result >= 0)
		{
			hle_push_call("sceNetApctl", "sceNetApctlDisconnect");
			sceNetApctlDisconnect();
			conn_result = -1;
		}
	}
}

static void free_scan_infos(void)
{
	if (IsValidAddress(scan_infos))
		block_free(&userMemory, scan_infos);
	scan_infos = 0;
}

/* For groups of so many bytes. False without memory for it. */
static bool allocate_scan_infos(u32 size)
{
	u32 block_size = size + 4;

	free_scan_infos();
	scan_infos = block_alloc(&userMemory, &block_size, false, "NetconfScanInfo");
	if (scan_infos == (u32)-1)
	{
		scan_infos = 0;
		return false;
	}
	WriteOrException_U32(size, scan_infos);
	return true;
}

/* False on an error, or if there is no such group (yet), or no memory for them: size is that of all of them then. */
static bool get_scan_infos(u32 address, u32 *size)
{
	hle_push_call("sceNetAdhocctl", "sceNetAdhocctlGetScanInfo");
	if (sceNetAdhocctlGetScanInfo(scan_infos, address) < 0)
		return false;
	*size = ReadOrException_U32(scan_infos);
	return true;
}

/* Looks for the group, and leaves it as the first one there. */
static void find_group(const netconf_data_t *data)
{
	const u32 room = ReadOrException_U32(scan_infos);
	const SceNetAdhocctlScanInfoEmu *infos;
	u32 size;
	int i;

	if (!get_scan_infos(0, &size))
		return;
	/* If there is none it is to scan again later. */
	scan_step = 0;
	if (size == 0 || (size > room && !allocate_scan_infos(size)))
		return;
	scan_step = 1;
	if (!get_scan_infos(scan_infos + 4, &size))
		return;

	/* Assuming they are contiguous, where next is the address of the one after it. */
	scan_step = 0;
	infos     = (const SceNetAdhocctlScanInfoEmu *)GetPointerRangeOrException(scan_infos + 4, size);
	for (i = (int)(size / sizeof(*infos)) - 1; infos && i >= 0; i--)
	{
		if (memcmp(infos[i].group_name.data, data->group_name, ADHOCCTL_GROUPNAME_LEN) == 0)
		{
			if (i > 0)
				MemcpyToGuest(scan_infos + 4, &infos[i], sizeof(*infos));
			scan_step = 2;
			return;
		}
	}
}

static void join_group(const netconf_data_t *data)
{
	/* FIXME: Should we Scan for a matching group first before Joining a Group (like adhoc games normally do)? Or Is it really allowed to join non-existing group? */
	switch (scan_step)
	{
		case 0:
			hle_push_call("sceNetAdhocctl", "sceNetAdhocctlScan");
			if (sceNetAdhocctlScan() >= 0 && allocate_scan_infos(sizeof(SceNetAdhocctlScanInfoEmu)))
				scan_step = 1;
			break;
		case 1:
			find_group(data);
			break;
		case 2:
			if (conn_result < 0)
			{
				hle_push_call("sceNetAdhocctl", "sceNetAdhocctlJoin");
				conn_result = sceNetAdhocctlJoin(scan_infos + 4);
				if (conn_result >= 0)
					free_scan_infos();
			}
			break;
		default:
			break;
	}
}

static void connect_adhoc(const netconf_data_t *data)
{
	if (request.action == NETCONF_JOIN_ADHOC)
		join_group(data);
	else if (conn_result < 0 && request.action == NETCONF_CREATE_ADHOC)
	{
		hle_push_call("sceNetAdhocctl", "sceNetAdhocctlCreate");
		conn_result = sceNetAdhocctlCreate(data->group_name);
	}
	else if (conn_result < 0)
	{
		hle_push_call("sceNetAdhocctl", "sceNetAdhocctlConnect");
		conn_result = sceNetAdhocctlConnect(data->group_name);
	}
}

static void update_adhoc(u64 now)
{
	psp_dialog_t *dialog = &netconf_dialog;
	const int state      = NetAdhocctl_GetState();
	const bool timed_out = state == ADHOCCTL_STATE_DISCONNECTED && now - start_time > CONNECT_TIMEOUT_US;

	draw_background();

	if (timed_out)
	{
		char text[256];

		/* FIXME: Do we need to show error message? */
		snprintf(text, sizeof(text), "%.200s\n(%08X)", translate_dialog("InternalError", "An internal error has occurred."), conn_result);
		dialog_draw_text(dialog, text);
		dialog_draw_buttons(dialog, DS_BUTTON_CANCEL, translate_dialog("Back", NULL));
	}
	else
	{
		const netconf_data_t *data = GUEST_PTR(netconf_data_t, request.data);
		dialog_message_t message;
		char channel[16];
		char line[128];

		if (config_adhoc_channel() == PSP_SYSTEMPARAM_ADHOC_CHANNEL_AUTOMATIC)
			snprintf(channel, sizeof(channel), "Automatic");
		else
			snprintf(channel, sizeof(channel), "%d", config_adhoc_channel());
		snprintf(line, sizeof(line), "%.60s %.60s", translate_dialog("Channel:", NULL), translate_dialog(channel, NULL));
		memset(&message, 0, sizeof(message));
		message.text  = translate_dialog("ConnectingPleaseWait", "Connecting.\nPlease wait...");
		message.name1 = line;
		dialog_draw_message(dialog, &message);

		/* Only Join mode is showing Cancel button on KHBBS and the button will fade out before the dialog is fading out, probably because it's already connected thus can't be canceled anymore */
		if (request.action == NETCONF_JOIN_ADHOC)
			dialog_draw_buttons(dialog, DS_BUTTON_CANCEL, translate_dialog("Cancel", NULL));

		/* KHBBS will first enter the arena using NETCONF_CONNECT_ADHOC (auto-create group when not exist yet?), but when the event started the event's creator use NETCONF_CREATE_ADHOC while the joining players use NETCONF_JOIN_ADHOC */
		if (data && state == ADHOCCTL_STATE_DISCONNECTED)
			connect_adhoc(data);
	}

	/* The dialog stays visible until the network reaches the state ADHOCCTL_STATE_CONNECTED. */
	if (state == ADHOCCTL_STATE_CONNECTED)
	{
		/* Or this would push the end further away with every update. */
		if (dialog->pending_status != SCE_UTILITY_STATUS_FINISHED)
			finish();
		free_scan_infos();
	}

	if ((request.action == NETCONF_JOIN_ADHOC || timed_out) && dialog_pressed(dialog, dialog->cancel_button))
	{
		finish();
		request.common.result = SCE_UTILITY_DIALOG_RESULT_ABORT;
		free_scan_infos();
	}
}

static int netconf_update(int speed)
{
	psp_dialog_t *dialog = &netconf_dialog;
	const u64 now        = coretiming_us();

	if (dialog->status != SCE_UTILITY_STATUS_RUNNING)
		return SCE_ERROR_UTILITY_INVALID_STATUS;

	dialog_update_buttons(dialog);
	dialog_update_common(dialog);
	if (!dns_ready)
		dns_ready = infra_dns_ready();

	switch (request.action)
	{
		case NETCONF_CONNECT_APNET:
		case NETCONF_STATUS_APNET:  /* It seems JPCSP doesn't check for this one */
		case NETCONF_CONNECT_APNET_LAST:
			dialog_update_fade(dialog, speed);
			dialog_start_draw(dialog);
			if (show_no_wlan)
				draw_no_wlan();
			else
				update_infrastructure();
			PPGeEnd();
			break;
		case NETCONF_CONNECT_ADHOC:
		case NETCONF_CREATE_ADHOC:
		case NETCONF_JOIN_ADHOC:
			dialog_update_fade(dialog, speed);
			dialog_start_draw(dialog);
			update_adhoc(now);
			PPGeEnd();
			break;
		default:
			if (dialog->pending_status != SCE_UTILITY_STATUS_FINISHED)
			{
				/* Nothing would ever finish it. */
				ERROR_LOG(LOG_sceUtility, "Netconf: unknown action %d", request.action);
				dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, 0);
				request.common.result = SCE_UTILITY_DIALOG_RESULT_ABORT;
			}
			break;
	}

	if (dialog_is_finished(dialog) && IsValidAddress(request_ptr))
		MemcpyToGuest(request_ptr, &request, MIN(request.common.size, (u32)sizeof(request)));
	return 0;
}

static int netconf_shutdown(bool force)
{
	return dialog_finish(&netconf_dialog, force, SHUTDOWN_DELAY_US);
}

static void netconf_do_state(PointerWrap *p)
{
	int ver;

	dialog_do_state(p, &netconf_dialog);
	ver = state_section(p, "PSPNetconfigDialog", 0, 3);
	if (!ver)
		return;
	STATE_DO(p, request);
	if (ver >= 2)
	{
		STATE_DO(p, scan_infos);
		STATE_DO(p, scan_step);
		STATE_DO(p, conn_result);
	}
	else
	{
		scan_infos  = 0;
		scan_step   = 0;
		conn_result = -1;
	}
	if (ver >= 3)
	{
		STATE_DO(p, request_ptr);
		STATE_DO(p, show_no_wlan);
	}
	else if (state_loading(p))
	{
		/* request_ptr is kept: most likely the same address in the same game. */
		show_no_wlan = !config_wlan_enabled();
	}

	if (state_loading(p))
	{
		/* The connect timeout starts over. The DNS server isn't in the state, so get
		 * it again (it's cached). */
		start_time = coretiming_us();
		dns_ready  = false;
		if (netconf_dialog.status != SCE_UTILITY_STATUS_NONE)
			infra_dns_start();
	}
	state_section_end(p, "PSPNetconfigDialog");
}

static const psp_dialog_ops_t ops =
{
	UTILITY_DIALOG_NET,
	false,
	netconf_reset,
	netconf_init,
	netconf_update,
	netconf_shutdown,
	netconf_do_state,
	netconf_common,
	NULL
};

psp_dialog_t netconf_dialog = { &ops };
