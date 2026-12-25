#pragma once
/* BS1 addresses, object layouts and replacement ABIs must be re-proven for BS2.
 * This is a source gate, deliberately disabled for all scaffold builds. */
#ifndef BS2_BS1_HOOKS
#define BS2_BS1_HOOKS 0
#endif
#if BS2_BS1_HOOKS
#define BS2_BS1_MATCH(value, address) ((value) == (address))
#else
#define BS2_BS1_MATCH(value, address) 0
#endif
