// iomem.h - the RA4M1's own stack, its hardware guard, and the `?` RAM line.
//
// WHY THIS SKETCH DOES NOT RUN ON THE CORE'S STACK.  The board core's linker
// script (variants/UNOWIFIR4/fsp.ld) gives main() a fixed stack of
// BSP_CFG_STACK_MAIN_BYTES, 0x400 = 1 KB, at the top of RAM, with the heap
// directly below it and nothing between them.  The identity report (`W?`),
// which the host asks for at every boot, peaked at 1,544 bytes on 2026-12-23:
// about 520 bytes into the heap's region.  The size is compiled into the
// core's prebuilt libfsp.a as well as the linker script, so a sketch cannot
// change it.
//
// SO setup() SWITCHES TO A STACK OF ITS OWN AND NEVER COMES BACK.
// memStackRun() fills gIoStack with MEM_FILL, points the main stack pointer
// at its top, and calls the sketch's real setup and then its loop for ever.
// main()'s frame stays behind in the old block, unused, because nothing ever
// returns to it.  Interrupts push onto whatever the main stack pointer holds,
// so they land on this stack too, and MEM_STACK_BYTES has to cover the
// deepest call plus a nested interrupt.
//
// THE CHIP GUARDS IT.  The RA4M1's stack pointer monitor (R_MPU_SPMON; entry
// 0 watches the main stack pointer) is set to gIoStack's bounds once the
// switch is made, and told to reset the chip if the stack pointer ever leaves
// them.  So an overflow is a reset whose cause reads `stack_error` in the
// identity report (ioreset.h), not silent corruption of the globals below
// it.  Its registers are then write-protected.
//
// THE CORE HAD ALREADY TURNED IT ON, AND NOTHING HEARD IT.  SystemInit() in
// the prebuilt core sets the monitor over the 1 KB block, in NMI (non-maskable
// interrupt) mode, and the core's NMI_Handler calls whatever callbacks are
// registered - none here - clears the flag and returns.  Read from the
// disassembly of this image, 2026-12-24.  So every overrun past 1 KB raised
// an NMI that went nowhere.  memStackRun() turns it off before moving the
// stack pointer, because leaving the old block would trip it.
//
// THE HEAP CAN NO LONGER MEET THE STACK.  gIoStack is in .bss, below the
// heap, and the core's _sbrk() refuses to grow past __HeapLimit, the bottom
// of the old 1 KB block (libfsp.a's bsp_sbrk.o compares against __HeapLimit,
// not the stack pointer).
//
// THE `?` LINE reports the deepest point the stack has reached, found as the
// lowest byte no longer holding the fill.  A byte the program itself wrote as
// MEM_FILL reads as untouched, so the figure can be low by a few bytes.  Once
// a second memCheck() sends a RAM note if fewer than MEM_WARN_LEFT bytes of
// the stack have never been used, or if the monitor is off, repeated every
// 60 s while that holds.

extern "C" char __HeapBase;
extern "C" char __HeapLimit;
extern "C" void *_sbrk(ptrdiff_t incr);

#define MEM_STACK_BYTES  4096
#define MEM_FILL         0xA5
#define MEM_WARN_LEFT    512
#define MEM_WARN_EVERY   60000UL

static uint32_t gIoStack[MEM_STACK_BYTES / 4] __attribute__((aligned(8)));
static void (*gMemSetup)(void) = nullptr;
static void (*gMemLoop)(void)  = nullptr;

// Entered on the new stack, from memStackRun().  Extern "C" and used, so the
// branch in the assembly below finds it by name.
extern "C" __attribute__((noreturn, used, noinline)) void memStackEntry(void) {
  const uint32_t lo = (uint32_t)&gIoStack[0];
  const uint32_t hi = (uint32_t)&gIoStack[MEM_STACK_BYTES / 4] - 1u;
  R_MPU_SPMON->SP[0].SA  = lo;
  R_MPU_SPMON->SP[0].EA  = hi;
  R_MPU_SPMON->SP[0].OAD = (uint16_t)0xA501;   // key 0xA5; 1 = reset, not NMI
  R_MPU_SPMON->SP[0].CTL = (uint16_t)0x0001;   // enable
  R_MPU_SPMON->SP[0].PT  = (uint16_t)0xA501;   // key 0xA5; protect the above
  gMemSetup();
  for (;;) gMemLoop();
}

