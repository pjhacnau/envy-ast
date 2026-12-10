/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_lit_lowercase_suffix.c
* Description: Non-compliant case for MISRA C:2025 Rule 7.3 (R078).
********************************************************************************
*/

/* R078 non-compliant: literal suffixes written with the lowercase letter l, which
   Rule 7.3 forbids — in most typefaces it cannot be told from the digit one. */
static long counter(void);                  //@ R207
static long counter(void)                   //@ R207
{
    long total = 1l;             //@ R078 R207

    /* The mixed pair yields the standard type, unsigned long, and the function
       returns long: Appendix D.7.9 clause 5 and Rule 10.3, on top of the suffix. */
    return total + 2ul;          //@ R078 R098 R099
}

static double scaled(void);
static double scaled(void)
{
    long long wide = 3ll;        //@ R078 R207

    /* A long double is a double on Windows and wider on x86-64 Linux, where the sum
       is narrowed as it is returned. */
    return (double)wide + 4.5l;  //@ R078 linux:R098
}
