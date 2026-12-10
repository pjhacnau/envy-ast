/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_fenv_types_macros.c
* Description: Non-compliant case for MISRA C:2025 Rule 21.12 (R159).
********************************************************************************
*/

/* R159 (21.12) non-compliant: the types and the macros of the floating-point environment
   header are among its features, as its functions are, and none may be used. A declaration,
   a member, a parameter and the operand of sizeof each name one of its types; each exception
   flag is one of its macros. Until 2026-10-16 only the #include and the function calls were
   reported. */

#include <fenv.h>                               //@ R159
#include <stddef.h>
#include <stdint.h>

static fexcept_t g_saved_flags;                 //@ R159

struct snapshot
{
    fenv_t environment;                         //@ R159
};

static void restore(const fenv_t* environment); //@ R159
static void restore(const fenv_t* environment)  //@ R159
{
    (void)fesetenv(environment);                //@ R159
}

static int32_t divide(float x, float y, float* z);
static int32_t divide(float x, float y, float* z)
{
    struct snapshot held;

    (void)fegetenv(&held.environment);          //@ R159
    (void)feclearexcept(FE_DIVBYZERO);          //@ R159 R159
    *z = x / y;
    restore(&held.environment);

    return (fetestexcept(FE_DIVBYZERO | FE_INVALID) != 0) ? 1 : 0; //@ R159 R159 R159
}

static size_t environment_size(void);
static size_t environment_size(void)
{
    (void)g_saved_flags;

    return sizeof(fenv_t);                      //@ R159
}
