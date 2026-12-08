#include <stdio.h>
extern int basic_animal(void);
extern int basic_mammal(void);
extern int basic_dog(void);
extern int describe_chain(void);

int main(void) {
    printf("basic_animal() = %d (expect 2)\n", basic_animal());
    printf("basic_mammal() = %d (expect 11)\n", basic_mammal());
    printf("basic_dog() = %d (expect 60)\n", basic_dog());
    printf("describe_chain() = %d (expect 453)\n", describe_chain());
    return 0;
}
