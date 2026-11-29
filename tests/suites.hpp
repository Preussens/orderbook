#pragma once

// One declaration for each test file's entry point. Included by the file that
// defines it AND by the main() that calls it, so a signature that drifts is a
// compile error. Hand-copied declarations cannot catch that: the mangled name
// of a free function does not encode its return type, so `int f()` defined in
// one file links happily against `void f()` declared in another — undefined
// behaviour, with no diagnostic from the compiler or the linker.

void run_pool_tests();
void run_ladder_tests();
void run_matching_tests();
void run_adversarial_tests();
void run_fuzz_tests();
void run_order_type_tests();
