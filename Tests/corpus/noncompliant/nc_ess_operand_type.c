/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_ess_operand_type.c
* Description: Non-compliant case for MISRA C:2025 Rule 10.1 (R096).
********************************************************************************
*/

/* R096 non-compliant: operands whose essential type the operator has no meaning for,
   which Rule 10.1 forbids — a Boolean or an enumeration is not a number, character
   data is not numeric data, and an operand of a logical operator has to be a truth
   value. */
enum Colour
{
    RED,
    GREEN
};

static int misuse(_Bool flag, char letter, enum Colour colour, int count); //@ R207 R207
static int misuse(_Bool flag, char letter, enum Colour colour, int count) //@ R207 R207
{
    int   scaled = 0;                       //@ R207
    _Bool state  = (_Bool)0;

    /* Appendix D.7.9 clause 5 decides what each of these products IS, and in both cases
       the answer is the standard type -- a signed int, which is what `scaled` already
       is. So each line carries the two findings that are about it (10.1 for the operand,
       10.4 for the mixed pair) and neither of the two that are about the assignment.
       Except the enumeration's on x86-64 Linux, whose standard type there is unsigned
       int -- the type its compilers give an enumeration with no negative constant. */
    scaled = flag * 2;          //@ R096 R099

    scaled = letter * 2;        //@ R096 R099

    scaled = colour * 2;        //@ R096 R099 linux:R098

    state = count && 1;         //@ R096 R096

    state = !count;             //@ R096

    return scaled;
}
