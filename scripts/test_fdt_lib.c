#include "libfdt.h"

int FdtCheckHeader (const void *Fdt) { return fdt_check_header (Fdt); }
int FdtCreateEmptyTree (void *Buffer, unsigned int BufferSize) { return fdt_create_empty_tree (Buffer, (int)BufferSize); }
int FdtPathOffset (const void *Fdt, const char *Path) { return fdt_path_offset (Fdt, Path); }
const void *FdtGetProp (const void *Fdt, int Node, const char *Name, int *Length) { return fdt_getprop (Fdt, Node, Name, Length); }
int FdtSetProp (void *Fdt, int Node, const char *Name, const void *Value, unsigned int Length) { return fdt_setprop (Fdt, Node, Name, Value, (int)Length); }
uint32_t Fdt32ToCpu (uint32_t Value) { return fdt32_to_cpu (Value); }
uint32_t CpuToFdt32 (uint32_t Value) { return cpu_to_fdt32 (Value); }
