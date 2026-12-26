#ifndef SPVG_SPEC_H
#define SPVG_SPEC_H

#include <stdint.h>

/* a specialization constant's value, by its SpecId */
typedef struct spvg_spec
{
   uint32_t id;
   uint32_t value;
} spvg_spec;

#endif
