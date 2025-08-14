#pragma once

#ifndef SOMNIA_ANTITHESIS
#define NO_ANTITHESIS_SDK
#endif

// antithesis_sdk.h has an UNREACHABLE macro, which conflicts with our own UNREACHABLE macro so we
// push and pop it here.
#pragma push_macro("UNREACHABLE")
#undef UNREACHABLE
#include "antithesis_sdk.h"
#pragma pop_macro("UNREACHABLE")
