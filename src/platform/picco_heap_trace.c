#if defined(PICCO_HEAP_TRACE)
// The diagnostic build links the pinned IDF tracer with the prebuilt USB core.
#include "../../third_party/esp-idf/heap_trace_standalone.c"
#endif
