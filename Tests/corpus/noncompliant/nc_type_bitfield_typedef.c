/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_type_bitfield_typedef.c
* Description: Non-compliant case for MISRA C:2025 Rule 6.1 (R073).
********************************************************************************
*/

/* R073 (6.1) non-compliant: bit-field types that leave the signedness to the
   implementation, written through a typedef or a macro. A typedef is permitted only
   where it names an appropriate type, and until 2026-10-17 every typedef was taken as
   one without a look -- 'typedef int' and a typedef of plain char or of an enumeration
   among them -- and a type spelled through a macro could not be read at all. The type
   is now followed to where it is written. The enumeration's one-bit field is signed as
   well, Rule 6.2's (R074), where the implementation makes the enumeration int: on
   Windows, and not on x86-64 Linux, whose compilers make it unsigned int. */
#include <stdint.h>

#define PLAIN_INT int

typedef int        plain_int_t;      //@ R207
typedef plain_int_t chained_t;
typedef char       letter_t;
typedef enum { MODE_A, MODE_B } mode_t_;
typedef PLAIN_INT  macro_int_t;      //@ R207

struct fields
{
    plain_int_t       a : 2;          //@ R073
    chained_t         b : 2;          //@ R073
    letter_t          c : 2;          //@ R073
    mode_t_           d : 1;          //@ R073 windows:R074
    PLAIN_INT         e : 2;          //@ R073
    macro_int_t       f : 2;          //@ R073
    const plain_int_t g : 2;          //@ R073
};

static struct fields s_fields;

static int32_t first(void);
static int32_t first(void)
{
    return (int32_t)s_fields.a;
}
