/* One segment where the PSP loads a user program */
ENTRY(start)
PHDRS { all PT_LOAD FLAGS(7); }
SECTIONS
{
	. = 0x08804000;
	.text : { *(.text .text.*) } :all
	.sceStub.text : { *(.sceStub.text) } :all
	.rodata.sceModuleInfo : { *(.rodata.sceModuleInfo) } :all
	.rodata.sceNid : { *(.rodata.sceNid) } :all
	.lib.stub : { *(.lib.stub) } :all
	.rodata : { *(.rodata .rodata.*) } :all
	.data : { *(.data .data.* .got) } :all
	.bss : { *(.bss .bss.* COMMON) } :all
	/DISCARD/ : { *(.reginfo .MIPS.abiflags .pdr .mdebug.* .comment .note.*) }
}
