/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_emergent_features_annex_k.c
* Description: Non-compliant case for MISRA C:2025 Rule 1.4 (R049).
********************************************************************************
*/

/* R049 (1.4) — the bounds-checking interfaces of the Standard's optional annex, reached
   without the feature-test macro (nc_emergent_features.c): Microsoft's library declares
   them whether or not a project asks, and the identifiers are caught where they are used.
   glibc declares none of them, so the file compiles only for Microsoft's target. */
//@only-on windows -- the annex's interfaces, which glibc does not declare

#include <string.h>
#include <stdio.h>

static void copy_a_name(char* out, size_t size, const char* in);
static void copy_a_name(char* out, size_t size, const char* in)
{
    (void)strcpy_s(out, size, in);          //@ R049
}

static void copy_some_bytes(void* out, size_t size, const void* in, size_t count);
static void copy_some_bytes(void* out, size_t size, const void* in, size_t count)
{
    (void)memcpy_s(out, size, in, count);   //@ R049
}

static void open_a_file(FILE** stream, const char* name);
static void open_a_file(FILE** stream, const char* name)
{
    (void)fopen_s(stream, name, "r");       //@ R049
}
