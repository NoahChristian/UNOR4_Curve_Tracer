// iomem.h - how much RAM the running firmware has left, for the `?` report.
//
// THE BUILD'S FIGURE IS NOT THIS.  arduino-cli reports "22,188 bytes left for
// local variables", but on this core the stack is NOT what is left.  The
// linker script (variants/UNOWIFIR4/fsp.ld) puts a fixed main stack of
// BSP_CFG_STACK_MAIN_BYTES, 0x400 = 1 KB, at the top of RAM (0x20007B00 to
// 0x20007F00 in this image; the vector table's initial stack pointer is
// 0x20007F00), and the heap gets everything between the end of the globals
// and that block.
//
// NOTHING STOPS THE STACK AT 1 KB.  Below __StackLimit is the heap's region,
// and a deeper stack simply carries on into it.  That costs nothing while the
// heap below is unused, and corrupts whatever is there once it is not.
//
// SO THE FIGURE IS THE STACK'S DEEPEST POINT, wherever that is.  memPaint()
// fills everything from a little above the heap's current top up to just
// below the stack pointer with 0xA5, once, at boot.  memStackPeak() finds the
// lowest byte no longer holding the fill and reports the distance from the
// top of the stack.  Over 1024 means the stack left its block.
//
// FOUND 2026-12-19: the first version painted the 1 KB block only, and
// reported 0 bytes of it untouched within 40 s of boot.  So the stack had
// reached the bottom of its block at least once, and that version could not
// say by how much more.
//
// Two ways it can mislead, both small: a byte overwritten with 0xA5 itself
// reads as untouched, and heap that grows into the painted region after boot
// reads as stack.  The heap is reported beside it, so the second shows.

extern "C" char __HeapBase;
extern "C" char __HeapLimit;
extern "C" char __StackLimit;
extern "C" char __StackTop;
extern "C" void *_sbrk(ptrdiff_t incr);

#define MEM_FILL     0xA5
#define MEM_HEAP_GAP 256        // left unpainted above the heap's top

static uint8_t *gMemPaintLo = nullptr;

static inline uint8_t *memSp(void) {
  uint8_t *sp;
  __asm volatile ("mov %0, sp" : "=r"(sp));
  return sp;
}

// At boot, before anything deep has run.  Stops 32 bytes below the current
// stack pointer so it never writes over this function's own frame.
static void memPaint(void) {
  uint8_t *p = (uint8_t *)_sbrk(0) + MEM_HEAP_GAP;
  if (p < (uint8_t *)&__HeapBase || p > (uint8_t *)&__StackLimit) {
    p = (uint8_t *)&__StackLimit;
  }
  gMemPaintLo = p;
  uint8_t *end = memSp() - 32;
  while (p < end) *p++ = MEM_FILL;
}

static uint32_t memStackSize(void) {
  return (uint32_t)(&__StackTop - &__StackLimit);
}

// Deepest the stack has been since boot, in bytes below __StackTop.
static uint32_t memStackPeak(void) {
  if (!gMemPaintLo) return 0;
  const uint8_t *p   = gMemPaintLo;
  const uint8_t *top = (const uint8_t *)&__StackTop;
  while (p < top && *p == MEM_FILL) p++;
  return (uint32_t)(top - p);
}

// How far below the stack's deepest point the paint still reaches.  If
// this is 0 the stack went at least as far as the paint did.
static uint32_t memStackMargin(void) {
  if (!gMemPaintLo) return 0;
  const uint8_t *p = gMemPaintLo;
  const uint8_t *top = (const uint8_t *)&__StackTop;
  while (p < top && *p == MEM_FILL) p++;
  return (uint32_t)(p - gMemPaintLo);
}

static uint32_t memHeapSize(void) {
  return (uint32_t)(&__HeapLimit - &__HeapBase);
}

static uint32_t memHeapFree(void) {
  const char *brk = (const char *)_sbrk(0);
  return (brk && brk <= &__HeapLimit) ? (uint32_t)(&__HeapLimit - brk) : 0;
}

// One line for the `?` block, in the same `# ` form as the rest of it.
static void memReport(Print *o) {
  o->print(F("# mem: stack peak "));
  o->print(memStackPeak());       o->print(F(" B of a "));
  o->print(memStackSize());       o->print(F(" B block, "));
  o->print(memStackMargin());     o->print(F(" B of paint left below it; heap "));
  o->print(memHeapFree());        o->print(F(" of "));
  o->print(memHeapSize());        o->println(F(" B free"));
}
