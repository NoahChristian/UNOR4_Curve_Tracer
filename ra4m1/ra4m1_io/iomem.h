// iomem.h - how much RAM the running firmware has left, for the `?` report.
//
// THE BUILD'S FIGURE IS NOT THIS.  arduino-cli reports "22,772 bytes left for
// local variables", but on this core the stack is NOT what is left.  The
// linker script (variants/UNOWIFIR4/fsp.ld) puts a fixed main stack of
// BSP_CFG_STACK_MAIN_BYTES, 0x400 = 1 KB, at the top of RAM, and the heap gets
// everything between the end of the globals and that block.  So two numbers,
// and the stack is the one with almost no room:
//
//   heap   free between the heap's current top and __HeapLimit, now
//   stack  the least ever left between __StackLimit and the deepest the
//          stack has reached since boot
//
// THE STACK FIGURE IS A HIGH-WATER MARK, read from a fill pattern.  memPaint()
// fills the unused stack with 0xA5 once, at boot; memStackFreeMin() counts how
// much of the fill is still intact from the bottom up.  A sample of the stack
// pointer taken anywhere would miss the deepest call, which is the one that
// matters.  The pattern can be overwritten by chance with 0xA5 itself, which
// reads as slightly MORE free than is true, by at most a few bytes.

extern "C" char __HeapBase;
extern "C" char __HeapLimit;
extern "C" char __StackLimit;
extern "C" char __StackTop;
extern "C" void *_sbrk(ptrdiff_t incr);

#define MEM_FILL 0xA5

static inline uint8_t *memSp(void) {
  uint8_t *sp;
  __asm volatile ("mov %0, sp" : "=r"(sp));
  return sp;
}

// At boot, before anything deep has run.  Stops 32 bytes below the current
// stack pointer so it never writes over this function's own frame.
static void memPaint(void) {
  uint8_t *p   = (uint8_t *)&__StackLimit;
  uint8_t *end = memSp() - 32;
  while (p < end) *p++ = MEM_FILL;
}

static uint32_t memStackSize(void) {
  return (uint32_t)(&__StackTop - &__StackLimit);
}

static uint32_t memStackFreeMin(void) {
  const uint8_t *p   = (const uint8_t *)&__StackLimit;
  const uint8_t *top = (const uint8_t *)&__StackTop;
  while (p < top && *p == MEM_FILL) p++;
  return (uint32_t)(p - (const uint8_t *)&__StackLimit);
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
  o->print(F("# mem: stack "));
  o->print(memStackFreeMin());    o->print(F(" of "));
  o->print(memStackSize());       o->print(F(" B never used; heap "));
  o->print(memHeapFree());        o->print(F(" of "));
  o->print(memHeapSize());        o->println(F(" B free"));
}