// Call as the whole of setup().  Does not return.
__attribute__((noreturn, noinline))
static void memStackRun(void (*setupFn)(void), void (*loopFn)(void)) {
  gMemSetup = setupFn;
  gMemLoop  = loopFn;
  // Still on the core's stack here, so the whole of gIoStack is free to fill.
  uint8_t *p = (uint8_t *)gIoStack;
  for (size_t i = 0; i < MEM_STACK_BYTES; i++) p[i] = MEM_FILL;
  // The core left the monitor on, over its own block; off before the switch,
  // or the stack pointer leaving that block trips it.  Writing 0 also clears
  // an error flag left by an earlier overrun.
  (void)R_MPU_SPMON->SP[0].CTL;
  R_MPU_SPMON->SP[0].CTL = (uint16_t)0x0000;
  register uint32_t top asm("r0") = (uint32_t)&gIoStack[MEM_STACK_BYTES / 4];
  __asm volatile (
    "msr msp, r0      \n"
    "isb              \n"
    "bl memStackEntry \n"
    "b .              \n"
    : : "r"(top) : "memory");
  __builtin_unreachable();
}

static uint32_t memStackSize(void) { return MEM_STACK_BYTES; }

// Deepest the stack has been since boot, in bytes below its top.
static uint32_t memStackPeak(void) {
  const uint8_t *p   = (const uint8_t *)gIoStack;
  const uint8_t *top = p + MEM_STACK_BYTES;
  while (p < top && *p == MEM_FILL) p++;
  return (uint32_t)(top - p);
}

static bool memStackGuarded(void) {
  return (R_MPU_SPMON->SP[0].CTL & 0x0001u) != 0;
}

static uint32_t memHeapSize(void) {
  return (uint32_t)(&__HeapLimit - &__HeapBase);
}

static uint32_t memHeapFree(void) {
  const char *brk = (const char *)_sbrk(0);
  return (brk && brk <= &__HeapLimit) ? (uint32_t)(&__HeapLimit - brk) : 0;
}

static bool gMemWarn = false;

static void memCheck(uint32_t now, void (*say)(const char *)) {
  static uint32_t lastCheck = 0, lastSaid = 0;
  if ((uint32_t)(now - lastCheck) < 1000UL) return;
  lastCheck = now;
  const uint32_t left = MEM_STACK_BYTES - memStackPeak();
  gMemWarn = left < MEM_WARN_LEFT || !memStackGuarded();
  if (gMemWarn && (lastSaid == 0 || (uint32_t)(now - lastSaid) >= MEM_WARN_EVERY)) {
    lastSaid = now ? now : 1;
    char why[96];
    if (!memStackGuarded()) {
      snprintf(why, sizeof(why), "RAM: the stack monitor is not enabled");
    } else {
      snprintf(why, sizeof(why), "RAM: only %lu B of the %u B stack have "
               "never been used", (unsigned long)left, (unsigned)MEM_STACK_BYTES);
    }
    say(why);
  }
}

// One line for the `?` block, in the same `# ` form as the rest of it.
static void memReport(Print *o) {
  o->print(F("# mem: stack peak "));
  o->print(memStackPeak());       o->print(F(" B of "));
  o->print(memStackSize());       o->print(F(" B, "));
  o->print(memStackGuarded() ? F("guarded") : F("NOT guarded"));
  o->print(F("; heap "));
  o->print(memHeapFree());        o->print(F(" of "));
  o->print(memHeapSize());        o->print(F(" B free"));
  o->println(gMemWarn ? F("; WARNING, see the RAM note") : F(""));
}
