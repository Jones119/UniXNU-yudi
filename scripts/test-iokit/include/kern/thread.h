/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_TEST_KERN_THREAD_H
#define YUDI_TEST_KERN_THREAD_H
#include <cstdint>
using thread_t = void *;
using wait_result_t = int;
using kern_return_t = int;
constexpr int KERN_SUCCESS = 0;
inline int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *) { return 0; }
inline void thread_deallocate(thread_t) {}
#endif
