/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_ess_shift_standard_type.c
* Description: Compliant C case: essential type shift standard type.
********************************************************************************
*/

/* Appendix D.7.4, the category half: a shift whose left operand is not essentially
   unsigned has the STANDARD type, which promotion makes int -- essentially signed. Each
   result below is stored in a signed object of int's width, so Rule 10.3 has nothing to
   say. The operands themselves are still Rule 10.1's: a character, a Boolean and an
   enumeration are not bit patterns. Until 2026-10-16 the model handed back the left
   operand's own category and reported each assignment as a category change.

   The enumeration's standard type is the target's: int on Windows, but unsigned int on
   x86-64 Linux, whose compilers give an enumeration with no negative constant that
   type, so there its shift is unsigned and storing it in a signed object changes
   category. */
#include <stdbool.h>
#include <stdint.h>

enum colour
{
    RED,
    GREEN
};

static int32_t shifted(char letter, bool flag, enum colour hue);
static int32_t shifted(char letter, bool flag, enum colour hue)
{
    int32_t from_char = letter << 4;                //@ R096
    int32_t from_bool = flag << 1;                  //@ R096
    int32_t from_enum = hue << 2;                   //@ R096 linux:R098

    return from_char + from_bool + from_enum;
}

static int32_t use(void);
static int32_t use(void)
{
    return shifted('a', true, GREEN);
}
