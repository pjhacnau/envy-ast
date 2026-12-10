/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_compound_assign_essential.c
* Description: Compliant case for MISRA C:2025 Rule 10.3 (R098).
********************************************************************************
*/

/* R098 (Rule 10.3) — the compound assignments that must stay silent.

   The first is the one that matters. `cha += 1` reads as `cha = cha + 1`, and MISRA marks
   it COMPLIANT: character plus an integer offset is character (Rule 10.2 permits exactly
   that), so nothing changes category. An implementation that asks about the RIGHT OPERAND
   alone sees an essentially signed value going into a character object and reports it.
   That single line is what tells the two implementations apart, and it is why the check
   is given the compound node rather than its right-hand side.

   The rest are the ordinary same-category, same-width forms that make up most compound
   assignment in real code — the reason widening this rule moved nothing at all on the
   five bare-metal ARM builds, whose vendor headers suffix their masks.

   Pointer arithmetic is outside the essential type model altogether and is pinned in the
   chapter-18 fixtures, not here: a pointer in this file would drag Rule 18.4 in and
   obscure what the file is for.

   'Same width' is the target's word: an unsigned long is 32 bits on Windows, as on the
   ARM builds, and 64 on x86-64 Linux, where the or of 1UL into a uint32_t narrows it. */

#include <stdint.h>

extern void sink(int32_t value);            //@ R088

void compound_assignments_compliant(void);  //@ R088
void compound_assignments_compliant(void)
{
    char     letter = 'a';
    uint8_t  narrow = 0U;
    uint32_t wide   = 0U;
    int32_t  signed_counter = 0;

    /* Character plus an offset stays character. */
    letter += 1;

    /* Same category, and the constant is suffixed so it is unsigned and narrow. */
    narrow += 1U;
    narrow &= 0x0FU;

    /* Same category and same width throughout. */
    wide |= (1UL << 3);                     //@ linux:R098
    wide += 1U;

    signed_counter -= 1;

    sink((int32_t) narrow + (int32_t) wide + signed_counter + (int32_t) letter);
}
