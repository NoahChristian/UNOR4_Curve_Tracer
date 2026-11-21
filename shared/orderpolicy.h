// orderpolicy.h - sweep point ordering.  ctVisitIndex() and nothing else.
//
// Header-only and free of Arduino.h on purpose: this is the one piece of the
// sequencer that is pure arithmetic, so it can be exercised exhaustively
// without a converter, a bus, or a DUT attached.
//
// WHY ORDERING IS A FIRST-CLASS FEATURE.  At roughly one settled point per
// second a hundred-point curve spends over a minute under bias, and a
// transistor's -2 mV/degC Vbe drift is a larger error than anything in the
// converters.  Visiting points in axis order makes that drift a smooth slope
// that is indistinguishable from real device behavior.  Visiting them in a
// scrambled but deterministic order turns the same drift into a
// high-frequency residual that can be seen and subtracted.
//
// EVERY POLICY MUST BE A BIJECTION on [0, n).  The sequencer counts points and
// declares a sweep complete when it has visited n of them; a policy that
// repeated or skipped an index would silently produce a record with a
// duplicated point and a missing one.  That property is asserted exhaustively
// by the self-test rather than argued for here.

#ifndef ORDERPOLICY_H
#define ORDERPOLICY_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
  ORD_SEQUENTIAL = 0,   /* 0,1,2,...  the baseline, and the only order
                           comparable with other people's curve tracers */
  ORD_REVERSE,          /* n-1,...,0  run paired with sequential to separate
                           drift from hysteresis */
  ORD_ENDS,             /* 0,n-1,1,n-2,...  alternating from both ends */
  ORD_INTERLEAVED,      /* bit-reversal; THE DEFAULT - see below */
  ORD_RANDOM            /* seeded coprime stride */
} CtOrderPolicy;

#define ORD_DEFAULT ORD_INTERLEAVED

// Smallest power of two >= n, for n >= 1.
static inline uint32_t ord_pow2_ceil(uint32_t n) {
  uint32_t p = 1;
  while (p < n) p <<= 1;
  return p;
}

static inline uint32_t ord_bitrev(uint32_t v, uint32_t bits) {
  uint32_t r = 0;
  for (uint32_t i = 0; i < bits; i++) {
    r = (r << 1) | (v & 1u);
    v >>= 1;
  }
  return r;
}

static inline uint32_t ord_log2(uint32_t p) {
  uint32_t b = 0;
  while ((1u << b) < p) b++;
  return b;
}

// gcd, for picking a stride coprime to n.
static inline uint32_t ord_gcd(uint32_t a, uint32_t b) {
  while (b) { uint32_t t = a % b; a = b; b = t; }
  return a;
}

// Which point index to visit on step `visit`, for a sweep of `n` points.
//
// Pure: same arguments, same answer, forever.  That is what lets two runs be
// compared point-for-point, and it is why ORD_RANDOM uses a stride rather than
// a shuffled table - there is no state to carry and no array to allocate.
static inline uint32_t ctVisitIndex(CtOrderPolicy pol, uint32_t n,
                                    uint32_t visit, uint32_t seed) {
  if (n == 0) return 0;
  if (visit >= n) visit %= n;

  switch (pol) {
    case ORD_SEQUENTIAL:
      return visit;

    case ORD_REVERSE:
      return n - 1u - visit;

    case ORD_ENDS:
      // 0, n-1, 1, n-2, ...  Even steps walk up from the bottom, odd steps
      // walk down from the top.  A bijection for both parities of n.
      return (visit & 1u) ? (n - 1u - (visit >> 1)) : (visit >> 1);

    case ORD_INTERLEAVED: {
      // Bit-reversal (van der Corput) over the next power of two, SKIPPING
      // values that land outside [0, n).  Skipping is what keeps this a
      // bijection for an n that is not a power of two - the alternative,
      // folding out-of-range values back in, collides.
      //
      // Three properties no other policy here has together: drift becomes a
      // high-frequency residual rather than an axis-correlated slope; it is
      // deterministic, so two runs compare point-for-point; and a truncated
      // run is still a valid COARSE sweep of the whole axis rather than half
      // a curve.
      uint32_t p = ord_pow2_ceil(n);
      uint32_t bits = ord_log2(p);
      uint32_t seen = 0;
      for (uint32_t k = 0; k < p; k++) {
        uint32_t r = ord_bitrev(k, bits);
        if (r >= n) continue;
        if (seen == visit) return r;
        seen++;
      }
      return visit;   /* unreachable while n <= p */
    }

    case ORD_RANDOM: {
      // (visit * stride + offset) mod n, with stride coprime to n, which is a
      // bijection.  Deterministic from the seed, which is recorded with the
      // run.
      //
      // This exists for exactly one reason: bit-reversal is itself periodic
      // and can alias against periodic interference - a slow thermal cycle
      // from a nearby fan, say.  A coprime stride has a different structure
      // and will not alias the same way.
      if (n <= 2) return visit;
      uint32_t stride = (seed % (n - 1u)) + 1u;
      uint32_t guard = 0;
      while (ord_gcd(stride, n) != 1u && guard++ < n) {
        stride = (stride % (n - 1u)) + 1u;
      }
      if (ord_gcd(stride, n) != 1u) stride = 1u;   /* give up safely */
      uint32_t offset = (seed / 7u) % n;
      return (uint32_t)(((uint64_t)visit * stride + offset) % n);
    }
  }
  return visit;
}

static inline const char *ctOrderName(CtOrderPolicy p) {
  switch (p) {
    case ORD_SEQUENTIAL:  return "sequential";
    case ORD_REVERSE:     return "reverse";
    case ORD_ENDS:        return "ends";
    case ORD_INTERLEAVED: return "interleaved";
    case ORD_RANDOM:      return "random";
  }
  return "?";
}

// NOTE ON A POLICY THAT IS DELIBERATELY ABSENT.
//
// "Zigzag" in the sense of sweeping up and then back down is NOT here, and
// must not be added as a policy, because it visits 2n points and so is not a
// permutation of n - it would break the sequencer's completeness count.  A
// doubled up-and-down sweep is expressed by the AXIS carrying 2n materialized
// values, which keeps ordering and extent as separate concerns.  ORD_ENDS is
// the permutation that interleaves the two ends of the axis.

#endif  // ORDERPOLICY_H
