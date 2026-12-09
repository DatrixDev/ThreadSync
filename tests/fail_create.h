/* Included only for the three failure-injection test objects. */
#ifndef TS_TEST_FAIL_CREATE_H
#define TS_TEST_FAIL_CREATE_H
#include <pthread.h>
int test_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
#define pthread_create test_create
#endif
