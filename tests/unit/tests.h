#ifndef BREWERY_TESTS_H
#define BREWERY_TESTS_H

#include <math.h>
#include <stdio.h>

extern int failures;

#define CHECK(cond) do { \
        if (!(cond)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
                       failures++; } \
    } while (0)
#define CHECK_NEAR(a, b, eps) do { \
        double a_ = (a), b_ = (b); \
        if (!(fabs(a_ - b_) <= (eps))) { \
            fprintf(stderr, "%s:%d: %s = %g, expected %g\n", __FILE__, __LINE__, #a, a_, b_); \
            failures++; } \
    } while (0)

void test_modbus(void);
void test_thermistor(void);
void test_interlocks(void);
void test_power(void);
void test_config(void);

#endif
