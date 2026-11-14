`heap_trace_standalone.c` is from ESP-IDF 5.5.5, Apache-2.0 licensed, and
retains its original copyright header. The diagnostic Picco build links it
against the precompiled Arduino core rather than replacing the USB-capable core.
`scripts/validate_picco_heap_trace.py` checks that its companion headers match
the pinned core. Review the source, header checks, allocator wrapping and
resource costs together when upgrading the core.
