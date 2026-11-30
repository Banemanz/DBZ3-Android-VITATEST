#pragma once
// Host-only API shim for exercising the actual native allocator branch
// against a finite memblock budget. Never included by the Vita build.
#include <cstddef>
struct SceKernelFreeMemorySizeInfo {size_t size;int size_user,size_cdram,size_phycont;};
constexpr int SCE_KERNEL_MEMBLOCK_TYPE_USER_RW=0;
int sceKernelGetFreeMemorySize(SceKernelFreeMemorySizeInfo*);
int sceKernelAllocMemBlock(const char*,int,size_t,void*);
int sceKernelGetMemBlockBase(int,void**);
int sceKernelFreeMemBlock(int);
