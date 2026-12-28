/* the cases of backing.c on 6.6: f2fs and tmpfs allow O_DIRECT in their own open, tmpfs lists by numbers */
#define LINUX_VERSION_CODE KERNEL_VERSION(6, 6, 0)
#include "backing.c"
