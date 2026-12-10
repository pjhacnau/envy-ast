/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: c_ess_bitfield_width.c
* Description: Compliant case for MISRA C:2025 Rule 10.3 (R098).
********************************************************************************
*/

/* R098 compliant: reading a narrow bit-field into an object wide enough to hold it.
   Appendix D.4 gives a bit-field the essential type of the lowest-rank type able to
   represent it -- the UTLR for an unsigned field -- not the type it was declared with.
   A 4-bit field declared in a uint32_t storage unit is therefore essentially uint8_t,
   and nothing is lost by reading it into a uint8_t object.

   These are the shapes a reviewer rejected in a vendor CAN driver: a
   hardware register's 4-bit DLC and 2-bit PRI fields read into uint8_t frame members.
   Taking the declared width instead made every such read look like a narrowing
   assignment, which on register-mapped code is most of the code.

   The three typedefs are written as a project without <stdint.h> writes them, and in a
   C11 unit they declare names the library clause reserves: Rule 5.10 reports each of
   them, as it would in a project, since 2026-10-17. */

typedef unsigned char  uint8_t;   //@ R072
typedef unsigned short uint16_t;   //@ R072
typedef unsigned int   uint32_t;   //@ R072

typedef struct
{
    uint32_t dlc      : 4;
    uint32_t priority : 2;
    uint32_t id       : 11;
    uint32_t stamp    : 15;
} message_register_t;

typedef struct
{
    uint8_t  dlc;
    uint8_t  priority;
    uint16_t id;
} frame_t;

static void unpack(const message_register_t* source, frame_t* frame);
static void unpack(const message_register_t* source, frame_t* frame)
{
    /* 4 bits and 2 bits are both essentially uint8_t; the destinations are uint8_t. */
    frame->dlc      = source->dlc;
    frame->priority = source->priority;

    /* 11 bits is essentially uint16_t, and so is the destination. */
    frame->id = source->id;
}

/* A constant written with a wide suffix keeps the standard type that suffix gives it
   (Appendix D.6.1 lowers a constant only where its standard type is int), so a shift of
   one such constant by a variable stays as wide as the other operand of the division --
   the shape rejected at can.c:131. Returned as a uint32_t it loses nothing where an
   unsigned long is 32 bits, and narrows on x86-64 Linux, where it is 64. */
static uint32_t scale(uint32_t shift);
static uint32_t scale(uint32_t shift)
{
    return 0x3FFUL / (1UL << shift);        //@ linux:R098
}
