/* QEMU's RISC-V `virt` board, 32-bit (qemu-system-riscv32 -M virt -bios none
 * -kernel image.elf): code and data in the DRAM at 0x80000000. QEMU loads
 * the ELF and starts it at _start; with `-semihosting-config enable=on`
 * semihosting carries the console, the arguments and the exit status.
 *
 * For the generic RISC-V runtimes (libojayrt_riscv32_ilp32f.a,
 * libojayrt_riscv32_ilp32d.a); the default `virt` CPU has the F and D
 * extensions. */
MEMORY
{
  CODE (rwx) : ORIGIN = 0x80000000, LENGTH = 1M
  RAM  (rwx) : ORIGIN = 0x80100000, LENGTH = 3M
}
STACK_SIZE = 64K;
INCLUDE riscv-sections.ld
