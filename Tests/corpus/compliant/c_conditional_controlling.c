/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_conditional_controlling.c
* Description: Compliant C case: conditional controlling.
********************************************************************************
*/

/* The first operand of `?:` written the way the three rules ask for.

   The controlling operand is essentially Boolean in every case here — a comparison, a
   logical operator, an explicit test of a pointer against NULL — and no operand's range
   decides the answer. nc_conditional_controlling.c holds the shapes that are findings.

   The last two are what keep the change off ordinary code: a comparison whose answer is
   genuinely unknown until the program runs, and a pointer tested the way Rule 11.11 asks
   for, which is explicitly rather than by using it as a truth value. */

#include <stddef.h>
#include <stdint.h>

extern void sink(int32_t value);            //@ R088

void controlling_operands_compliant(int32_t count, uint16_t counter, const int32_t* p); //@ R088
void controlling_operands_compliant(int32_t count, uint16_t counter, const int32_t* p)
{
    /* A comparison yields a Boolean, whatever type the language gives the result. */
    sink((count > 0) ? 1 : 2);

    /* A logical operator does too. */
    sink(((count > 0) && (counter != 0u)) ? 3 : 4);

    /* Ten is inside uint16_t's range, so neither answer is decided in advance. */
    sink((counter < 10u) ? 5 : 6);

    /* The explicit test Rule 11.11 asks for. */
    sink((p != NULL) ? 7 : 8);
}
