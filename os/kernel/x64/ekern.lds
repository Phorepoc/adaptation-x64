/* PHOREPOC x64 LP64: generated from os/kernel/x86/board/ekern.lds by sed (make_ekern_m64.sh): ROM at KRomLinearBase = __U(0x80000000), kernel data at KKernelDataBase = __K(0x80000000) (ekern/mm/mmboot.h). */
/* ekern.lds -- Phorepoc amd64/x32: ONE multiboot2 ELF holding
 *   - the throw-away LOW boot stub (boot.S + xboot.cpp), identity-addressed at 1 MiB, and
 *   - the EKA2 kernel image at the flexible memory model's NATIVE linear addresses
 *     (include/memmodel/epoc/flexible/x86/mmboot.h): "ROM" at KRomLinearBase 0x80000000,
 *     kernel .data/.bss at KKernelDataBase 0xC8000000 (load image kept inside the ROM, as a
 *     real XIP ROM does -- the bootstrap copies it out).
 * GRUB loads by physical (LMA) address; xboot.cpp builds the page tables that make the VMAs
 * true. Non-PIC x32 code is fine above 2 GiB (32-bit addressing, R_X86_64_32) -- see
 */
ENTRY(_start)

MEMORY
	{
	LOW   (rwx) : ORIGIN = 0x00100000, LENGTH = 1M			/* boot stub: VMA = LMA           */
	ROMP  (rwx) : ORIGIN = 0x00200000, LENGTH = 30M			/* where the ROM sits physically  */
	ROMV  (rx)  : ORIGIN = 0x180000000, LENGTH = 30M			/* ... and linearly               */
	DATV  (rw)  : ORIGIN = 0xFFFFFF8080000000, LENGTH = 64M			/* kernel .data/.bss, run address */
	}

SECTIONS
	{
	.boot :
		{
		KEEP(*(.multiboot))
		*boot.o(.text .text.* .rodata .rodata.* .data .data.*)
		*xboot.o(.text .text.* .rodata .rodata.* .data .data.*)
		*p64loader.o(.text .text.* .rodata .rodata.* .data .data.*)	/* PHOREPOC x64 LP64: ROM v64 runs in the bootstrap */
		*(.boot.hook)		/* board code the bootstrap calls before the kernel is mapped (Lp64BuiltinDevice) */
		} >LOW
	.boot.bss (NOLOAD) :
		{
		*boot.o(.bss .bss.* COMMON)
		*xboot.o(.bss .bss.* COMMON)
		*p64loader.o(.bss .bss.* COMMON)
		} >LOW

	/* ROM header area: TRomHeader + the primary/variant TRomEntry + TRomImageHeader records.
	 * Reserved here, FILLED IN AT BOOT by xboot.cpp from the symbols below (the "ROM" is RAM). */
	.romhdr : ALIGN(0x1000)
		{
		__rom_lin = .;
		BYTE(0)
		. = __rom_lin + 0x1000;
		} >ROMV AT>ROMP
	__rom_phys = LOADADDR(.romhdr);
	/* Every ROM section's load address is pinned to  __rom_phys + (its linear address - __rom_lin):
	 * with plain ">ROMV AT>ROMP" ld aligns VMA and LMA independently, and one 16-byte slip breaks the
	 * ROM's linear<->physical correspondence (seen: .rodata strings read 16 bytes off). */

	.text ALIGN(0x1000) : AT(__rom_phys + (ADDR(.text) - __rom_lin))
		{
		__code_base = .;
		*(.text.entry)				/* _E32Startup first */
		*(.text .text.*)
		. = ALIGN(0x1000);
		__utext_base = .;			/* ring-3 XIP code: the ROM secondary (xk_minisec.cpp) */
		*(.utext)
		__utext_end = .;
		. = ALIGN(0x1000);			/* what follows is the kernel's alone (xk_protect.cpp) */
		} >ROMV
	.rodata ALIGN(32) : AT(__rom_phys + (ADDR(.rodata) - __rom_lin))
		{
		*(.rodata .rodata.*)
		*(.data.rel.ro .data.rel.ro.*)
		. = ALIGN(8);
		__init_array_start = .;
		KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
		KEEP(*(.init_array))
		KEEP(*(.ctors))
		__init_array_end = .;
		. = ALIGN(0x1000);
		} >ROMV
	__code_end = .;
	__data_load = .;													/* ROM-linear address of the .data image */

	.data 0xFFFFFF8080000000 : AT(__rom_phys + (__data_load - __rom_lin))
		{
		__data_run = .;
		*(.data .data.*)
		*(.ustacks)
		. = ALIGN(4);
		__data_run_end = .;
		} >DATV
	__data_size = __data_run_end - __data_run;

	.bss (NOLOAD) : ALIGN(4)
		{
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(0x1000);
		__bss_end = .;
		} >DATV
	__svdata_size = __bss_end - __data_run;							/* TRomHeader::iTotalSvDataSize */

	/* The statically linked user EXE (uexe/uexe.lds is linked for exactly this ROM address). */
	.uimage 0x180400000 : AT(__rom_phys + 0x400000)
		{
		__uimage_base = .;
		KEEP(*(.uimage))
		. = ALIGN(0x1000);
		}
	/* PHOREPOC x64 LP64 : ROM v64 -- the bank xboot's BuildRomFiles (the shared LP64) places the P64Image files into,
	 * right after the PORF list in .uimage. Zero-filled by the loader (NOBITS); inside boot.S's 4 GiB identity map. */
	.romarea (ADDR(.uimage) + SIZEOF(.uimage)) (NOLOAD) : AT(__rom_phys + (ADDR(.romarea) - __rom_lin))
		{
		__romarea_base = .;
		. += __romarea_size;		/* make_ekern_m64.sh --defsym, sized from the ROM's files (no fixed cap) */
		}
	ASSERT(__data_load + SIZEOF(.data) <= 0x180400000, "kernel image overlaps the user image window")
	__rom_size = (LOADADDR(.romarea) + SIZEOF(.romarea)) - __rom_phys;	/* the ROM bank: loaded image + the ROM v64 area */
	/* the PORF file list (romfiles.bin) AFTER the ROM, outside __rom_size: only xboot's BuildRomFiles reads
	 * it (through the identity map, before the kernel runs), so the kernel's ROM no longer maps it. In the ROM it cost one
	 * boot page table per 2 MB, and PageTableAllocator::Init2 claims every boot page table before RPageArray::Init2B
	 * (mm.cpp:912): with LP64's 30 segments in the one boot slab, the 1790-image set (210 MB list) overflowed it
	 * (NewSlab -> MM::MemoryLock(NULL), #GP in DMutex::Wait). xboot keeps its pages out of the RAM bank, as before. */
	.romfiles (ADDR(.romarea) + SIZEOF(.romarea)) : AT(__rom_phys + (ADDR(.romfiles) - __rom_lin))
		{
		KEEP(*(.romfiles))
		. = ALIGN(0x1000);
		}
	__romfiles_phys = LOADADDR(.romfiles);
	__romfiles_size = SIZEOF(.romfiles);

	/DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
	}
