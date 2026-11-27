/* probe_float.c — proof that check-float can fail.
 *
 * §13.15 asks for exactly this: "that the no-float and divide checks actually fail
 * when they should". A build check that has never been seen to refuse anything is a
 * check nobody knows the state of. This file is never linked into anything; the
 * Makefile compiles it with the device flags, expects check-float to reject it, and
 * fails if it does not.
 */
float den_probe_add(float a, float b)
{
    return a + b;
}
