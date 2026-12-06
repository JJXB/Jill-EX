// PSP module metadata.  The loader reads these globals from the ELF; without
// them a homebrew EBOOT either refuses to start or dies in the loader.
#include <pspkernel.h>

PSP_MODULE_INFO("JillEX", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

// The default 256 KiB main-thread stack is tight once the engine's editor and
// dialog code are on the call stack (the Vita port needed the same headroom).
PSP_MAIN_THREAD_STACK_SIZE_KB(1024);

// The engine allocates its frame caches and the SDL surface in the C heap.
// 12 MiB is plenty here while leaving room for the GU/audio buffers on a
// 32 MiB PSP-1000.
PSP_HEAP_SIZE_KB(12288);
