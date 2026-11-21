#pragma once

#include "deque.h"
#include "hashmap.h"
#include "macros.h"
#include "strmap.h"

#define DEQUE_T(type) type*
#define STRMAP_T(type) StrMapEntry*   // type is not used now, may change in the future

#define ERR_STREAM MUXONE(CMM_OUTPUT_STDERR, stderr, stdout)
