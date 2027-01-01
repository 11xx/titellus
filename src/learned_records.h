#ifndef TIT_LEARNED_RECORDS_H
#define TIT_LEARNED_RECORDS_H

#include "cpu.h"
#include "learned_samples.h"

#if TIT_ARM
/* Fills in all records once the cuts are placed, a whole record at a time. */
void tit_learned_fill_records(tit_learned_samples *s);
#endif

#endif
