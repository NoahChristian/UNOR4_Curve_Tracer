// linktx.h - what the RA4M1 sends to the host, without stopping a waveform.
//
// Included from ra4m1_io.ino after LINK is defined and before anything sends.
//
// WHY THIS EXISTS.  The board core's UART::write() returns only once the last
// byte has left the wire: it starts the transfer, then spins on `tx_empty`.
// At 115,200 baud a character takes about 87 us, so a 25-character line held
// the main loop for about 2 ms - and while a wave runs, the main loop is what
// writes the points.  Seen on a scope 2026-12-19: a 1 kHz wave held flat for
// a few milliseconds at a time.
//
// WHAT IT DOES.  Every line for the host goes through gLinkTx.  With no wave
// running it passes straight to LINK, exactly as before.  While a wave runs,
// it goes into a ring instead, and linkTxPump(), called between DAC writes,
// hands what has collected to the UART driver, R_SCI_UART_Write(), and
// returns at once.  The driver sends it from its transmit interrupt, a few
// microseconds a character, while the wave keeps writing.  Only the core's
// wrapper waits; the driver underneath never did.
//
// WHY THE DRIVER AND NOT THE REGISTER.  The first version wrote the transmit
// register directly, as the core's write_raw() does.  On the bench nothing
// came out until the wave stopped, and the host gave up on a start it never
// heard acknowledged - most likely because this channel runs its FIFO, which
// takes its data through a different register.  The driver knows which; this
// file does not have to.
//
// HOW IT REACHES THE DRIVER.  Its control block, UART::uart_ctrl, is private.
// C++ lets an explicit template instantiation name a private member (the
// access check does not apply there), so LinkCtrlTag below yields a pointer
// to it without editing the core.  If the core ever renames that member,
// this stops compiling rather than doing something else.

#define LINKTX_RING  512               // bytes queued while a wave runs
#define LINKTX_CHUNK 64                // bytes per driver transfer

// The private-member pointer, by explicit instantiation.
struct LinkCtrlTag { typedef sci_uart_instance_ctrl_t UART::*type; };
template <typename Tag, typename Tag::type M> struct LinkRob {
  friend typename Tag::type linkCtrlMember(Tag) { return M; }
};
typename LinkCtrlTag::type linkCtrlMember(LinkCtrlTag);
template struct LinkRob<LinkCtrlTag, &UART::uart_ctrl>;

static sci_uart_instance_ctrl_t *linkCtrl(void) {
  return &(LINK.*linkCtrlMember(LinkCtrlTag()));
}

static uint8_t   gTxRing[LINKTX_RING];
static uint16_t  gTxHead = 0, gTxTail = 0;
static uint8_t   gTxChunk[2][LINKTX_CHUNK];  // one in flight, one filling
static uint8_t   gTxCur = 0;
static uint8_t   gTxPend = 0;                // bytes in gTxChunk[gTxCur] not yet started
static bool      gTxQueue = false;           // set while a wave runs
static uint32_t  gTxBytes = 0;               // characters queued while queuing

static inline bool linkTxEmpty(void) { return gTxHead == gTxTail; }

// Never waits.  Starts the next chunk if the driver has taken the last one.
// A chunk handed over stays untouched until the driver has moved all of it
// into the hardware, so two buffers, alternating, are enough.
//
// THE DRIVER DOES NOT REFUSE A WRITE WHILE ONE IS IN FLIGHT, so this checks
// first.  R_SCI_UART_Write()'s busy check sits inside its parameter-checking
// block, and the core builds with that off (BSP_CFG_PARAM_CHECKING_ENABLE 0).
// A second write then replaces the transfer in progress: before this check,
// a line followed closely by another lost everything past the 16 bytes
// already in the transmit FIFO, newline included, and the host read the two
// as one.  Seen 2026-12-20 as notes arriving 14 or 15 characters long.
// tx_src_bytes is the driver's count of bytes not yet in the hardware, the
// same thing linkTxFlush() waits on.
static void linkTxPump(void) {
  if (linkCtrl()->tx_src_bytes) return;
  if (!gTxPend) {
    if (linkTxEmpty()) return;
    uint8_t *c = gTxChunk[gTxCur];
    while (gTxPend < LINKTX_CHUNK && !linkTxEmpty()) {
      c[gTxPend++] = gTxRing[gTxTail];
      gTxTail = (uint16_t)((gTxTail + 1) % LINKTX_RING);
    }
  }
  if (R_SCI_UART_Write(linkCtrl(), gTxChunk[gTxCur], gTxPend) == FSP_SUCCESS) {
    gTxPend = 0;
    gTxCur ^= 1;
  }
}

// Everything queued, out and finished, blocking.  Before anything is sent
// the core's way again, because the core's write() spins forever on a
// transfer the driver refuses as busy.
static void linkTxFlush(void) {
  while (!linkTxEmpty() || gTxPend) linkTxPump();
  sci_uart_instance_ctrl_t *c = linkCtrl();
  while (c->tx_src_bytes) { }
  while (!c->p_reg->SSR_b.TEND) { }
}

static void linkTxQueue(bool on) {
  if (!on) linkTxFlush();
  gTxQueue = on;
}

class LinkTx : public Print {
 public:
  size_t write(uint8_t c) override {
    if (!gTxQueue) {
      if (!linkTxEmpty() || gTxPend) linkTxFlush();
      return LINK.write(c);
    }
    uint16_t next = (uint16_t)((gTxHead + 1) % LINKTX_RING);
    // FULL: let the driver drain rather than drop anything.  A line the host
    // never sees is a reply it waits out.
    while (next == gTxTail) linkTxPump();
    gTxRing[gTxHead] = c;
    gTxHead = next;
    gTxBytes++;
    return 1;
  }
  // A whole string at once when not queuing, as LINK.print() did before.
  size_t write(const uint8_t *buf, size_t n) override {
    if (!gTxQueue) {
      if (!linkTxEmpty() || gTxPend) linkTxFlush();
      return LINK.write(buf, n);
    }
    for (size_t i = 0; i < n; i++) write(buf[i]);
    return n;
  }
  using Print::write;
};

static LinkTx gLinkTx;
