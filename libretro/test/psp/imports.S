/* What a PSP program needs to be loaded and to call the system: its module
 * info, and the imports, each a stub that the loader fills in.
 *
 * clang passes the fifth and later arguments on the stack, and the PSP takes
 * them in $t0 to $t3 and then on the stack, so each function goes through a
 * few loads first, and a function that the system calls through one store. */

	.set noreorder
	.set noat

	.section .rodata.sceModuleInfo, "a", @progbits
	.align 4
	.short 0
	.short 0x0101
	.ascii "adhoctest\0"
	.space 18
	.word 0
	.word 0, 0
	.word stubs_start, stubs_end

	.section .lib.stub, "a", @progbits
	.align 2
stubs_start:

	.macro library id, name, count
	.section .rodata.names, "a", @progbits
name_\id:
	.asciz "\name"
	.align 2
	.section .lib.stub, "a", @progbits
	.word name_\id
	.short 0, 0x4001
	.byte 5, 0
	.short \count
	.word nids_\id, funcs_\id
	.section .rodata.sceNid, "a", @progbits
nids_\id:
	.section .sceStub.text, "ax", @progbits
	.align 2
funcs_\id:
	.endm

	.macro import name, nid
	.section .rodata.sceNid, "a", @progbits
	.word \nid
	.section .sceStub.text, "ax", @progbits
stub_\name:
	jr $ra
	nop
	.section .text.imports, "ax", @progbits
	.globl \name
\name:
	lw $12, 32($sp)
	sw $12, 0($sp)
	lw $8, 16($sp)
	lw $9, 20($sp)
	lw $10, 24($sp)
	j stub_\name
	lw $11, 28($sp)
	.endm

	library io, IoFileMgrForUser, 8
	import sceIoWrite, 0x42EC03AC
	import sceIoOpen, 0x109F50BC
	import sceIoClose, 0x810C4BC3
	import sceIoLseek32, 0x68963324
	import sceIoRead, 0x6A638D83
	import sceIoReadAsync, 0xA0B5A7C2
	import sceIoPollAsync, 0x3251EA56
	import sceIoWaitAsync, 0xE23EEC33
	library ge, sceGe_user, 2
	import sceGeListEnQueue, 0xAB49E76A
	import sceGeDrawSync, 0xB287BD61
	library util, sceUtility, 4
	import sceUtilityMsgDialogInitStart, 0x2AD8E239
	import sceUtilityMsgDialogShutdownStart, 0x67AF3428
	import sceUtilityMsgDialogUpdate, 0x95FC253B
	import sceUtilityMsgDialogGetStatus, 0x9A1C91D7
	library display, sceDisplay, 2
	import sceDisplaySetFrameBuf, 0x289D82FE
	import sceDisplayWaitVblankStart, 0x984C27E7
	library net, sceNet, 2
	import sceNetInit, 0x39AF39A6
	import sceNetTerm, 0x281928A9
	library wlan, sceWlanDrv, 2
	import sceWlanGetEtherAddr, 0x0C622081
	import sceWlanGetSwitchState, 0xD7763699
	library adhoc, sceNetAdhoc, 20
	import sceNetAdhocInit, 0xE1D621D7
	import sceNetAdhocTerm, 0xA62C6F57
	import sceNetAdhocPdpCreate, 0x6F92741B
	import sceNetAdhocPdpSend, 0xABED3790
	import sceNetAdhocPdpRecv, 0xDFE53E03
	import sceNetAdhocPdpDelete, 0x7F27BB5E
	import sceNetAdhocPtpOpen, 0x877F6D66
	import sceNetAdhocPtpListen, 0xE08BDAC1
	import sceNetAdhocPtpAccept, 0x9DF81198
	import sceNetAdhocPtpConnect, 0xFC6FC07B
	import sceNetAdhocPtpSend, 0x4DA4C788
	import sceNetAdhocPtpRecv, 0x8BEA2B3E
	import sceNetAdhocPtpFlush, 0x9AC2EEAC
	import sceNetAdhocPtpClose, 0x157E6225
	import sceNetAdhocGameModeCreateMaster, 0x7F75C338
	import sceNetAdhocGameModeCreateReplica, 0x3278AB0C
	import sceNetAdhocGameModeUpdateMaster, 0x98C204C8
	import sceNetAdhocGameModeUpdateReplica, 0xFA324B4E
	import sceNetAdhocGameModeDeleteMaster, 0xA0229362
	import sceNetAdhocGameModeDeleteReplica, 0x0B2228E9
	library ctl, sceNetAdhocctl, 13
	import sceNetAdhocctlInit, 0xE26F226E
	import sceNetAdhocctlTerm, 0x9D689E13
	import sceNetAdhocctlCreate, 0xEC0635C1
	import sceNetAdhocctlConnect, 0x0AD043ED
	import sceNetAdhocctlDisconnect, 0x34401D65
	import sceNetAdhocctlScan, 0x08FFF7A0
	import sceNetAdhocctlGetScanInfo, 0x81AEE1BE
	import sceNetAdhocctlGetState, 0x75ECD386
	import sceNetAdhocctlGetPeerList, 0xE162CB14
	import sceNetAdhocctlCreateEnterGameMode, 0xA5C055CE
	import sceNetAdhocctlJoinEnterGameMode, 0x1FF89745
	import sceNetAdhocctlExitGameMode, 0xCF8E084D
	import sceNetAdhocctlGetGameModeInfo, 0x5A014CE0
	library matching, sceNetAdhocMatching, 9
	import sceNetAdhocMatchingInit, 0x2A2A1E07
	import sceNetAdhocMatchingTerm, 0x7945ECDA
	import sceNetAdhocMatchingCreate, 0xCA5EDA6F
	import sceNetAdhocMatchingStart, 0x93EF3843
	import sceNetAdhocMatchingStop, 0x32B156B3
	import sceNetAdhocMatchingDelete, 0xF16EAF4F
	import sceNetAdhocMatchingSelectTarget, 0x5E3D4B79
	import sceNetAdhocMatchingSendData, 0xF79472D7
	import sceNetAdhocMatchingGetMembers, 0xC58BCD9E

	/* matching_event(id, event, mac, len, data) */
	.section .text.matching_called, "ax", @progbits
	.globl matching_called
matching_called:
	addiu $sp, $sp, -24
	sw $ra, 20($sp)
	.weak matching_event
	jal matching_event
	sw $8, 16($sp)
	lw $ra, 20($sp)
	jr $ra
	addiu $sp, $sp, 24

	.section .lib.stub, "a", @progbits
stubs_end:
