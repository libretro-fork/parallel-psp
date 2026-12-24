/* What a PSP program needs to be loaded and to call the system: its module
 * info, and the imports, each a stub that the loader fills in.
 *
 * clang passes the fifth and later arguments on the stack, and the PSP takes
 * them in $t0 to $t3, so each function goes through a few loads first. */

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
	lw $8, 16($sp)
	lw $9, 20($sp)
	lw $10, 24($sp)
	j stub_\name
	lw $11, 28($sp)
	.endm

	library io, IoFileMgrForUser, 1
	import sceIoWrite, 0x42EC03AC
	library display, sceDisplay, 1
	import sceDisplayWaitVblankStart, 0x984C27E7
	library net, sceNet, 2
	import sceNetInit, 0x39AF39A6
	import sceNetTerm, 0x281928A9
	library wlan, sceWlanDrv, 2
	import sceWlanGetEtherAddr, 0x0C622081
	import sceWlanGetSwitchState, 0xD7763699
	library adhoc, sceNetAdhoc, 14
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
	library ctl, sceNetAdhocctl, 9
	import sceNetAdhocctlInit, 0xE26F226E
	import sceNetAdhocctlTerm, 0x9D689E13
	import sceNetAdhocctlCreate, 0xEC0635C1
	import sceNetAdhocctlConnect, 0x0AD043ED
	import sceNetAdhocctlDisconnect, 0x34401D65
	import sceNetAdhocctlScan, 0x08FFF7A0
	import sceNetAdhocctlGetScanInfo, 0x81AEE1BE
	import sceNetAdhocctlGetState, 0x75ECD386
	import sceNetAdhocctlGetPeerList, 0xE162CB14

	.section .lib.stub, "a", @progbits
stubs_end:
