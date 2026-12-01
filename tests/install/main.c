/* C calls Jai (greet.jai), which calls C back. */
#include <stdio.h>

int jai_sum_squares(int n);  /* #program_export in greet.jai */
void jai_greet(const char *who);

int c_twice(int x) { return 2 * x; }  /* #foreign in greet.jai */

int main(void) {
  printf("C: sum of squares to 10 = %d\n", jai_sum_squares(10));
  fflush(stdout); /* (Jai writes to the file descriptor directly) */
  jai_greet("installed ojay");
  return 0;
}
