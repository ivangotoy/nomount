/*
 * A model of the kernel's file system layer in one program: the real, whole kernel/src/nomount.c runs in it and is
 * driven by rules and system calls. README.md says how a case is written and what the model does not do.
 * A case may set LINUX_VERSION_CODE before it includes this file.
 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "base.h"
#include "vfs.h"
#include "walk.h"
#include "nomount.c"
#include "fs.h"
#include "calls.h"
#include "case.h"
#pragma GCC diagnostic pop
