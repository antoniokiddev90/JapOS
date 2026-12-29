#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdatomic.h>
int counter = 7;
static int hidden = 3;
int uninit;
static char buf[64];
int table[4] = {1, 2, 3, 4};
char *msg = "global string";
double pi = 3.25;
float ratio = 1.5f;
_Thread_local int tls_var = 9;
struct Point { int x; int y; char tag; };
struct Big { long a; double d; int arr[3]; };
union U { int i; float f; long l; };
struct Bits { unsigned a:3; unsigned b:5; int c:10; };
extern int external_fn(int);
extern int external_var;
static int add(int a, int b) { return a + b; }
int sum_var(int n, ...) {
  va_list ap;
  va_start(ap, n);
  int total = 0;
  for (int i = 0; i < n; i++) total += va_arg(ap, int);
  va_end(ap);
  return total;
}
double mix(double d, float f, int i) { return d + f + i; }
struct Big make_big(long a) {
  struct Big b;
  b.a = a;
  b.d = a * 2.0;
  b.arr[0] = 1;
  return b;
}
int ops(int a, int b) {
  int r = a + b - a * b / (b + 1) % 7;
  r &= a | b ^ 0xff;
  r <<= 2;
  r >>= 1;
  r = -r;
  r = ~r;
  r = !r;
  r += (a < b) + (a <= b) + (a > b) + (a >= b) + (a == b) + (a != b);
  r += (a && b) + (a || b);
  return r;
}
long uops(unsigned long a, unsigned int b) {
  unsigned long r = a / b + a % b;
  r >>= 3;
  return (long)r;
}
int control(int x) {
  int total = 0;
  switch (x) {
  case 0: total = 10; break;
  case 1: total = 20; break;
  case 5: total = 50; break;
  default: total = 99; break;
  }
  while (x > 0) { total += x; x--; }
  do { total++; } while (0);
  for (int i = 0; i < 3; i++) {
    if (i == 1) continue;
    total += i;
  }
  if (total > 100) goto done;
  total += total > 50 ? 1 : 2;
done:
  return total;
}
int pointers(void) {
  int arr[5] = {5, 4, 3, 2, 1};
  int *p = arr;
  p += 2;
  int v = *p + arr[0] + *(arr + 4);
  char s[] = "local";
  v += s[1] + (int)strlen(msg);
  struct Point pt = {3, 4, 'z'};
  struct Point *pp = &pt;
  v += pp->x + pp->y + pt.tag;
  union U u;
  u.f = 2.5f;
  v += u.i > 0;
  struct Bits bits = {1, 2, -3};
  v += bits.a + bits.b + bits.c;
  return v;
}
int casts(void) {
  char c = -5;
  short s = 300;
  long l = c + s;
  unsigned int u = (unsigned int)l;
  double d = (double)l + 0.5;
  float f = (float)d;
  int i = (int)f;
  _Bool b = i;
  return i + b + (int)u;
}
int float_ops(double a, double b) {
  double d = a + b - a * b / (b + 1.0);
  float f = (float)a + 1.25f;
  d = -d;
  int r = (d < b) + (d <= b) + (d > b) + (d >= b) + (d == b) + (d != b);
  return r + (int)f;
}
int vla_fn(int n) {
  int arr[n];
  arr[0] = n;
  return arr[0];
}
int alloca_fn(int n) {
  char *p = alloca(n);
  p[0] = 65;
  return p[0];
}
int atomic_fn(void) {
  _Atomic int x = 0;
  atomic_fetch_add(&x, 5);
  return atomic_load(&x);
}
int asm_fn(void) {
  asm("mov $42, %rax\n\t"
      "mov %rbp, %rsp\n\t"
      "pop %rbp\n\t"
      "ret");
}
int main(int argc, char **argv) {
  counter += external_var + external_fn(argc);
  printf("%s %d %f %s\n", msg, add(counter, hidden), mix(pi, ratio, 1), argv[0]);
  struct Big b = make_big(10);
  return ops(3, 4) + control(1) + pointers() + casts() + float_ops(2.0, 3.0)
       + sum_var(3, 1, 2, 3) + (int)b.d + uninit + buf[0] + table[2] + tls_var;
}
