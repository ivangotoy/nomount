/* the cases of backing.c on 6.18: ext4 allows O_DIRECT in its own open too, mmap_prepare stands beside mmap */
#define LINUX_VERSION_CODE KERNEL_VERSION(6, 18, 0)
#include "backing.c"
