#!/usr/bin/env python3
"""Temperature coefficients of the device under test - PLACEHOLDERS.

    from tempco import IC_PER_C, VBE_PER_C, PROVENANCE

EVERY ABSOLUTE TEMPERATURE THIS PROJECT REPORTS PASSES THROUGH ONE OF THESE
TWO NUMBERS, and neither has been measured.  They are textbook figures for a
silicon bipolar junction, applied to a specific BD139 on this bench.  Gathered
here rather than left inline in four tools so that there is one place to fix,
one place to look, and no chance of two tools disagreeing about what a degree
is.

WHY THEY ARE NOT IN THE CALIBRATION EEPROM.  The v2 cal record describes a
BOARD: its DAC scales, its converter offsets, its cross-coupling.  A tempco
describes the DEVICE UNDER TEST.  Putting it there would attach a property of
the thing being measured to the thing doing the measuring, and the next
transistor would inherit it silently.

WHAT THEY COST WHILE THEY ARE GUESSES.  Shapes do not care: time constants
come from where a curve bends, so any scale error on the thermometer cancels
and a relaxation fit is unaffected.  Absolutes do care, directly and
proportionally - a 10% error here is 10% on every degC and every degC/W.  That
is why the measured theta_JA moved 101, 106, 126 degC/W across one afternoon
as the method improved while these numbers never changed: the improvements
were real and none of them touched the conversion underneath.

HOW TO REPLACE THEM.  Hold the device at two known junction temperatures and
measure, which needs a controlled thermal environment rather than more
cleverness here:

  IC_PER_C   hold V_BE and V_CE fixed, step the AMBIENT, record I_C at each
             settled temperature.  The slope of ln(I_C) against T is the
             coefficient.  Use the same V_BE and I_C range the real
             measurements run at - it is not constant across current.

  VBE_PER_C  hold I_C fixed with the servo in tools/isothermal.py, step the
             ambient, record V_BE.  This is the temperature-sensitive
             parameter of MIL-STD-883 Method 1012, and the standard's own
             procedure applies unchanged.

Record the result in docs/ as a `result` file with its raw capture, set
MEASURED below to the date, and these become real numbers.
"""

# ---------------------------------------------------------------------------
# PLACEHOLDER VALUES.  Replace from a two-temperature measurement.
# ---------------------------------------------------------------------------

# Fractional change in collector current per degree, at fixed V_BE.
# Textbook range is roughly 0.07 to 0.09 per degC; 0.077 is the usual quote
# for a silicon BJT near room temperature at moderate current.
IC_PER_C = 0.077

# Change in base-emitter voltage per degree, at fixed collector current.
# Textbook -1.8 to -2.2 mV/degC.
VBE_PER_C = -0.0020

# Set to an ISO date once these come from a measurement on this bench, and
# name the capture it came from.  While this is None every temperature derived
# from them is a PENDING number, however many digits it is printed with.
MEASURED = None
CAPTURE = None

PROVENANCE = (
    "PLACEHOLDER: textbook coefficients, not measured on this device. "
    "Time constants are unaffected; absolute degC and degC/W scale directly "
    "with these and carry at least 10% systematic until replaced."
    if MEASURED is None else
    "measured %s, see docs/%s" % (MEASURED, CAPTURE)
)


def note():
    """One line to print beside any absolute temperature a tool reports."""
    return PROVENANCE


if __name__ == "__main__":
    print("IC_PER_C  = %.4f  per degC" % IC_PER_C)
    print("VBE_PER_C = %.5f V per degC" % VBE_PER_C)
    print(PROVENANCE)
