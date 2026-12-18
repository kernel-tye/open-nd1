.syntax unified
.cpu cortex-m4
.fpu fpv4-sp-d16
.thumb

.section .isr_vector, "a", %progbits
.global g_pfnVectors
g_pfnVectors:
  .word _estack
  .word Reset_Handler
  .word Default_Handler  /* NMI */
  .word Default_Handler  /* HardFault */
  .word Default_Handler  /* MemManage */
  .word Default_Handler  /* BusFault */
  .word Default_Handler  /* UsageFault */
  .word 0
  .word 0
  .word 0
  .word 0
  .word Default_Handler  /* SVC */
  .word Default_Handler  /* DebugMon */
  .word 0
  .word Default_Handler  /* PendSV */
  .word SysTick_Handler  /* SysTick */

.section .text.Reset_Handler
.global Reset_Handler
.type Reset_Handler, %function
Reset_Handler:
  /* Set VTOR to this image's vector table (0x08000000 for BL, 0x08004000 for App) */
  ldr r0, =0xE000ED08
  ldr r1, =g_pfnVectors
  str r1, [r0]

  /* Enable FPU CP10 & CP11 */
  ldr r0, =0xE000ED88
  ldr r1, [r0]
  orr r1, r1, #(0xF << 20)
  str r1, [r0]
  dsb
  isb

  /* Copy .data from Flash to RAM */
  ldr r0, =_sdata
  ldr r1, =_edata
  ldr r2, =_sidata
1:
  cmp r0, r1
  bhs 2f
  ldr r3, [r2], #4
  str r3, [r0], #4
  b 1b

2:
  /* Zero .bss */
  ldr r0, =_sbss
  ldr r1, =_ebss
  movs r2, #0
3:
  cmp r0, r1
  bhs 4f
  str r2, [r0], #4
  b 3b

4:
  bl main
5:
  b 5b

.section .text.Default_Handler, "ax", %progbits
.weak SysTick_Handler
.thumb_set SysTick_Handler, Default_Handler
.global Default_Handler
.type Default_Handler, %function
Default_Handler:
  b Default_Handler
